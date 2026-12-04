using System;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

namespace SharpCam;

/// <summary>
/// One virtual camera. Create it, <see cref="Start"/> it, push frames, dispose it.
/// <see cref="Probe"/>, <see cref="Install(SharpCamDevice, SharpCamBackend, string?)"/> and <see cref="Uninstall"/> are static: they work without an instance.
/// Frames pushed from one thread while other members are used from other threads is supported.
/// </summary>
/// <example>
/// <code>
/// var device = new SharpCamDevice(Guid.Parse("6f1c0c3e-5c7a-4b61-9f58-0a0d5e8b7c11"), "My Camera");
/// using var camera = VirtualCamera.Create(device);
/// camera.Start();
/// camera.PushBgra(bgraBytes, 1280, 720);
/// </code>
/// </example>
public sealed unsafe class VirtualCamera : IDisposable
{
    private nint _handle;

    /// <summary>The backend that publishes this camera.</summary>
    public SharpCamBackend Backend { get; }

    /// <summary>What that backend can do.</summary>
    public SharpCamCaps Caps { get; }

    private VirtualCamera(nint handle, SharpCamBackend backend, SharpCamCaps caps)
    {
        _handle = handle;
        Backend = backend;
        Caps = caps;
    }

    /// <summary>Releases the camera if <see cref="Dispose"/> was forgotten.</summary>
    ~VirtualCamera() => Release();

    // ---- static: probe / install / uninstall ------------------------------------------------------------------------

    /// <summary>Asks what the backend can do and whether the device is ready. Never throws for NotInstalled and friends: look at <see cref="SharpCamInfo.Result"/>.</summary>
    public static SharpCamInfo Probe(SharpCamDevice device, SharpCamBackend backend = SharpCamBackend.Auto)
    {
        SharpCamRuntime.EnsureLoaded();
        using DeviceStrings strings = new(device);
        NativeDeviceDesc desc = strings.Desc;
        NativeInfo info = default;
        info.StructSize = (uint)sizeof(NativeInfo);
        var result = (SharpCamResult)NativeMethods.Probe(&desc, (int)backend, &info);
        string message = result == SharpCamResult.Ok ? string.Empty : ReadLastError(0);
        return new SharpCamInfo(
            result,
            (SharpCamBackend)info.Backend,
            (SharpCamCaps)info.Caps,
            info.Installed != 0,
            info.UpdateRequired != 0,
            Utf8(info.LibraryVersion, 32),
            Utf8(info.InstalledVersion, 32),
            message);
    }

    /// <summary>
    /// Windows: registers the device on this machine (needs an elevated process; run again after updating SharpCam).
    /// Linux/PipeWire: nothing to do.
    /// </summary>
    /// <param name="device">The camera to register.</param>
    /// <param name="backend">Backend, normally <see cref="SharpCamBackend.Auto"/>.</param>
    /// <param name="installDirectory">Where the native library is copied to; null = <c>%CommonProgramFiles%\SharpCam</c>.</param>
    public static void Install(SharpCamDevice device, SharpCamBackend backend = SharpCamBackend.Auto, string? installDirectory = null)
        => Install(device, new SharpCamInstallOptions(InstallDirectory: installDirectory), backend);

    /// <summary>
    /// Windows: registers the device with custom install and/or shared memory transport directories (needs an elevated process).
    /// Linux/PipeWire: nothing to do.
    /// </summary>
    public static void Install(SharpCamDevice device, SharpCamInstallOptions options, SharpCamBackend backend = SharpCamBackend.Auto)
    {
        if (!TryInstall(device, options, out SharpCamResult result, backend, out string message)) throw new SharpCamException(result, message);
    }

    /// <summary>Like <see cref="Install(SharpCamDevice,SharpCamBackend,string?)"/> but reports instead of throwing.</summary>
    public static bool TryInstall(SharpCamDevice device, out SharpCamResult result, SharpCamBackend backend = SharpCamBackend.Auto, string? installDirectory = null)
        => TryInstall(device, new SharpCamInstallOptions(InstallDirectory: installDirectory), out result, backend, out _);

    /// <summary>Like <see cref="Install(SharpCamDevice,SharpCamInstallOptions,SharpCamBackend)"/> but reports instead of throwing.</summary>
    public static bool TryInstall(SharpCamDevice device, SharpCamInstallOptions options, out SharpCamResult result, SharpCamBackend backend = SharpCamBackend.Auto)
        => TryInstall(device, options, out result, backend, out _);

    private static bool TryInstall(SharpCamDevice device, SharpCamInstallOptions options, out SharpCamResult result, SharpCamBackend backend, out string message)
    {
        SharpCamRuntime.EnsureLoaded();
        using DeviceStrings strings = new(device);
        NativeDeviceDesc desc = strings.Desc;
        nint installDir = string.IsNullOrEmpty(options.InstallDirectory) ? 0 : Marshal.StringToCoTaskMemUTF8(options.InstallDirectory);
        nint transportDir = string.IsNullOrEmpty(options.TransportDirectory) ? 0 : Marshal.StringToCoTaskMemUTF8(options.TransportDirectory);
        try
        {
            NativeInstallOptions nativeOpts = new()
            {
                StructSize = (uint)sizeof(NativeInstallOptions),
                InstallDir = (byte*)installDir,
                TransportDir = (byte*)transportDir,
            };
            result = (SharpCamResult)NativeMethods.InstallEx(&desc, (int)backend, &nativeOpts);
        }
        finally
        {
            if (installDir != 0) Marshal.FreeCoTaskMem(installDir);
            if (transportDir != 0) Marshal.FreeCoTaskMem(transportDir);
        }
        message = result == SharpCamResult.Ok ? string.Empty : ReadLastError(0);
        return result == SharpCamResult.Ok;
    }

    /// <summary>Windows: removes the registration of the device (needs an elevated process).</summary>
    public static void Uninstall(SharpCamDevice device, SharpCamBackend backend = SharpCamBackend.Auto)
    {
        if (!TryUninstall(device, out SharpCamResult result, backend, out string message)) throw new SharpCamException(result, message);
    }

    /// <summary>Like <see cref="Uninstall"/> but reports instead of throwing.</summary>
    public static bool TryUninstall(SharpCamDevice device, out SharpCamResult result, SharpCamBackend backend = SharpCamBackend.Auto)
        => TryUninstall(device, out result, backend, out _);

    private static bool TryUninstall(SharpCamDevice device, out SharpCamResult result, SharpCamBackend backend, out string message)
    {
        SharpCamRuntime.EnsureLoaded();
        using DeviceStrings strings = new(device);
        NativeDeviceDesc desc = strings.Desc;
        result = (SharpCamResult)NativeMethods.Uninstall(&desc, (int)backend);
        message = result == SharpCamResult.Ok ? string.Empty : ReadLastError(0);
        return result == SharpCamResult.Ok;
    }

    // ---- static: create ---------------------------------------------------------------------------------------------

    /// <summary>Creates the camera. Frames can be pushed right away; <see cref="Start"/> makes it visible to applications.</summary>
    /// <exception cref="SharpCamException">For example NotInstalled (Windows), NoBackend (no PipeWire), Busy (id already running).</exception>
    public static VirtualCamera Create(SharpCamDevice device, SharpCamOptions? options = null, SharpCamBackend backend = SharpCamBackend.Auto)
    {
        if (TryCreate(device, out VirtualCamera? camera, out SharpCamResult result, out string message, options, backend)) return camera!;
        throw new SharpCamException(result, message);
    }

    /// <summary>Like <see cref="Create"/> but reports instead of throwing.</summary>
    public static bool TryCreate(SharpCamDevice device, out VirtualCamera? camera, out SharpCamResult result, SharpCamOptions? options = null, SharpCamBackend backend = SharpCamBackend.Auto)
        => TryCreate(device, out camera, out result, out _, options, backend);

    private static bool TryCreate(SharpCamDevice device, out VirtualCamera? camera, out SharpCamResult result, out string message, SharpCamOptions? options, SharpCamBackend backend)
    {
        SharpCamRuntime.EnsureLoaded();
        SharpCamOptions o = options ?? new SharpCamOptions();
        if (o.Width < 0 || o.Height < 0 || o.FpsNumerator < 0 || o.FpsDenominator < 0 || o.MaxWidth < 0 || o.MaxHeight < 0)
            throw new ArgumentOutOfRangeException(nameof(options), "Dimensions and frame rate values must not be negative.");
        camera = null;

        using DeviceStrings strings = new(device);
        NativeConfig cfg = default;
        cfg.StructSize = (uint)sizeof(NativeConfig);
        cfg.Device = strings.Desc;
        cfg.Backend = (int)backend;
        cfg.Width = (uint)o.Width;
        cfg.Height = (uint)o.Height;
        cfg.FpsNum = (uint)o.FpsNumerator;
        cfg.FpsDen = (uint)o.FpsDenominator;
        cfg.MaxWidth = (uint)o.MaxWidth;
        cfg.MaxHeight = (uint)o.MaxHeight;

        nint handle = 0;
        result = (SharpCamResult)NativeMethods.Create(&cfg, &handle);
        if (result != SharpCamResult.Ok)
        {
            message = ReadLastError(0);
            return false;
        }
        message = string.Empty;

        SharpCamBackend resolved = ResolveBackend(backend);
        camera = new VirtualCamera(handle, resolved, CapsFor(resolved));
        return true;
    }

    private static SharpCamBackend ResolveBackend(SharpCamBackend requested)
    {
        if (requested != SharpCamBackend.Auto) return requested;
        if (OperatingSystem.IsLinux()) return SharpCamBackend.LinuxPipeWire;
        return Environment.OSVersion.Version.Build >= 22000
            ? SharpCamBackend.WindowsMediaFoundation
            : SharpCamBackend.WindowsDirectShow;
    }

    private static SharpCamCaps CapsFor(SharpCamBackend backend) => backend switch
    {
        SharpCamBackend.WindowsMediaFoundation => SharpCamCaps.NeedsInstall | SharpCamCaps.AdminInstall | SharpCamCaps.DynamicRename | SharpCamCaps.DynamicResize,
        SharpCamBackend.WindowsDirectShow => SharpCamCaps.NeedsInstall | SharpCamCaps.AdminInstall | SharpCamCaps.DynamicResize,
        SharpCamBackend.LinuxPipeWire => SharpCamCaps.DynamicRename | SharpCamCaps.DynamicResize,
        _ => SharpCamCaps.None,
    };

    // ---- control ----------------------------------------------------------------------------------------------------

    /// <summary>Makes the camera visible to applications.</summary>
    public void Start() => Throw(NativeMethods.Start(Handle()), "Start");

    /// <summary>Like <see cref="Start"/> but reports instead of throwing.</summary>
    public bool TryStart(out SharpCamResult result) => Report(NativeMethods.Start(Handle()), out result);

    /// <summary>Hides the camera again. The last frame stays latched.</summary>
    public void Stop() => Throw(NativeMethods.Stop(Handle()), "Stop");

    /// <summary>Like <see cref="Stop"/> but reports instead of throwing.</summary>
    public bool TryStop(out SharpCamResult result) => Report(NativeMethods.Stop(Handle()), out result);

    /// <summary>Changes the name applications see. Check <see cref="SharpCamCaps.DynamicRename"/>; DirectShow needs elevation.</summary>
    public void Rename(string newName)
    {
        if (!TryRename(newName, out SharpCamResult result)) throw new SharpCamException(result, ReadLastError(_handle));
    }

    /// <summary>Like <see cref="Rename"/> but reports instead of throwing.</summary>
    public bool TryRename(string newName, out SharpCamResult result)
    {
        ArgumentException.ThrowIfNullOrEmpty(newName);
        nint name = Marshal.StringToCoTaskMemUTF8(newName);
        try
        {
            return Report(NativeMethods.Rename(Handle(), (byte*)name), out result);
        }
        finally
        {
            Marshal.FreeCoTaskMem(name);
        }
    }

    /// <summary>Number of applications currently receiving video (0 or 1 on Windows 11 and PipeWire).</summary>
    public int ClientCount => (int)NativeMethods.ClientCount(Handle());

    // ---- pushing frames -----------------------------------------------------------------------------------------------
    //
    // All Push methods copy the data before they return, so the buffer can be reused immediately. The latest frame is
    // latched: consumers keep seeing it until the next push, a static "paused" picture needs to be pushed only once.

    /// <summary>Pushes an NV12 image stored contiguously: the Y plane, then the UV plane right behind it.</summary>
    /// <param name="data">Y plane followed by the UV plane.</param>
    /// <param name="width">Width in pixels (even).</param>
    /// <param name="height">Height in pixels (even).</param>
    /// <param name="stride">Bytes per row of both planes, 0 = <paramref name="width"/>.</param>
    public void PushNv12(ReadOnlySpan<byte> data, int width, int height, int stride = 0)
        => Throw((int)PushNv12Core(data, default, width, height, stride, 0, contiguous: true), "PushNv12");

    /// <summary>Pushes an NV12 image whose two planes are separate buffers.</summary>
    public void PushNv12(ReadOnlySpan<byte> y, int yStride, ReadOnlySpan<byte> uv, int uvStride, int width, int height)
        => Throw((int)PushNv12Core(y, uv, width, height, yStride, uvStride, contiguous: false), "PushNv12");

    /// <summary>Like <see cref="PushNv12(ReadOnlySpan{byte},int,int,int)"/> but reports instead of throwing.</summary>
    public bool TryPushNv12(ReadOnlySpan<byte> data, int width, int height, out SharpCamResult result, int stride = 0)
        => Report((int)PushNv12Core(data, default, width, height, stride, 0, contiguous: true), out result);

    /// <summary>Pushes a packed YUY2 image.</summary>
    public void PushYuy2(ReadOnlySpan<byte> data, int width, int height, int stride = 0)
        => Throw((int)PushPacked(SharpCamPixelFormat.Yuy2, data, width, height, stride, 2), "PushYuy2");

    /// <summary>Like <see cref="PushYuy2"/> but reports instead of throwing.</summary>
    public bool TryPushYuy2(ReadOnlySpan<byte> data, int width, int height, out SharpCamResult result, int stride = 0)
        => Report((int)PushPacked(SharpCamPixelFormat.Yuy2, data, width, height, stride, 2), out result);

    /// <summary>Pushes a BGRA image (bytes B, G, R, A).</summary>
    public void PushBgra(ReadOnlySpan<byte> data, int width, int height, int stride = 0)
        => Throw((int)PushPacked(SharpCamPixelFormat.Bgra, data, width, height, stride, 4), "PushBgra");

    /// <summary>Like <see cref="PushBgra"/> but reports instead of throwing.</summary>
    public bool TryPushBgra(ReadOnlySpan<byte> data, int width, int height, out SharpCamResult result, int stride = 0)
        => Report((int)PushPacked(SharpCamPixelFormat.Bgra, data, width, height, stride, 4), out result);

    /// <summary>Pushes an RGBA image (bytes R, G, B, A).</summary>
    public void PushRgba(ReadOnlySpan<byte> data, int width, int height, int stride = 0)
        => Throw((int)PushPacked(SharpCamPixelFormat.Rgba, data, width, height, stride, 4), "PushRgba");

    /// <summary>Like <see cref="PushRgba"/> but reports instead of throwing.</summary>
    public bool TryPushRgba(ReadOnlySpan<byte> data, int width, int height, out SharpCamResult result, int stride = 0)
        => Report((int)PushPacked(SharpCamPixelFormat.Rgba, data, width, height, stride, 4), out result);

    private SharpCamResult PushPacked(SharpCamPixelFormat format, ReadOnlySpan<byte> data, int width, int height, int stride, int bytesPerPixel)
    {
        CheckSize(width, height);
        long row = (long)width * bytesPerPixel;
        long actualStride = stride == 0 ? row : stride;
        if (actualStride < row) throw new ArgumentOutOfRangeException(nameof(stride), "The stride is smaller than one row.");
        if (data.Length < actualStride * (height - 1) + row) throw new ArgumentException("The buffer is smaller than width x height at this stride.", nameof(data));
        return PushCore(format, data, default, width, height, (uint)actualStride, 0);
    }

    private SharpCamResult PushNv12Core(ReadOnlySpan<byte> first, ReadOnlySpan<byte> second, int width, int height, int stride, int uvStride, bool contiguous)
    {
        CheckSize(width, height);
        long actualStride = stride == 0 ? width : stride;
        if (actualStride < width) throw new ArgumentOutOfRangeException(nameof(stride), "The stride is smaller than one row.");
        long yBytes = actualStride * (height - 1) + width;
        if (contiguous)
        {
            // the UV plane starts right after the Y plane (height rows) and has height / 2 rows of the same stride
            long need = actualStride * height + actualStride * (height / 2 - 1) + width;
            if (first.Length < need) throw new ArgumentException("The buffer is smaller than an NV12 image of this size.", nameof(first));
            return PushCore(SharpCamPixelFormat.Nv12, first, default, width, height, (uint)actualStride, 0);
        }
        long actualUvStride = uvStride == 0 ? width : uvStride;
        if (actualUvStride < width) throw new ArgumentOutOfRangeException(nameof(uvStride), "The UV stride is smaller than one row.");
        if (first.Length < yBytes) throw new ArgumentException("The Y plane is smaller than width x height at this stride.", nameof(first));
        if (second.Length < actualUvStride * (height / 2 - 1) + width) throw new ArgumentException("The UV plane is too small.", nameof(second));
        return PushCore(SharpCamPixelFormat.Nv12, first, second, width, height, (uint)actualStride, (uint)actualUvStride);
    }

    private SharpCamResult PushCore(SharpCamPixelFormat format, ReadOnlySpan<byte> data, ReadOnlySpan<byte> uv, int width, int height, uint stride, uint uvStride)
    {
        nint handle = Handle();
        fixed (byte* pData = data)
        fixed (byte* pUv = uv)
        {
            NativeFrame frame = default;
            frame.StructSize = (uint)sizeof(NativeFrame);
            frame.Format = (int)format;
            frame.Width = (uint)width;
            frame.Height = (uint)height;
            frame.Data = pData;
            frame.Stride = stride;
            frame.DataUv = uv.IsEmpty ? null : pUv;
            frame.StrideUv = uvStride;
            return (SharpCamResult)NativeMethods.PushFrame(handle, &frame);
        }
    }

    private static void CheckSize(int width, int height)
    {
        if (width <= 0 || height <= 0) throw new ArgumentOutOfRangeException(nameof(width), "Width and height must be positive.");
    }

    // ---- lifetime -----------------------------------------------------------------------------------------------------

    /// <summary>Stops and destroys the camera.</summary>
    public void Dispose()
    {
        Release();
        GC.SuppressFinalize(this);
    }

    private void Release()
    {
        nint handle = Interlocked.Exchange(ref _handle, 0);
        if (handle != 0) NativeMethods.Destroy(handle);
    }

    private nint Handle()
    {
        nint handle = Volatile.Read(ref _handle);
        ObjectDisposedException.ThrowIf(handle == 0, this);
        return handle;
    }

    // ---- helpers ------------------------------------------------------------------------------------------------------

    private void Throw(int result, string what)
    {
        if (result != 0) throw new SharpCamException((SharpCamResult)result, $"{what} failed: {ReadLastError(_handle)}");
    }

    private bool Report(int result, out SharpCamResult r)
    {
        r = (SharpCamResult)result;
        return result == 0;
    }

    private static string ReadLastError(nint handle)
    {
        nuint length = NativeMethods.LastError(handle, null, 0);
        if (length == 0) return string.Empty;
        byte[] buffer = new byte[(int)length + 1];
        fixed (byte* p = buffer)
        {
            NativeMethods.LastError(handle, p, (nuint)buffer.Length);
        }
        return Encoding.UTF8.GetString(buffer, 0, (int)length);
    }

    private static string Utf8(byte* text, int capacity)
    {
        int n = 0;
        while (n < capacity && text[n] != 0) n++;
        return Encoding.UTF8.GetString(text, n);
    }

    /// <summary>UTF-8 copies of the strings of a device, freed on dispose; <see cref="Desc"/> points into them.</summary>
    private sealed class DeviceStrings : IDisposable
    {
        private readonly nint _id;
        private readonly nint _name;
        private readonly nint _manufacturer;

        public DeviceStrings(SharpCamDevice device)
        {
            ArgumentException.ThrowIfNullOrEmpty(device.Name);
            _id = Marshal.StringToCoTaskMemUTF8(device.Id.ToString("D"));
            _name = Marshal.StringToCoTaskMemUTF8(device.Name);
            _manufacturer = device.Manufacturer is null ? 0 : Marshal.StringToCoTaskMemUTF8(device.Manufacturer);
        }

        public NativeDeviceDesc Desc => new()
        {
            StructSize = (uint)sizeof(NativeDeviceDesc),
            Id = (byte*)_id,
            FriendlyName = (byte*)_name,
            Manufacturer = (byte*)_manufacturer,
        };

        public void Dispose()
        {
            Marshal.FreeCoTaskMem(_id);
            Marshal.FreeCoTaskMem(_name);
            if (_manufacturer != 0) Marshal.FreeCoTaskMem(_manufacturer);
        }
    }
}
