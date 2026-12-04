using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace SharpCam;

// Mirrors include/sharpcam/sharpcam.h. Every struct starts with its own size so the native side can check the layout.

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeDeviceDesc
{
    public uint StructSize;
    public byte* Id;
    public byte* FriendlyName;
    public byte* Manufacturer;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeInfo
{
    public uint StructSize;
    public int Backend;
    public uint Caps;
    public uint Installed;
    public uint UpdateRequired;
    public fixed byte LibraryVersion[32];
    public fixed byte InstalledVersion[32];
}

[StructLayout(LayoutKind.Sequential)]
internal struct NativeConfig
{
    public uint StructSize;
    public NativeDeviceDesc Device;
    public int Backend;
    public uint Width;
    public uint Height;
    public uint FpsNum;
    public uint FpsDen;
    public uint MaxWidth;
    public uint MaxHeight;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeFrame
{
    public uint StructSize;
    public int Format;
    public uint Width;
    public uint Height;
    public byte* Data;
    public uint Stride;
    public byte* DataUv;
    public uint StrideUv;
    public long TimestampNs;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeInstallOptions
{
    public uint StructSize;
    public byte* InstallDir;
    public byte* TransportDir;
}

internal static unsafe partial class NativeMethods
{
    // The name is resolved by SharpCamRuntime (embedded library, or the path the caller chose).
    internal const string Lib = "sharpcam";

    [LibraryImport(Lib, EntryPoint = "sharpcam_abi_version")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial uint AbiVersion();

    [LibraryImport(Lib, EntryPoint = "sharpcam_probe")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int Probe(NativeDeviceDesc* dev, int backend, NativeInfo* info);

    [LibraryImport(Lib, EntryPoint = "sharpcam_install")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int Install(NativeDeviceDesc* dev, int backend, byte* installDir);

    [LibraryImport(Lib, EntryPoint = "sharpcam_install_ex")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int InstallEx(NativeDeviceDesc* dev, int backend, NativeInstallOptions* options);

    [LibraryImport(Lib, EntryPoint = "sharpcam_uninstall")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int Uninstall(NativeDeviceDesc* dev, int backend);

    [LibraryImport(Lib, EntryPoint = "sharpcam_create")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int Create(NativeConfig* cfg, nint* handle);

    [LibraryImport(Lib, EntryPoint = "sharpcam_start")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int Start(nint handle);

    [LibraryImport(Lib, EntryPoint = "sharpcam_stop")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int Stop(nint handle);

    [LibraryImport(Lib, EntryPoint = "sharpcam_rename")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int Rename(nint handle, byte* newName);

    [LibraryImport(Lib, EntryPoint = "sharpcam_push_frame")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial int PushFrame(nint handle, NativeFrame* frame);

    [LibraryImport(Lib, EntryPoint = "sharpcam_client_count")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial uint ClientCount(nint handle);

    [LibraryImport(Lib, EntryPoint = "sharpcam_destroy")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Destroy(nint handle);

    [LibraryImport(Lib, EntryPoint = "sharpcam_last_error")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial nuint LastError(nint handle, byte* buf, nuint bufLen);
}
