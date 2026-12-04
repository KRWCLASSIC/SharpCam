using System;

namespace SharpCam;

/// <summary>Which operating system facility publishes the camera.</summary>
public enum SharpCamBackend
{
    /// <summary>Pick the right one for this OS: Media Foundation on Windows 11, DirectShow on older Windows, PipeWire on Linux.</summary>
    Auto = 0,

    /// <summary>Windows 11 (build 22000+) Media Foundation virtual camera.</summary>
    WindowsMediaFoundation = 1,

    /// <summary>Windows DirectShow source filter (the only choice before Windows 11).</summary>
    WindowsDirectShow = 2,

    /// <summary>Linux PipeWire <c>Video/Source</c> node.</summary>
    LinuxPipeWire = 3,
}

/// <summary>Pixel layouts accepted by the <c>Push*</c> methods.</summary>
public enum SharpCamPixelFormat
{
    /// <summary>Y plane followed by an interleaved UV plane at half resolution.</summary>
    Nv12 = 1,

    /// <summary>Packed Y0 U Y1 V.</summary>
    Yuy2 = 2,

    /// <summary>Bytes B, G, R, A per pixel (the usual Windows 32 bit bitmap).</summary>
    Bgra = 3,

    /// <summary>Bytes R, G, B, A per pixel.</summary>
    Rgba = 4,
}

/// <summary>Outcome of a native call. Mirrors <c>sharpcam_result</c>.</summary>
public enum SharpCamResult
{
    /// <summary>Success.</summary>
    Ok = 0,

    /// <summary>An argument was invalid (bad id, odd frame size, ...).</summary>
    InvalidArg = 1,

    /// <summary>The managed and native halves do not speak the same ABI version.</summary>
    AbiMismatch = 2,

    /// <summary>The requested backend does not exist on this operating system.</summary>
    UnsupportedOs = 3,

    /// <summary>PipeWire / Media Foundation is missing or not running.</summary>
    NoBackend = 4,

    /// <summary>Windows: <see cref="VirtualCamera.Install(SharpCamDevice, SharpCamBackend, string?)"/> has not been run for this device.</summary>
    NotInstalled = 5,

    /// <summary>Windows: the installed native library differs from the one in use; run <see cref="VirtualCamera.Install(SharpCamDevice, SharpCamBackend, string?)"/> again.</summary>
    UpdateRequired = 6,

    /// <summary>The operation needs an elevated process.</summary>
    AccessDenied = 7,

    /// <summary>The camera id is already in use or a file is locked.</summary>
    Busy = 8,

    /// <summary>Anything else; the exception message carries the reason.</summary>
    Failed = 9,
}

/// <summary>What a backend can do. Mirrors <c>sharpcam_caps</c>.</summary>
[Flags]
public enum SharpCamCaps
{
    /// <summary>No capabilities.</summary>
    None = 0,

    /// <summary>The device must be installed once per machine before it can be created.</summary>
    NeedsInstall = 1,

    /// <summary>Installing needs an elevated process.</summary>
    AdminInstall = 2,

    /// <summary><see cref="VirtualCamera.Rename"/> works at runtime without elevation.</summary>
    DynamicRename = 4,

    /// <summary>Pushed frames may change size at any time.</summary>
    DynamicResize = 8,
}

/// <summary>Identifies one virtual camera. The same id always means the same camera.</summary>
/// <param name="Id">Stable identifier, also used for the shared memory file and the registry key.</param>
/// <param name="Name">Name shown to applications.</param>
/// <param name="Manufacturer">Optional vendor name.</param>
public readonly record struct SharpCamDevice(Guid Id, string Name, string? Manufacturer = null);

/// <summary>Stream settings for <see cref="VirtualCamera.Create"/>.</summary>
/// <param name="Width">Default stream width announced to applications (even).</param>
/// <param name="Height">Default stream height announced to applications (even).</param>
/// <param name="FpsNumerator">Frame rate numerator.</param>
/// <param name="FpsDenominator">Frame rate denominator.</param>
/// <param name="MaxWidth">Largest frame that may be pushed (sizes the shared memory).</param>
/// <param name="MaxHeight">Largest frame that may be pushed.</param>
public readonly record struct SharpCamOptions(
    int Width = 1280,
    int Height = 720,
    int FpsNumerator = 30,
    int FpsDenominator = 1,
    int MaxWidth = 3840,
    int MaxHeight = 2160);

/// <summary>Custom installation paths for <see cref="VirtualCamera.Install(SharpCamDevice, SharpCamInstallOptions, SharpCamBackend)"/>.</summary>
/// <param name="InstallDirectory">Where the native library is copied to on Windows; null/empty = <c>%CommonProgramFiles%\SharpCam</c>.</param>
/// <param name="TransportDirectory">Base folder for Windows shared memory files; null/empty = <c>%ProgramData%\SharpCam</c>.</param>
public readonly record struct SharpCamInstallOptions(
    string? InstallDirectory = null,
    string? TransportDirectory = null);

/// <summary>Result of <see cref="VirtualCamera.Probe"/>.</summary>
/// <param name="Result">Ok when the camera can be created now; NotInstalled / UpdateRequired / NoBackend / ... otherwise.</param>
/// <param name="Backend">The backend that was resolved.</param>
/// <param name="Caps">What that backend can do.</param>
/// <param name="Installed">The device is registered on this machine (or needs no registration).</param>
/// <param name="UpdateRequired">The registered native library differs from the one in use.</param>
/// <param name="LibraryVersion">Version of the native library in use.</param>
/// <param name="InstalledVersion">Version of the registered native library, empty when not installed.</param>
/// <param name="Message">Why <paramref name="Result"/> is not Ok, empty otherwise.</param>
public readonly record struct SharpCamInfo(
    SharpCamResult Result,
    SharpCamBackend Backend,
    SharpCamCaps Caps,
    bool Installed,
    bool UpdateRequired,
    string LibraryVersion,
    string InstalledVersion,
    string Message)
{
    /// <summary>True when <see cref="Result"/> is Ok.</summary>
    public bool Ready => Result == SharpCamResult.Ok;
}

/// <summary>Thrown when a native call fails; <see cref="Result"/> tells why.</summary>
public sealed class SharpCamException : Exception
{
    /// <summary>The native result code.</summary>
    public SharpCamResult Result { get; }

    /// <summary>Creates the exception.</summary>
    public SharpCamException(SharpCamResult result, string message) : base($"{message} ({result})") => Result = result;

    /// <summary>Creates the exception.</summary>
    public SharpCamException(SharpCamResult result, string message, Exception inner) : base($"{message} ({result})", inner) => Result = result;
}
