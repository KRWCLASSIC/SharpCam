// SharpCam C example: publishes a color bar test picture (with a moving marker so you can see it is live) as a
// virtual camera, and logs what it does.
//
//   cpp-colorbar --install            register the camera on this machine (Windows: run elevated once per backend)
//   cpp-colorbar                      run the camera until Ctrl+C
//   cpp-colorbar --uninstall          remove the registration again
//   cpp-colorbar --status             probe every backend of this OS and print what is installed
// Options: --id <uuid>  --name <text>  --seconds <n>  --backend auto|mf|dshow|pipewire  --help
//
// While running on Windows (console input only) the backend can be switched without restarting:
//   m = Media Foundation   d = DirectShow   a = auto   s = status   q = quit
// A backend that is not installed is refused and the camera keeps running on the current one.
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <conio.h>
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif

#include "sharpcam/sharpcam.h"

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kWidth = 1280;
constexpr uint32_t kHeight = 720;
constexpr int kReportSeconds = 5;      // statistics line interval
constexpr int kNoClientWarnSeconds = 10;

volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

// ---- logging ------------------------------------------------------------------------------------------------------

void vlog(std::FILE* out, const char* tag, const char* fmt, std::va_list ap) {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    const long ms = static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    std::fprintf(out, "[%02d:%02d:%02d.%03ld] %s ", tm.tm_hour, tm.tm_min, tm.tm_sec, ms, tag);
    std::vfprintf(out, fmt, ap);
    std::fputc('\n', out);
    std::fflush(out);
}

void logi(const char* fmt, ...) {
    std::va_list ap;
    va_start(ap, fmt);
    vlog(stdout, "INFO ", fmt, ap);
    va_end(ap);
}

void logw(const char* fmt, ...) {
    std::va_list ap;
    va_start(ap, fmt);
    vlog(stderr, "WARN ", fmt, ap);
    va_end(ap);
}

void loge(const char* fmt, ...) {
    std::va_list ap;
    va_start(ap, fmt);
    vlog(stderr, "ERROR", fmt, ap);
    va_end(ap);
}

// ---- helpers ------------------------------------------------------------------------------------------------------

std::string last_error(sharpcam_handle h) {
    char buf[512];
    size_t n = sharpcam_last_error(h, buf, sizeof(buf));
    return std::string(buf, n < sizeof(buf) ? n : sizeof(buf) - 1);
}

const char* backend_name(sharpcam_backend b) {
    switch (b) {
        case SHARPCAM_BACKEND_AUTO: return "auto";
        case SHARPCAM_BACKEND_WIN_MF: return "media-foundation";
        case SHARPCAM_BACKEND_WIN_DSHOW: return "directshow";
        case SHARPCAM_BACKEND_LINUX_PIPEWIRE: return "pipewire";
    }
    return "unknown";
}

const char* backend_flag(sharpcam_backend b) {
    switch (b) {
        case SHARPCAM_BACKEND_AUTO: return "auto";
        case SHARPCAM_BACKEND_WIN_MF: return "mf";
        case SHARPCAM_BACKEND_WIN_DSHOW: return "dshow";
        case SHARPCAM_BACKEND_LINUX_PIPEWIRE: return "pipewire";
    }
    return "auto";
}

std::string caps_text(uint32_t caps) {
    std::string s;
    auto add = [&](uint32_t bit, const char* text) {
        if (caps & bit) s += (s.empty() ? "" : ",") + std::string(text);
    };
    add(SHARPCAM_CAP_NEEDS_INSTALL, "needs-install");
    add(SHARPCAM_CAP_ADMIN_INSTALL, "admin-install");
    add(SHARPCAM_CAP_DYNAMIC_RENAME, "dynamic-rename");
    add(SHARPCAM_CAP_DYNAMIC_RESIZE, "dynamic-resize");
    return s.empty() ? "none" : s;
}

int process_id() {
#ifdef _WIN32
    return _getpid();
#else
    return static_cast<int>(getpid());
#endif
}

double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

struct Probe {
    sharpcam_result result = SHARPCAM_OK;
    sharpcam_info info{};
    std::string message;
};

Probe probe(const sharpcam_device_desc& dev, sharpcam_backend backend) {
    Probe p;
    p.info.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_info);
    p.result = sharpcam_probe(&dev, backend, &p.info);
    if (p.result != SHARPCAM_OK) p.message = last_error(nullptr);
    return p;
}

bool usable(const Probe& p) { return p.result == SHARPCAM_OK || p.result == SHARPCAM_ERR_UPDATE_REQUIRED; }

void log_probe(const Probe& p, sharpcam_backend asked) {
    logi("probe %-5s -> %s | backend %s | caps %s | library %s | installed %s (%u) | update required %u", backend_flag(asked),
         sharpcam_result_name(p.result), backend_name(p.info.backend), caps_text(p.info.caps).c_str(), p.info.library_version,
         p.info.installed_version[0] ? p.info.installed_version : "-", p.info.installed, p.info.update_required);
    if (!p.message.empty()) logi("probe %-5s    %s", backend_flag(asked), p.message.c_str());
}

// Where the frames of this camera live (Windows): %ProgramData%\SharpCam\<user sid>\<id>.shm
std::string find_transport(std::string id) {
#ifdef _WIN32
    try {
        for (char& c : id) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const char* program_data = std::getenv("ProgramData");
        if (!program_data) return {};
        std::error_code ec;
        std::filesystem::directory_iterator it(std::filesystem::path(program_data) / "SharpCam", ec), end;
        while (!ec && it != end) {
            const auto file = it->path() / (id + ".shm");
            std::error_code ec2;
            if (std::filesystem::exists(file, ec2)) return file.string() + " (" + std::to_string(std::filesystem::file_size(file, ec2)) + " bytes)";
            it.increment(ec);
        }
    } catch (...) {
    }
#else
    (void)id;
#endif
    return {};
}

// SMPTE style bars plus a marker that sweeps along the bottom: if the marker moves, frames are flowing.
void draw(std::vector<uint8_t>& bgra, uint32_t w, uint32_t h, uint32_t frame) {
    static const uint8_t bars[7][3] = {{255, 255, 255}, {255, 255, 0}, {0, 255, 255}, {0, 255, 0}, {255, 0, 255}, {255, 0, 0}, {0, 0, 255}};  // R,G,B
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t* row = &bgra[static_cast<size_t>(y) * w * 4];
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t* c = bars[x * 7 / w];
            uint8_t r = c[0], g = c[1], b = c[2];
            if (y > h * 3 / 4) {  // lower quarter: grey ramp
                r = g = b = static_cast<uint8_t>(x * 255 / w);
            }
            row[x * 4 + 0] = b;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = r;
            row[x * 4 + 3] = 255;
        }
    }
    const uint32_t box = h / 8;
    const uint32_t x0 = (frame * 6) % (w - box);
    const uint32_t y0 = h * 3 / 4 + (h / 4 - box) / 2;
    for (uint32_t y = y0; y < y0 + box; ++y) {
        for (uint32_t x = x0; x < x0 + box; ++x) {
            uint8_t* p = &bgra[(static_cast<size_t>(y) * w + x) * 4];
            p[0] = p[1] = p[2] = (frame / 15) % 2 ? 0 : 255;  // blinks twice a second
        }
    }
}

void print_help() {
    std::puts(
        "cpp-colorbar: SharpCam color bar example\n"
        "\n"
        "  cpp-colorbar --install     register the camera for the chosen backend (Windows: elevated, once per backend)\n"
        "  cpp-colorbar               publish the camera until Ctrl+C\n"
        "  cpp-colorbar --uninstall   remove the registration\n"
        "  cpp-colorbar --status      probe all backends of this OS and print the result\n"
        "\n"
        "Options:\n"
        "  --backend auto|mf|dshow|pipewire   which backend to use (default auto: Media Foundation on Windows 11)\n"
        "  --id <uuid>   --name <text>        camera identity (each backend registers it separately)\n"
        "  --seconds <n>                      stop by itself after n seconds\n"
        "  --help\n"
        "\n"
        "Keys while running (Windows console): m Media Foundation, d DirectShow, a auto, s status, q quit.\n"
        "Example for applications that only list DirectShow cameras:\n"
        "  cpp-colorbar --backend dshow --install   (elevated)\n"
        "  cpp-colorbar --backend dshow");
}

// ---- the application ----------------------------------------------------------------------------------------------

struct App {
    sharpcam_device_desc dev{};
    std::string id;
    std::string name;

    sharpcam_handle cam = nullptr;
    sharpcam_backend active = SHARPCAM_BACKEND_AUTO;  // what the running camera resolved to
    std::vector<uint8_t> pixels = std::vector<uint8_t>(static_cast<size_t>(kWidth) * kHeight * 4);
    sharpcam_frame frame{};
    uint32_t frames = 0;
    uint32_t last_clients = 0;
    Clock::time_point live_since;
    bool warned_no_client = false;
    int exit_code = 0;

    void prepare_frame() {
        frame.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_frame);
        frame.format = SHARPCAM_PIXFMT_BGRA;
        frame.width = kWidth;
        frame.height = kHeight;
        frame.data = pixels.data();
        frame.stride = kWidth * 4;
    }

    // probe -> create -> first frame -> start. On failure nothing is left running.
    bool bring_up(sharpcam_backend requested) {
        Probe p = probe(dev, requested);
        log_probe(p, requested);
        if (p.result == SHARPCAM_ERR_NOT_INSTALLED) {
            loge("not installed for %s: run `cpp-colorbar --backend %s --install` from an elevated prompt once.", backend_name(p.info.backend),
                 backend_flag(p.info.backend));
            return false;
        }
        if (p.result == SHARPCAM_ERR_UPDATE_REQUIRED) {
            logw("the installed copy is out of date, run --install again (elevated). Continuing with the old copy.");
        } else if (p.result != SHARPCAM_OK) {
            loge("probe failed: %s (%s)", sharpcam_result_name(p.result), p.message.c_str());
            return false;
        }

        sharpcam_config cfg{};
        cfg.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_config);
        cfg.device = dev;
        cfg.backend = requested;
        cfg.width = kWidth;
        cfg.height = kHeight;
        cfg.fps_num = 30;
        cfg.fps_den = 1;

        logi("creating '%s' (%s) %ux%u @ 30 fps via %s", name.c_str(), id.c_str(), kWidth, kHeight, backend_name(p.info.backend));
        auto t = Clock::now();
        sharpcam_handle h = nullptr;
        sharpcam_result r = sharpcam_create(&cfg, &h);
        if (r != SHARPCAM_OK) {
            loge("create failed: %s (%s)", sharpcam_result_name(r), last_error(nullptr).c_str());
            return false;
        }
        logi("created in %.1f ms", ms_since(t));

        // Push one frame before start: it is latched, so the camera shows picture from its very first moment.
        draw(pixels, kWidth, kHeight, frames);
        r = sharpcam_push_frame(h, &frame);
        if (r != SHARPCAM_OK) {
            loge("first push failed: %s (%s)", sharpcam_result_name(r), last_error(h).c_str());
            sharpcam_destroy(h);
            return false;
        }

        t = Clock::now();
        r = sharpcam_start(h);
        if (r != SHARPCAM_OK) {
            loge("start failed: %s (%s)", sharpcam_result_name(r), last_error(h).c_str());
            sharpcam_destroy(h);
            return false;
        }
        logi("started in %.1f ms", ms_since(t));

        cam = h;
        active = p.info.backend;
        last_clients = sharpcam_client_count(cam);
        live_since = Clock::now();
        warned_no_client = false;
        logi("'%s' is live via %s (Ctrl+C to stop)", name.c_str(), backend_name(active));
        const std::string transport = find_transport(id);
        if (!transport.empty()) logi("frames go through %s", transport.c_str());
        return true;
    }

    void tear_down() {
        if (!cam) return;
        sharpcam_result r = sharpcam_stop(cam);
        if (r != SHARPCAM_OK) logw("stop: %s (%s)", sharpcam_result_name(r), last_error(cam).c_str());
        sharpcam_destroy(cam);
        cam = nullptr;
        logi("camera stopped (%u frames pushed in total)", frames);
    }

    void switch_backend(sharpcam_backend target) {
        Probe p = probe(dev, target);
        if (!usable(p)) {
            logw("cannot switch to %s: %s (%s). Still running on %s.", backend_name(p.info.backend), sharpcam_result_name(p.result), p.message.c_str(),
                 backend_name(active));
            if (p.result == SHARPCAM_ERR_NOT_INSTALLED)
                logw("install it first (elevated): cpp-colorbar --backend %s --install", backend_flag(p.info.backend));
            return;
        }
        if (p.info.backend == active) {
            logi("already running on %s", backend_name(active));
            return;
        }
        logi("switching %s -> %s", backend_name(active), backend_name(p.info.backend));
        tear_down();
        if (!bring_up(target)) {
            loge("the switch failed and the camera is no longer running");
            exit_code = 1;
            g_stop = 1;
        }
    }

    void print_status() const {
        logi("status of %s:", id.c_str());
        sharpcam_backend list[] = {
#ifdef _WIN32
            SHARPCAM_BACKEND_WIN_MF, SHARPCAM_BACKEND_WIN_DSHOW
#else
            SHARPCAM_BACKEND_LINUX_PIPEWIRE
#endif
        };
        for (sharpcam_backend b : list) log_probe(probe(dev, b), b);
        log_probe(probe(dev, SHARPCAM_BACKEND_AUTO), SHARPCAM_BACKEND_AUTO);
        const std::string transport = find_transport(id);
        logi("transport file: %s", transport.empty() ? "(none yet)" : transport.c_str());
    }

    void poll_keys() {
#ifdef _WIN32
        while (_kbhit()) {
            switch (_getch()) {
                case 'm': case 'M': switch_backend(SHARPCAM_BACKEND_WIN_MF); break;
                case 'd': case 'D': switch_backend(SHARPCAM_BACKEND_WIN_DSHOW); break;
                case 'a': case 'A': switch_backend(SHARPCAM_BACKEND_AUTO); break;
                case 's': case 'S': print_status(); break;
                case 'q': case 'Q': logi("quit requested"); g_stop = 1; break;
                default: logi("keys: m Media Foundation, d DirectShow, a auto, s status, q quit"); break;
            }
            if (g_stop) break;
        }
#endif
    }

    int run(sharpcam_backend requested, int seconds) {
        if (!bring_up(requested)) return 1;

        bool keys = false;
#ifdef _WIN32
        keys = _isatty(_fileno(stdin)) != 0;
#endif
        logi(keys ? "keys: m Media Foundation, d DirectShow, a auto, s status, q quit" : "keys: not available (input is not a console), use --backend");

        std::signal(SIGINT, on_signal);
        std::signal(SIGTERM, on_signal);
        const auto begin = Clock::now();
        auto next_tick = begin;
        auto next_report = begin + std::chrono::seconds(kReportSeconds);
        uint32_t window_frames = 0;
        double push_total_ms = 0, push_max_ms = 0;

        while (!g_stop) {
            if (keys) poll_keys();
            if (g_stop) break;

            draw(pixels, kWidth, kHeight, frames);
            const auto t = Clock::now();
            const sharpcam_result r = sharpcam_push_frame(cam, &frame);
            const double push_ms = ms_since(t);
            if (r != SHARPCAM_OK) {
                loge("push failed: %s (%s)", sharpcam_result_name(r), last_error(cam).c_str());
                exit_code = 1;
                break;
            }
            ++frames;
            ++window_frames;
            push_total_ms += push_ms;
            if (push_ms > push_max_ms) push_max_ms = push_ms;

            const uint32_t clients = sharpcam_client_count(cam);
            if (clients != last_clients) {
                logi("client count %u -> %u (%.1f s after the camera went live)", last_clients, clients,
                     std::chrono::duration<double>(Clock::now() - live_since).count());
                last_clients = clients;
            }
            if (!warned_no_client && clients == 0 && Clock::now() - live_since > std::chrono::seconds(kNoClientWarnSeconds)) {
                logw("no application has opened the camera %d s after it went live (%s). Pick it in the application's camera list.",
                     kNoClientWarnSeconds, backend_name(active));
                warned_no_client = true;
            }

            const auto now = Clock::now();
            if (now >= next_report) {
                const double secs = std::chrono::duration<double>(now - (next_report - std::chrono::seconds(kReportSeconds))).count();
                logi("%s | frames %u (%.1f/s) | clients %u | push avg %.2f ms, max %.2f ms", backend_name(active), frames,
                     secs > 0 ? window_frames / secs : 0.0, clients, window_frames ? push_total_ms / window_frames : 0.0, push_max_ms);
                window_frames = 0;
                push_total_ms = push_max_ms = 0;
                next_report += std::chrono::seconds(kReportSeconds);
            }
            if (seconds && now - begin > std::chrono::seconds(seconds)) {
                logi("--seconds %d reached", seconds);
                break;
            }
            next_tick += std::chrono::microseconds(33333);
            std::this_thread::sleep_until(next_tick);
        }
        logi("stopping");
        tear_down();
        return exit_code;
    }
};

}  // namespace

int main(int argc, char** argv) {
    App app;
    app.id = "6f1c0c3e-5c7a-4b61-9f58-0a0d5e8b7c11";
    app.name = "SharpCam ColorBar (C++)";
    sharpcam_backend backend = SHARPCAM_BACKEND_AUTO;
    int seconds = 0;
    bool install = false, uninstall = false, status = false;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--install") install = true;
        else if (a == "--uninstall") uninstall = true;
        else if (a == "--status") status = true;
        else if (a == "--help" || a == "-h" || a == "/?") {
            print_help();
            return 0;
        } else if (a == "--id") app.id = next();
        else if (a == "--name") app.name = next();
        else if (a == "--seconds") seconds = std::atoi(next());
        else if (a == "--backend") {
            const std::string b = next();
            if (b == "auto") backend = SHARPCAM_BACKEND_AUTO;
            else if (b == "mf") backend = SHARPCAM_BACKEND_WIN_MF;
            else if (b == "dshow") backend = SHARPCAM_BACKEND_WIN_DSHOW;
            else if (b == "pipewire") backend = SHARPCAM_BACKEND_LINUX_PIPEWIRE;
            else {
                std::fprintf(stderr, "unknown backend '%s' (auto, mf, dshow or pipewire)\n", b.c_str());
                return 2;
            }
        } else {
            std::fprintf(stderr, "unknown argument '%s' (see --help)\n", a.c_str());
            return 2;
        }
    }

    logi("SharpCam color bar (C++) | pid %d | %d bit | requested backend: %s", process_id(), static_cast<int>(sizeof(void*) * 8), backend_flag(backend));
    if (sharpcam_abi_version() != SHARPCAM_ABI_VERSION) {
        loge("sharpcam ABI %u, this program was built for %u", sharpcam_abi_version(), SHARPCAM_ABI_VERSION);
        return 1;
    }
    logi("library ABI %u, header version %s", sharpcam_abi_version(), SHARPCAM_VERSION_STRING);

    app.dev.struct_size = SHARPCAM_STRUCT_SIZE(sharpcam_device_desc);
    app.dev.id = app.id.c_str();
    app.dev.friendly_name = app.name.c_str();
    app.dev.manufacturer = "SharpCam";

    if (status) {
        app.print_status();
        return 0;
    }
    if (install) {
        logi("installing '%s' for backend %s", app.name.c_str(), backend_name(backend));
        const auto t = Clock::now();
        const sharpcam_result r = sharpcam_install(&app.dev, backend, nullptr);
        if (r != SHARPCAM_OK) {
            loge("install failed: %s (%s)", sharpcam_result_name(r), last_error(nullptr).c_str());
            return 1;
        }
        logi("installed in %.1f ms. Run `cpp-colorbar --backend %s` (without --install) to publish the camera.", ms_since(t), backend_flag(backend));
        return 0;
    }
    if (uninstall) {
        logi("removing '%s' for backend %s", app.name.c_str(), backend_name(backend));
        const sharpcam_result r = sharpcam_uninstall(&app.dev, backend);
        if (r != SHARPCAM_OK) {
            loge("uninstall failed: %s (%s)", sharpcam_result_name(r), last_error(nullptr).c_str());
            return 1;
        }
        logi("uninstalled");
        return 0;
    }

    app.prepare_frame();
    return app.run(backend, seconds);
}
