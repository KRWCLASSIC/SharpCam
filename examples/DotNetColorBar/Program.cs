// SharpCam C# example: publishes a color bar test picture (with a moving marker) as a virtual camera and logs what it does.
//
//   dotnet-colorbar --install        register the camera on this machine (Windows: run elevated once per backend)
//   dotnet-colorbar                  run the camera until Ctrl+C
//   dotnet-colorbar --uninstall      remove the registration again
//   dotnet-colorbar --status         probe every backend of this OS and print what is installed
// Options: --id <guid>  --name <text>  --seconds <n>  --backend auto|mf|dshow|pipewire  --help
//
// While running in a console the backend can be switched without restarting:
//   m = Media Foundation   d = DirectShow   a = auto   s = status   q = quit
// A backend that is not installed is refused and the camera keeps running on the current one.
using System.Diagnostics;
using System.Runtime.InteropServices;
using SharpCam;

Guid id = Guid.Parse("6f1c0c3e-5c7a-4b61-9f58-0a0d5e8b7c12");
string name = "SharpCam ColorBar (C#)";
SharpCamBackend backend = SharpCamBackend.Auto;
int seconds = 0;
bool install = false, uninstall = false, status = false;

for (int i = 0; i < args.Length; i++)
{
    string Next() => i + 1 < args.Length ? args[++i] : "";
    switch (args[i])
    {
        case "--install": install = true; break;
        case "--uninstall": uninstall = true; break;
        case "--status": status = true; break;
        case "--help":
        case "-h":
        case "/?":
            PrintHelp();
            return 0;
        case "--id":
        {
            string value = Next();
            if (!Guid.TryParse(value, out id))
            {
                Console.Error.WriteLine($"'{value}' is not a GUID");
                return 2;
            }
            break;
        }
        case "--name": name = Next(); break;
        case "--seconds":
        {
            string value = Next();
            if (!int.TryParse(value, out seconds) || seconds < 0)
            {
                Console.Error.WriteLine($"'{value}' is not a number of seconds");
                return 2;
            }
            break;
        }
        case "--backend":
        {
            string value = Next();
            SharpCamBackend? parsed = value switch
            {
                "auto" => SharpCamBackend.Auto,
                "mf" => SharpCamBackend.WindowsMediaFoundation,
                "dshow" => SharpCamBackend.WindowsDirectShow,
                "pipewire" => SharpCamBackend.LinuxPipeWire,
                _ => null,
            };
            if (parsed is null)
            {
                Console.Error.WriteLine($"unknown backend '{value}' (auto, mf, dshow or pipewire)");
                return 2;
            }
            backend = parsed.Value;
            break;
        }
        default:
            Console.Error.WriteLine($"unknown argument '{args[i]}' (see --help)");
            return 2;
    }
}

var device = new SharpCamDevice(id, name, "SharpCam");
var app = new ColorBarApp(device);

Log.Info($"SharpCam color bar (C#) | pid {Environment.ProcessId} | {RuntimeInformation.ProcessArchitecture} | {RuntimeInformation.OSDescription} | " +
         $"elevated {Environment.IsPrivilegedProcess} | requested backend: {ColorBarApp.Flag(backend)}");

try
{
    if (status)
    {
        app.PrintStatus();
        return 0;
    }
    if (install)
    {
        Log.Info($"installing '{name}' for backend {backend}");
        var sw = Stopwatch.StartNew();
        VirtualCamera.Install(device, backend);
        Log.Info($"installed in {sw.Elapsed.TotalMilliseconds:F1} ms. Run `dotnet-colorbar --backend {ColorBarApp.Flag(backend)}` (without --install) to publish the camera.");
        return 0;
    }
    if (uninstall)
    {
        Log.Info($"removing '{name}' for backend {backend}");
        VirtualCamera.Uninstall(device, backend);
        Log.Info("uninstalled");
        return 0;
    }

    using var cts = new CancellationTokenSource();
    Console.CancelKeyPress += (_, e) => { e.Cancel = true; cts.Cancel(); };
    if (seconds > 0) cts.CancelAfter(TimeSpan.FromSeconds(seconds));
    return await app.RunAsync(backend, cts.Token);
}
catch (SharpCamException e)
{
    Log.Error(e.Message);
    return 1;
}

static void PrintHelp() => Console.WriteLine(
    """
    dotnet-colorbar: SharpCam color bar example

      dotnet-colorbar --install     register the camera for the chosen backend (Windows: elevated, once per backend)
      dotnet-colorbar               publish the camera until Ctrl+C
      dotnet-colorbar --uninstall   remove the registration
      dotnet-colorbar --status      probe all backends of this OS and print the result

    Options:
      --backend auto|mf|dshow|pipewire   which backend to use (default auto: Media Foundation on Windows 11)
      --id <guid>   --name <text>        camera identity (each backend registers it separately)
      --seconds <n>                      stop by itself after n seconds
      --help

    Keys while running (console): m Media Foundation, d DirectShow, a auto, s status, q quit.
    Example for applications that only list DirectShow cameras:
      dotnet-colorbar --backend dshow --install   (elevated)
      dotnet-colorbar --backend dshow
    """);

/// <summary>Timestamped console logging.</summary>
static class Log
{
    static void Write(TextWriter output, string tag, string message) =>
        output.WriteLine($"[{DateTime.Now:HH:mm:ss.fff}] {tag} {message}");

    public static void Info(string message) => Write(Console.Out, "INFO ", message);

    public static void Warn(string message) => Write(Console.Error, "WARN ", message);

    public static void Error(string message) => Write(Console.Error, "ERROR", message);
}

sealed class ColorBarApp(SharpCamDevice device)
{
    const int W = 1280, H = 720;
    const int ReportSeconds = 5;
    const int NoClientWarnSeconds = 10;

    readonly byte[] _pixels = new byte[W * H * 4];
    VirtualCamera? _camera;
    SharpCamBackend _active;
    int _frames;
    int _lastClients;
    long _liveSince;
    bool _warnedNoClient;
    bool _failed;
    bool _quit;

    public static string Flag(SharpCamBackend backend) => backend switch
    {
        SharpCamBackend.WindowsMediaFoundation => "mf",
        SharpCamBackend.WindowsDirectShow => "dshow",
        SharpCamBackend.LinuxPipeWire => "pipewire",
        _ => "auto",
    };

    static bool Usable(SharpCamInfo info) => info.Result is SharpCamResult.Ok or SharpCamResult.UpdateRequired;

    static void LogProbe(SharpCamBackend asked, SharpCamInfo info)
    {
        Log.Info($"probe {Flag(asked),-5} -> {info.Result} | backend {info.Backend} | caps {info.Caps} | library {info.LibraryVersion} | " +
                 $"installed {(info.Installed ? "yes" : "no")} ({(string.IsNullOrEmpty(info.InstalledVersion) ? "-" : info.InstalledVersion)}) | update required {info.UpdateRequired}");
        if (!string.IsNullOrEmpty(info.Message)) Log.Info($"probe {Flag(asked),-5}    {info.Message}");
    }

    // Where the frames of this camera live (Windows): %ProgramData%\SharpCam\<user sid>\<id>.shm
    string? FindTransport()
    {
        try
        {
            string root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "SharpCam");
            if (!Directory.Exists(root)) return null;
            foreach (string folder in Directory.EnumerateDirectories(root))
            {
                string file = Path.Combine(folder, device.Id.ToString("D") + ".shm");
                if (File.Exists(file)) return $"{file} ({new FileInfo(file).Length} bytes)";
            }
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
        }
        return null;
    }

    public void PrintStatus()
    {
        Log.Info($"status of {device.Id:D}:");
        SharpCamBackend[] list = OperatingSystem.IsWindows()
            ? [SharpCamBackend.WindowsMediaFoundation, SharpCamBackend.WindowsDirectShow]
            : [SharpCamBackend.LinuxPipeWire];
        foreach (SharpCamBackend b in list) LogProbe(b, VirtualCamera.Probe(device, b));
        LogProbe(SharpCamBackend.Auto, VirtualCamera.Probe(device, SharpCamBackend.Auto));
        Log.Info($"transport file: {FindTransport() ?? "(none yet)"}");
    }

    // probe -> create -> first frame -> start. On failure nothing is left running.
    bool BringUp(SharpCamBackend requested)
    {
        SharpCamInfo info = VirtualCamera.Probe(device, requested);
        LogProbe(requested, info);
        if (info.Result == SharpCamResult.NotInstalled)
        {
            Log.Error($"not installed for {info.Backend}: run `dotnet-colorbar --backend {Flag(info.Backend)} --install` from an elevated prompt once.");
            return false;
        }
        if (info.Result == SharpCamResult.UpdateRequired)
            Log.Warn("the installed copy is out of date, run --install again (elevated). Continuing with the old copy.");
        else if (!info.Ready)
        {
            Log.Error($"probe failed: {info.Result}: {info.Message}");
            return false;
        }

        Log.Info($"creating '{device.Name}' ({device.Id:D}) {W}x{H} @ 30 fps via {info.Backend}");
        long t = Stopwatch.GetTimestamp();
        VirtualCamera camera;
        try
        {
            camera = VirtualCamera.Create(device, new SharpCamOptions(W, H, 30, 1), requested);
        }
        catch (SharpCamException e)
        {
            Log.Error($"create failed: {e.Message}");
            return false;
        }
        Log.Info($"created in {Stopwatch.GetElapsedTime(t).TotalMilliseconds:F1} ms");

        try
        {
            Draw(_pixels, _frames);
            camera.PushBgra(_pixels, W, H);  // latched before start: picture from the very first moment

            t = Stopwatch.GetTimestamp();
            camera.Start();
            Log.Info($"started in {Stopwatch.GetElapsedTime(t).TotalMilliseconds:F1} ms");
        }
        catch (SharpCamException e)
        {
            Log.Error($"start failed: {e.Message}");
            camera.Dispose();
            return false;
        }

        _camera = camera;
        _active = camera.Backend;
        _lastClients = camera.ClientCount;
        _liveSince = Stopwatch.GetTimestamp();
        _warnedNoClient = false;
        Log.Info($"'{device.Name}' is live via {_active} (Ctrl+C to stop)");
        string? transport = FindTransport();
        if (transport is not null) Log.Info($"frames go through {transport}");
        return true;
    }

    void TearDown()
    {
        if (_camera is null) return;
        try
        {
            _camera.Stop();
        }
        catch (SharpCamException e)
        {
            Log.Warn($"stop: {e.Message}");
        }
        _camera.Dispose();
        _camera = null;
        Log.Info($"camera stopped ({_frames} frames pushed in total)");
    }

    void SwitchBackend(SharpCamBackend target)
    {
        SharpCamInfo info = VirtualCamera.Probe(device, target);
        if (!Usable(info))
        {
            Log.Warn($"cannot switch to {info.Backend}: {info.Result} ({info.Message}). Still running on {_active}.");
            if (info.Result == SharpCamResult.NotInstalled)
                Log.Warn($"install it first (elevated): dotnet-colorbar --backend {Flag(info.Backend)} --install");
            return;
        }
        if (info.Backend == _active)
        {
            Log.Info($"already running on {_active}");
            return;
        }
        Log.Info($"switching {_active} -> {info.Backend}");
        TearDown();
        if (!BringUp(target))
        {
            Log.Error("the switch failed and the camera is no longer running");
            _failed = true;
            _quit = true;
        }
    }

    void PollKeys()
    {
        while (Console.KeyAvailable)
        {
            switch (char.ToLowerInvariant(Console.ReadKey(intercept: true).KeyChar))
            {
                case 'm': SwitchBackend(SharpCamBackend.WindowsMediaFoundation); break;
                case 'd': SwitchBackend(SharpCamBackend.WindowsDirectShow); break;
                case 'a': SwitchBackend(SharpCamBackend.Auto); break;
                case 's': PrintStatus(); break;
                case 'q': Log.Info("quit requested"); _quit = true; break;
                default: Log.Info("keys: m Media Foundation, d DirectShow, a auto, s status, q quit"); break;
            }
            if (_quit) break;
        }
    }

    public async Task<int> RunAsync(SharpCamBackend requested, CancellationToken cancel)
    {
        if (!BringUp(requested)) return 1;

        bool keys = !Console.IsInputRedirected;
        Log.Info(keys ? "keys: m Media Foundation, d DirectShow, a auto, s status, q quit" : "keys: not available (input is redirected), use --backend");

        long begin = Stopwatch.GetTimestamp();
        long next = 0;  // microseconds since begin
        long windowStart = begin;
        int windowFrames = 0;
        double pushTotalMs = 0, pushMaxMs = 0;

        while (!cancel.IsCancellationRequested && !_quit)
        {
            if (keys) PollKeys();
            if (_quit || _camera is null) break;

            Draw(_pixels, _frames);
            long t = Stopwatch.GetTimestamp();
            try
            {
                _camera.PushBgra(_pixels, W, H);
            }
            catch (SharpCamException e)
            {
                Log.Error($"push failed: {e.Message}");
                _failed = true;
                break;
            }
            double pushMs = Stopwatch.GetElapsedTime(t).TotalMilliseconds;
            _frames++;
            windowFrames++;
            pushTotalMs += pushMs;
            if (pushMs > pushMaxMs) pushMaxMs = pushMs;

            int clients = _camera.ClientCount;
            if (clients != _lastClients)
            {
                Log.Info($"client count {_lastClients} -> {clients} ({Stopwatch.GetElapsedTime(_liveSince).TotalSeconds:F1} s after the camera went live)");
                _lastClients = clients;
            }
            if (!_warnedNoClient && clients == 0 && Stopwatch.GetElapsedTime(_liveSince).TotalSeconds > NoClientWarnSeconds)
            {
                Log.Warn($"no application has opened the camera {NoClientWarnSeconds} s after it went live ({_active}). Pick it in the application's camera list.");
                _warnedNoClient = true;
            }

            double window = Stopwatch.GetElapsedTime(windowStart).TotalSeconds;
            if (window >= ReportSeconds)
            {
                Log.Info($"{_active} | frames {_frames} ({windowFrames / window:F1}/s) | clients {clients} | push avg {pushTotalMs / windowFrames:F2} ms, max {pushMaxMs:F2} ms");
                windowStart = Stopwatch.GetTimestamp();
                windowFrames = 0;
                pushTotalMs = pushMaxMs = 0;
            }

            next += 33_333;
            long wait = next - (long)(Stopwatch.GetElapsedTime(begin).TotalMilliseconds * 1000);
            if (wait > 0)
            {
                try
                {
                    await Task.Delay(TimeSpan.FromMicroseconds(wait), cancel);
                }
                catch (OperationCanceledException)
                {
                    break;
                }
            }
        }
        Log.Info("stopping");
        TearDown();
        return _failed ? 1 : 0;
    }

    static void Draw(byte[] bgra, int frame)
    {
        ReadOnlySpan<byte> bars = [255, 255, 255, 255, 255, 0, 0, 255, 255, 0, 255, 0, 255, 0, 255, 255, 0, 0, 0, 0, 255];  // 7 x (R,G,B)
        for (int y = 0; y < H; y++)
        {
            for (int x = 0; x < W; x++)
            {
                int bar = x * 7 / W;
                byte r = bars[bar * 3], g = bars[bar * 3 + 1], b = bars[bar * 3 + 2];
                if (y > H * 3 / 4) r = g = b = (byte)(x * 255 / W);  // lower quarter: grey ramp
                int p = (y * W + x) * 4;
                bgra[p] = b;
                bgra[p + 1] = g;
                bgra[p + 2] = r;
                bgra[p + 3] = 255;
            }
        }
        int box = H / 8, x0 = frame * 6 % (W - box), y0 = H * 3 / 4 + (H / 4 - box) / 2;
        byte shade = (byte)((frame / 15) % 2 == 1 ? 0 : 255);  // blinks twice a second
        for (int y = y0; y < y0 + box; y++)
            for (int x = x0; x < x0 + box; x++)
            {
                int p = (y * W + x) * 4;
                bgra[p] = bgra[p + 1] = bgra[p + 2] = shade;
            }
    }
}
