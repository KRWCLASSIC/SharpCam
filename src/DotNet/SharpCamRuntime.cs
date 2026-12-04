using System;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Threading;

namespace SharpCam;

/// <summary>
/// Loads the native SharpCam library: the one embedded in SharpCam.dll (extracted once into a per-user cache), or a
/// file the application chose. Everything happens lazily on first use; <see cref="SetNativeLibraryPath"/> must come before that.
/// </summary>
public static class SharpCamRuntime
{
    /// <summary>The native ABI version this managed library was written for.</summary>
    public const uint ExpectedAbiVersion = 1;

    private static readonly object Gate = new();
    private static string? s_overridePath;
    private static string? s_cacheDirOverride;
    private static string? s_loadedPath;
    private static bool s_resolverInstalled;
    private static bool s_verified;

    /// <summary>Path of the native library that is loaded, or null before first use.</summary>
    public static string? NativeLibraryPath => Volatile.Read(ref s_loadedPath);

    /// <summary>
    /// Overrides the directory where the embedded native library is extracted (default <c>%LOCALAPPDATA%\SharpCam</c> on Windows,
    /// <c>$XDG_CACHE_HOME/sharpcam</c> or <c>~/.cache/sharpcam</c> on Linux). Must be called before first use.
    /// </summary>
    /// <exception cref="InvalidOperationException">The native library is already loaded.</exception>
    public static void SetCacheDirectory(string directory)
    {
        ArgumentException.ThrowIfNullOrEmpty(directory);
        lock (Gate)
        {
            if (s_loadedPath is not null)
                throw new InvalidOperationException("The native SharpCam library is already loaded.");
            s_cacheDirOverride = Path.GetFullPath(directory);
        }
    }

    /// <summary>
    /// Uses this native library instead of the embedded one (for example a debug build). Must be called before the
    /// first use of any other SharpCam API.
    /// </summary>
    /// <exception cref="InvalidOperationException">The native library is already loaded.</exception>
    public static void SetNativeLibraryPath(string path)
    {
        ArgumentException.ThrowIfNullOrEmpty(path);
        lock (Gate)
        {
            if (s_loadedPath is not null)
                throw new InvalidOperationException("The native SharpCam library is already loaded.");
            s_overridePath = Path.GetFullPath(path);
        }
    }

    /// <summary>Loads the native library and checks its ABI version. Idempotent; throws <see cref="SharpCamException"/> on failure.</summary>
    public static void EnsureLoaded()
    {
        if (Volatile.Read(ref s_verified)) return;
        lock (Gate)
        {
            if (s_verified) return;
            if (!s_resolverInstalled)
            {
                NativeLibrary.SetDllImportResolver(typeof(SharpCamRuntime).Assembly, Resolve);
                s_resolverInstalled = true;
            }

            uint abi;
            try
            {
                abi = NativeMethods.AbiVersion();
            }
            catch (SharpCamException)
            {
                throw;
            }
            catch (Exception e) when (e is DllNotFoundException or BadImageFormatException or EntryPointNotFoundException)
            {
                throw new SharpCamException(SharpCamResult.NoBackend, $"The native SharpCam library could not be loaded: {e.Message}", e);
            }

            if (abi != ExpectedAbiVersion)
                throw new SharpCamException(SharpCamResult.AbiMismatch, $"The native library implements ABI {abi}, this SharpCam.dll expects {ExpectedAbiVersion}.");
            CheckStructLayout();
            Volatile.Write(ref s_verified, true);
        }
    }

    // The marshalled structs must have exactly the size the C header gives them (tests/test_abi.cpp pins the same table).
    private static unsafe void CheckStructLayout()
    {
        bool is64 = sizeof(nint) == 8;
        if (sizeof(NativeDeviceDesc) != (is64 ? 32 : 16) || sizeof(NativeInfo) != 84 || sizeof(NativeConfig) != (is64 ? 72 : 48) || sizeof(NativeFrame) != (is64 ? 56 : 40) || sizeof(NativeInstallOptions) != (is64 ? 24 : 12))
        {
            throw new SharpCamException(SharpCamResult.AbiMismatch,
                $"The managed structs do not match the native layout (device {sizeof(NativeDeviceDesc)}, info {sizeof(NativeInfo)}, config {sizeof(NativeConfig)}, frame {sizeof(NativeFrame)}, install {sizeof(NativeInstallOptions)}).");
        }
    }

    private static nint Resolve(string libraryName, Assembly assembly, DllImportSearchPath? searchPath)
    {
        if (libraryName != NativeMethods.Lib) return 0;
        string path = s_overridePath ?? ExtractEmbedded();
        nint handle;
        try
        {
            handle = NativeLibrary.Load(path);
        }
        catch (Exception e) when (e is DllNotFoundException or BadImageFormatException)
        {
            throw new SharpCamException(SharpCamResult.NoBackend, $"Cannot load the native SharpCam library '{path}': {e.Message}", e);
        }
        Volatile.Write(ref s_loadedPath, path);
        return handle;
    }

    // ---- embedded library ---------------------------------------------------------------------------------------

    private static string CurrentRid()
    {
        Architecture arch = RuntimeInformation.ProcessArchitecture;
        if (OperatingSystem.IsWindows())
        {
            return arch switch
            {
                Architecture.X64 => "win-x64",
                Architecture.X86 => "win-x86",
                _ => throw new SharpCamException(SharpCamResult.UnsupportedOs, $"SharpCam has no native library for Windows {arch}."),
            };
        }
        if (OperatingSystem.IsLinux())
        {
            return arch switch
            {
                Architecture.X64 => "linux-x64",
                Architecture.Arm64 => "linux-arm64",
                _ => throw new SharpCamException(SharpCamResult.UnsupportedOs, $"SharpCam has no native library for Linux {arch}."),
            };
        }
        throw new SharpCamException(SharpCamResult.UnsupportedOs, "SharpCam supports Windows and Linux only.");
    }

    private static string CacheRoot()
    {
        if (s_cacheDirOverride is not null) return s_cacheDirOverride;
        if (OperatingSystem.IsWindows())
        {
            string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            if (string.IsNullOrEmpty(local))
                throw new SharpCamException(SharpCamResult.Failed, "There is no LocalAppData folder to extract the native library into; use SharpCamRuntime.SetNativeLibraryPath.");
            return Path.Combine(local, "SharpCam");
        }
        string? xdg = Environment.GetEnvironmentVariable("XDG_CACHE_HOME");
        if (!string.IsNullOrEmpty(xdg)) return Path.Combine(xdg, "sharpcam");
        string? home = Environment.GetEnvironmentVariable("HOME");
        if (!string.IsNullOrEmpty(home)) return Path.Combine(home, ".cache", "sharpcam");
        throw new SharpCamException(SharpCamResult.Failed, "Neither XDG_CACHE_HOME nor HOME is set, cannot extract the native library; use SharpCamRuntime.SetNativeLibraryPath.");
    }

    /// <summary>
    /// Extracts the embedded library for this OS/architecture to
    /// <c>&lt;cache&gt;/&lt;version&gt;-&lt;hash&gt;/sharpcam.dll</c> (or libsharpcam.so). A matching file is reused, a new file is written
    /// next to its final name and moved into place, so concurrent processes never see a half written library.
    /// </summary>
    private static string ExtractEmbedded()
    {
        string rid = CurrentRid();
        bool windows = rid.StartsWith("win", StringComparison.Ordinal);
        string fileName = windows ? "sharpcam.dll" : "libsharpcam.so";
        string resource = $"sharpcam/{rid}/{fileName}";

        Assembly assembly = typeof(SharpCamRuntime).Assembly;
        using Stream? stream = assembly.GetManifestResourceStream(resource);
        if (stream is null)
        {
            throw new SharpCamException(SharpCamResult.UnsupportedOs,
                $"This build of SharpCam.dll does not contain the native library for {rid}. Rebuild it with that RID or use SharpCamRuntime.SetNativeLibraryPath.");
        }

        byte[] bytes = new byte[stream.Length];
        stream.ReadExactly(bytes);
        string hash = Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();
        string shortHash = hash.Substring(0, 16);
        Version? version = assembly.GetName().Version;
        string versionText = version is null ? "0.0.0" : $"{version.Major}.{version.Minor}.{version.Build}";

        string directory = Path.Combine(CacheRoot(), $"{versionText}-{shortHash}");
        string target = Path.Combine(directory, fileName);
        if (File.Exists(target) && FileHashMatches(target, hash)) return target;

        Directory.CreateDirectory(directory);
        string temp = Path.Combine(directory, $"{fileName}.{Guid.NewGuid():N}.tmp");
        File.WriteAllBytes(temp, bytes);
        try
        {
            File.Move(temp, target, overwrite: false);
        }
        catch (IOException) when (File.Exists(target))
        {
            if (FileHashMatches(target, hash))
            {
                File.Delete(temp);  // another process extracted the same file first
            }
            else
            {
                File.Move(temp, target, overwrite: true);  // a damaged copy: replace it
            }
        }
        return target;
    }

    private static bool FileHashMatches(string path, string expectedHex)
    {
        try
        {
            using FileStream fs = new(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            return Convert.ToHexString(SHA256.HashData(fs)).Equals(expectedHex, StringComparison.OrdinalIgnoreCase);
        }
        catch (IOException)
        {
            return false;
        }
    }
}
