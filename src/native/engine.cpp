// SPDX-License-Identifier: MIT
// The native engine's window thread (native.h): the window and its
// messages, the menu (Dear ImGui's frames are built here), the keys, the IPC
// commands, the sound. The render thread (renderer.h) does everything on the
// GPU; a frame thread moves frames from the FrameSlot into the presenter's
// upload ring; the capture thread is Glasir.exe's.
#include "native.h"

#include <share.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <deque>
#include <format>
#include <mutex>
#include <thread>
#include <vector>

#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>

#include "audio_core.h"
#include "audio_engine.h"
#include "display_hdr.h"
#include "ini_edit.h"
#include "ipc_server.h"
#include "log.h"
#include "native_menu.h"
#include "native_util.h"
#include "nv_low_latency.h"
#include "presenter.h"
#include "renderer.h"
#include "screenshot.h"
#include "seams.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

namespace glasir::native {
namespace {

constexpr wchar_t kWindowClass[] = L"GlasirNative";
constexpr double kToastFade = 0.25;  // seconds a toast takes to fade out
constexpr float kPaperNits = 203.0f; // BT.2408's reference white: the menu, and SDR in HDR
constexpr float kHudPaperNits = 110.0f;  // the classic engine's: a steady corner HUD, dimmer on OLED in HDR
constexpr double kOverlayTick = 1.0 / 60.0;  // the menu and toasts are built again this often

std::string windows_font(const char *file) {
    char dir[MAX_PATH];
    const UINT n = GetWindowsDirectoryA(dir, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    const std::string path = std::string(dir) + "\\Fonts\\" + file;
    return GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES ? std::string() : path;
}

// logs\audio.log, as glasir_audio.dll writes it for the classic engine.
class AudioLog {
public:
    void open(const std::wstring &path) {
        std::lock_guard<std::mutex> lock(m_);
        if (!path.empty()) file_ = _wfsopen(path.c_str(), L"w", _SH_DENYNO);  // shared: a bug report reads it
    }
    void close() {
        std::lock_guard<std::mutex> lock(m_);
        if (file_) fclose(file_);
        file_ = nullptr;
    }
    void line(const std::string &text) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        std::lock_guard<std::mutex> lock(m_);
        if (!file_) return;
        fprintf(file_, "%02u:%02u:%02u.%03u %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, text.c_str());
        fflush(file_);
    }

private:
    std::mutex m_;
    FILE *file_ = nullptr;
};
AudioLog g_audio_log;

// Keeps the display and PC awake while the native window is showing video
// (released when minimized and on exit). Uses Windows Power Requests so
// `powercfg /requests` names Glasir and its reason, falling back to
// SetThreadExecutionState if PowerCreateRequest fails.
class KeepAwake {
public:
    KeepAwake() {
        REASON_CONTEXT ctx{};
        ctx.Version = POWER_REQUEST_CONTEXT_VERSION;
        ctx.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
        wchar_t reason[] = L"Displaying capture video";
        ctx.Reason.SimpleReasonString = reason;
        req_ = PowerCreateRequest(&ctx);
        if (req_ == INVALID_HANDLE_VALUE) req_ = nullptr;
    }
    ~KeepAwake() {
        set(false);
        if (req_) CloseHandle(req_);
    }
    KeepAwake(const KeepAwake &) = delete;
    KeepAwake &operator=(const KeepAwake &) = delete;

    void set(bool on) {
        if (on == active_) return;
        if (on) {
            if (req_) {
                display_ = PowerSetRequest(req_, PowerRequestDisplayRequired) != FALSE;
                system_ = PowerSetRequest(req_, PowerRequestSystemRequired) != FALSE;
            }
            if (!display_ && !system_) {
                SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
                fallback_ = true;
            }
        } else {
            if (display_) PowerClearRequest(req_, PowerRequestDisplayRequired);
            if (system_) PowerClearRequest(req_, PowerRequestSystemRequired);
            display_ = system_ = false;
            if (fallback_) {
                SetThreadExecutionState(ES_CONTINUOUS);
                fallback_ = false;
            }
        }
        active_ = on;
    }

    bool active() const { return active_; }

private:
    HANDLE req_ = nullptr;
    bool active_ = false;
    bool display_ = false;
    bool system_ = false;
    bool fallback_ = false;
};

// What the IPC thread may read: copied from the engine's thread.
struct Status {
    UINT64 new_frames = 0, presented = 0, dropped = 0, generated = 0, keepalives = 0, stage_runs = 0;
    double shown_fps = 0, refresh_hz = 0;
    std::string chroma = "hybrid";
    std::string antialiasing = "off";
    bool aa_failed = false;
    std::string smaa_quality = "high";
    std::string upscaler, scaling_way, sharpen = "off", sharpen_method = "rcas", order, framegen = "off", framegen_why;
    std::string dlss5 = "off", dlss5_why, dlss5_way;
    UINT dlss5_w = 0, dlss5_h = 0;
    UINT64 dlss5_evaluates = 0, dlss5_resets = 0;
    Dlss5Settings dlss5_set;
    int dlss5_preset_now = -1, dlss5_passes_now = 0;
    UINT dlss5_out_w = 0, dlss5_out_h = 0;
    double dlss5_ms = 0, dlss5_motion_ms = 0, dlss5_evaluate_ms = 0, dlss5_resolve_ms = 0, upscale_ms = 0, stages_ms = 0;
    double dlss5_white_now = 0, dlss5_key_nits = 0;
    int scale_to = 0, multiplier = 2, framegen_now = 1;
    std::string scaling = "mpv", scaling_quality = "medium", vsr = "unavailable", sr = "unavailable", vsr_why, sr_why;
    std::string rtx_hdr = "off", rtx_hdr_setting = "0", framegen_method = "glasir", vfg = "off", vfg_why;
    std::string vfg_quality = "auto", vfg_mode = "medium";
    std::string low_latency = "off", low_latency_driver = "unknown";
    bool reflex = false;
    bool tearing_now = false;
    double interval_mean = 0, interval_sd = 0, interval_max = 0;
    UINT64 test_runs = 0;
    std::string test_input;
    int width = 0, height = 0;
    std::string pixelformat;
    bool hdr = false, output_hdr = false, full_range = false;
    std::string picture = "auto", window = "borderless", colorspace, windows_hdr = "unknown", adapter;
    bool fullscreen = false, tearing = false;
    int volume = 100, boost = 100, delay = 0;
    bool mute = false;
    std::string audio_status = "off";
    std::string audio_stats;
    bool menu = false, hud = false;
    int menu_tab = 0;
    UINT64 menu_frames = 0, hud_frames = 0, toasts = 0;
    std::string toast;
    UINT swap_chains = 0, windows = 0;
    int gsync = -1;
    UINT64 screenshots = 0;
    std::vector<std::string> screenshot_files;
    UINT64 captures = 0, bug_reports = 0;  // F9's frames saved, bug reports finished
    std::string capture_folder;            // the last frames' folder ("" none)
    std::string screenshot_error;
    HWND hwnd = nullptr;
    int client_w = 0, client_h = 0;
    RECT picture_rect{};
    double fps = 0;
};

class Engine {
public:
    Engine(const Config &c, Result &r) : c_(c), r_(r), audio_([](const std::string &t) { g_audio_log.line(t); }) {}
    int run(std::wstring &error);

private:
    // ------------------------------------------------ window
    static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT on_message(UINT msg, WPARAM wp, LPARAM lp);
    bool create_window(std::wstring &error);
    void place_window();
    void set_mode(bool fullscreen, bool borderless);

    // ------------------------------------------------ what happens
    void act(Action a);
    void toast(const std::string &text, double seconds = 1.5);
    void set_volume(int v, bool say);
    void set_mute(bool m, bool say);
    void set_boost(int b, bool say);
    void set_delay(int d, bool say);
    void update_gain() { audio_.gain = audio::output_gain(volume_, boost_, mute_); }
    void set_picture(Picture p, bool save);
    void follow_picture();
    void screenshot();
    void poll_screenshot();
    void bug_report();
    void capture_frames(bool report);
    void poll_capture();
    void start_report(const std::wstring &frames, const std::wstring &why_none);
    void run_commands();
    void command(const std::vector<std::string> &w);
    void save(const char *section, const char *key, const std::string &value);
    void open_menu(bool open);
    void build_overlay(bool force);
    void apply(const MenuChanges &changes);
    void set_framegen(bool on, bool say);
    void set_dlss5(bool on, bool say, bool keep);
    void set_dlss5_settings(const Dlss5Settings &n);
    void set_multiplier(int m);
    void set_scaling(Scaling s);
    void set_sharpen(int s);
    void set_chroma(Chroma mode);
    void set_antialiasing(AntiAliasing mode);
    void set_smaa_quality(int q);
    void set_sharpen_method(int m);
    void set_scale_to(int lines);
    void set_enhance_first(bool on);
    void set_scaling_quality(int q);
    void set_rtx_hdr(bool on);
    void set_low_latency(int mode);
    void set_framegen_nvidia(bool on);
    void set_nvidia_quality(int q);
    RenderSettings render_settings() const;
    void push_settings() { renderer_->update(render_settings()); }
    MenuModel model() const;
    void publish();
    std::optional<std::string> property(const std::string &name);
    void periodic();

    const Config &c_;
    Result &r_;
    HWND hwnd_ = nullptr;
    KeepAwake awake_;
    UINT windows_made_ = 0;
    Presenter presenter_;
    std::unique_ptr<Renderer> renderer_;
    RenderStatus rs_;  // the render thread's, as last read
    std::recursive_mutex imgui_m_;  // Dear ImGui's state: recursive because Win32 SetCapture/ReleaseCapture re-enters WndProc
    IpcServer ipc_;
    audio::Engine audio_;

    // The picture's stages, as the menu and the keys leave them.
    Scaling scaling_ = Scaling::Mpv;
    Chroma chroma_ = Chroma::Hybrid;
    AntiAliasing antialiasing_ = AntiAliasing::Off;
    int smaa_quality_ = 2;
    int sharpen_ = 0, sharpen_method_ = 0, scale_to_ = 0, multiplier_ = 2;
    bool enhance_first_ = false, framegen_ = true, dlss5_ = false;
    // DLSS 5's settings ([dlss5]): the choices and switches are kept in
    // glasir.ini when chosen, the sliders at the end (as the volume). The
    // resolution scale goes to the render thread once it has held 0.3 s
    // (each size makes the features again: not at every step of a drag).
    Dlss5Settings d5_;
    int d5_scale_applied_ = 100;
    double d5_scale_at_ = -1;  // when the menu's scale last changed (-1: applied)
    int scaling_quality_ = 1;       // NVIDIA SR's: 0 low .. 3 ultra
    int low_latency_ = 0;           // NVIDIA Reflex: 0 off, 1 on, 2 boost
    bool framegen_nvidia_ = false;  // [framegen] method = nvidia
    int nvidia_quality_ = 3;        // its model: 0 low, 1 medium, 2 high, 3 auto
    bool rtx_hdr_ = false;          // [video] rtx_hdr: SDR through RTX Video HDR while Picture = HDR
    bool rtx_now_ = false;          // ... doing so now (the signal is SDR)
    bool nvidia_gpu_ = false;       // the presenter's GPU is NVIDIA's
    std::string last_vfg_, last_rtx_;  // the render thread's states, as last logged
    UINT64 output_check_ = 0;
    std::shared_ptr<OverlayFrame> overlay_;
    UINT64 overlay_generation_ = 0;
    double overlay_built_ = 0;
    bool overlay_menu_ = false;  // the overlay built last had the menu or a toast
    float styled_scale_ = 0;  // the theme was applied at this scale (a member: a restarted engine applies it again)

    // The frame thread.
    std::thread frames_;
    std::atomic<bool> stop_frames_{false};

    // State, on the engine's thread.
    bool quit_ = false;
    bool fullscreen_ = false, borderless_ = true;
    bool restore_borderless_ = true;  // what leaving full screen goes back to
    RECT windowed_rect_{};  // where the window was, to go back to
    Picture picture_ = Picture::Auto;
    bool shown_hdr_ = false;
    bool picture_by_menu_ = false;
    DisplayHdrState windows_hdr_ = DisplayHdrState::Unknown;
    int volume_ = 100, boost_ = 100, delay_ = 0;
    bool mute_ = false;
    bool hud_ = false;
    bool menu_open_ = false, menu_opened_ = false;
    std::string toast_text_;
    double toast_until_ = 0;
    UINT64 toasts_ = 0, menu_frames_ = 0, hud_frames_ = 0;
    bool screenshot_asked_ = false;
    std::thread shot_thread_;
    std::atomic<bool> shot_saving_{false};
    std::mutex shot_m_;
    std::optional<std::pair<bool, std::string>> shot_done_;  // ok, text: from the saving thread
    std::vector<std::string> shot_files_;
    std::string shot_error_;
    UINT64 shots_ = 0;
    std::thread report_thread_;
    std::atomic<bool> report_running_{false};
    std::mutex report_m_;
    std::optional<std::string> report_done_;
    UINT64 reports_ = 0;
    // F9's frames (frame_capture.h): asked for, a report waits for them.
    bool capture_running_ = false, report_waits_ = false;
    double capture_after_ = 0;  // GLASIR_FRAMEGEN_CAPTURE_AFTER: when (s), 0 none
    UINT64 captures_ = 0;
    std::string capture_folder_;
    double last_periodic_ = 0, last_hdr_check_ = 0, audio_notice_at_ = 0;
    std::string audio_status_ = "off";
    double last_mouse_move_ = 0;
    POINT last_mouse_{-1, -1};
    bool cursor_hidden_ = false;
    std::string last_framegen_;  // the render thread's state, as last logged
    std::string last_dlss5_;     // ... DLSS 5's

    // IPC: commands for the engine's thread, and what it reads.
    std::mutex cmd_m_;
    std::deque<std::vector<std::string>> commands_;
    HANDLE command_event_ = nullptr;
    mutable std::mutex status_m_;
    Status status_;
};

// ---------------------------------------------------------------- window

LRESULT CALLBACK Engine::window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto *cs = reinterpret_cast<CREATESTRUCTW *>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto *self = reinterpret_cast<Engine *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self || !self->hwnd_) return DefWindowProcW(hwnd, msg, wp, lp);
    return self->on_message(msg, wp, lp);
}

LRESULT Engine::on_message(UINT msg, WPARAM wp, LPARAM lp) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool repeat = (lp & (1 << 30)) != 0;
    switch (msg) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (msg == WM_SYSKEYDOWN && wp == VK_RETURN) {  // Alt+Enter, as games do
            if (!repeat) act(Action::Fullscreen);
            return 0;
        }
        if (menu_open_) {
            if ((wp == VK_TAB || wp == VK_ESCAPE) && !repeat) {
                open_menu(false);
                return 0;
            }
            if (wp == VK_F7 && !repeat) {
                act(Action::Hud);
                return 0;
            }
            break;  // the menu's (Dear ImGui's)
        }
        {
            const Action a = action_for_key(UINT(wp), ctrl);
            const bool repeats = a == Action::VolumeUp || a == Action::VolumeDown || a == Action::BoostUp ||
                                 a == Action::BoostDown || a == Action::DelayUp || a == Action::DelayDown;
            if (a != Action::None) {
                if (!repeat || repeats) act(a);
                return 0;
            }
        }
        if (msg == WM_SYSKEYDOWN) break;  // Alt+F4 and the like
        return 0;
    case WM_LBUTTONDBLCLK:
        if (!menu_open_) {
            act(Action::Fullscreen);
            return 0;
        }
        break;
    case WM_MOUSEWHEEL:
        if (!menu_open_) {
            act(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? Action::VolumeUp : Action::VolumeDown);
            return 0;
        }
        break;
    case WM_MOUSEMOVE: {
        const POINT p{short(LOWORD(lp)), short(HIWORD(lp))};
        if (p.x != last_mouse_.x || p.y != last_mouse_.y) {
            last_mouse_ = p;
            last_mouse_move_ = now_seconds();
            if (cursor_hidden_) {
                cursor_hidden_ = false;
                SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            }
        }
        break;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && cursor_hidden_ && !menu_open_) {
            SetCursor(nullptr);
            return TRUE;
        }
        break;
    case WM_SIZE:
        awake_.set(wp != SIZE_MINIMIZED);
        // The render thread resizes the swap chain: it goes on presenting
        // while Windows holds this thread in its loop for a drag or a resize.
        if (wp != SIZE_MINIMIZED && renderer_ && LOWORD(lp) && HIWORD(lp)) renderer_->resize(LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_SCREENSAVE && awake_.active()) return 0;
        break;
    case WM_DISPLAYCHANGE:
    case WM_MOVE:
        last_hdr_check_ = 0;  // which monitor, and its HDR, may have changed
        if (msg == WM_DISPLAYCHANGE && (fullscreen_ || borderless_)) place_window();
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_CLOSE:
        quit_ = true;
        return 0;
    default:
        break;
    }
    if (menu_open_ && ImGui::GetCurrentContext()) {
        std::lock_guard<std::recursive_mutex> lock(imgui_m_);
        if (ImGui_ImplWin32_WndProcHandler(hwnd_, msg, wp, lp)) return TRUE;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

bool Engine::create_window(std::wstring &error) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);  // already registered by an earlier start: fine
    // The window starts small and hidden: place_window() gives it its mode.
    hwnd_ = CreateWindowExW(0, kWindowClass, L"Glasir", WS_POPUP, 0, 0, 640, 360, nullptr, nullptr,
                            wc.hInstance, this);
    if (!hwnd_) {
        error = std::format(L"could not make the window (error {})", GetLastError());
        return false;
    }
    SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    ++windows_made_;
    fullscreen_ = c_.window == WindowMode::Fullscreen;
    borderless_ = c_.window != WindowMode::Windowed;
    restore_borderless_ = borderless_;
    place_window();
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    return true;
}

// The screen whose GDI name ([display] monitor, resolved by Glasir.exe) is
// gdi, else the primary.
static HMONITOR monitor_named(const std::wstring &gdi) {
    struct Find {
        const std::wstring *gdi;
        HMONITOR found;
    } find{&gdi, nullptr};
    if (!gdi.empty())
        EnumDisplayMonitors(
            nullptr, nullptr,
            [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
                auto *f = reinterpret_cast<Find *>(p);
                MONITORINFOEXW mi{};
                mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(m, &mi) && *f->gdi == mi.szDevice) {
                    f->found = m;
                    return FALSE;
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&find));
    return find.found ? find.found : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
}

// The window in its mode: full screen and borderless over the whole monitor
// it is on, black bars included; a window with a frame around the picture's
// size (as large as fits nine tenths of the work area).
void Engine::place_window() {
    HMONITOR monitor = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY);
    if (windows_made_ == 1 && !IsWindowVisible(hwnd_)) monitor = monitor_named(c_.monitor);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(monitor, &mi);
    if (fullscreen_ || borderless_) {
        SetWindowLongPtrW(hwnd_, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        const RECT &m = mi.rcMonitor;
        SetWindowPos(hwnd_, HWND_TOP, m.left, m.top, m.right - m.left, m.bottom - m.top,
                     SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
        return;
    }
    const DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    SetWindowLongPtrW(hwnd_, GWL_STYLE, style);
    RECT r = windowed_rect_;
    if (r.right <= r.left) {
        const RECT &work = mi.rcWork;
        const UINT ww = UINT((work.right - work.left) * 9 / 10), wh = UINT((work.bottom - work.top) * 9 / 10);
        const RECT fit = fit_picture(ww, wh, c_.layout.width, c_.layout.height);
        LONG cw = fit.right - fit.left, ch = fit.bottom - fit.top;
        if (c_.layout.width <= ww && c_.layout.height <= wh) cw = LONG(c_.layout.width), ch = LONG(c_.layout.height);
        r = RECT{0, 0, cw, ch};
        AdjustWindowRectExForDpi(&r, style, FALSE, 0, GetDpiForWindow(hwnd_));
        const LONG w = r.right - r.left, h = r.bottom - r.top;
        const LONG x = work.left + ((work.right - work.left) - w) / 2, y = work.top + ((work.bottom - work.top) - h) / 2;
        r = RECT{x, y, x + w, y + h};
    }
    SetWindowPos(hwnd_, HWND_NOTOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
}

void Engine::set_mode(bool fullscreen, bool borderless) {
    if (fullscreen == fullscreen_ && borderless == borderless_) return;
    if (!fullscreen_ && !borderless_) GetWindowRect(hwnd_, &windowed_rect_);  // leaving the window: kept
    fullscreen_ = fullscreen;
    borderless_ = borderless;
    place_window();
    log(L"native: shown as {}", fullscreen_ ? L"full screen" : borderless_ ? L"borderless" : L"a window");
}

// ---------------------------------------------------------------- actions

void Engine::toast(const std::string &text, double seconds) {
    toast_text_ = text;
    toast_until_ = now_seconds() + seconds;
    ++toasts_;
}

void Engine::save(const char *section, const char *key, const std::string &value) {
    if (c_.settings_path.empty()) return;
    if (!ini_save_values(c_.settings_path, {{section, key, value}}))
        log(L"native: could not save {}.{} to glasir.ini", widen(section), widen(key));
}

void Engine::set_volume(int v, bool say) {
    volume_ = std::clamp(v, 0, 100);
    update_gain();
    if (say) toast(std::format("Volume: {}%", volume_));
}

void Engine::set_mute(bool m, bool say) {
    mute_ = m;
    update_gain();
    if (say) toast(mute_ ? "Mute" : "Sound on");
}

void Engine::set_boost(int b, bool say) {
    boost_ = std::clamp(b, 100, 400);
    update_gain();
    g_audio_log.line(std::format("audio boost {}%", boost_));
    if (say) toast(std::format("Audio boost: {}%", boost_));
}

void Engine::set_delay(int d, bool say) {
    delay_ = std::clamp(d, 0, audio::kMaxDelayMs);
    audio_.delay_ms = delay_;
    g_audio_log.line(std::format("audio delay {} ms", delay_));
    if (say) toast(std::format("Audio delay: {} ms", delay_));
}

void Engine::open_menu(bool open) {
    if (open == menu_open_) return;
    menu_open_ = open;
    menu_opened_ = open;
    {
        std::lock_guard<std::recursive_mutex> lock(imgui_m_);
        if (!open) ImGui::GetIO().ClearEventsQueue();
        ImGui::GetIO().ClearInputKeys();
    }
    if (open && cursor_hidden_) {
        cursor_hidden_ = false;
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    }
    build_overlay(true);
    log(L"Glasir menu: {}{}", open ? L"open" : L"closed",
        open ? L"" : std::format(L" (drawn on {} frames)", menu_frames_));
}

void Engine::act(Action a) {
    switch (a) {
    case Action::Fullscreen:
        // As mpv's f: full screen, and back to what it came from.
        if (fullscreen_) {
            set_mode(false, restore_borderless_);
        } else {
            restore_borderless_ = borderless_;
            set_mode(true, true);
        }
        break;
    case Action::Screenshot: screenshot(); break;
    case Action::Quit: quit_ = true; break;
    case Action::VolumeUp: set_volume(volume_ + 5, true); break;
    case Action::VolumeDown: set_volume(volume_ - 5, true); break;
    case Action::Mute: set_mute(!mute_, true); break;
    case Action::BoostUp: set_boost(boost_ + 25, true); break;
    case Action::BoostDown: set_boost(boost_ - 25, true); break;
    case Action::DelayUp: set_delay(delay_ + 10, true); break;
    case Action::DelayDown: set_delay(delay_ - 10, true); break;
    case Action::AudioRestart:
        if (!c_.audio_device.empty()) {
            toast("Audio: restarting");
            audio_.start(narrow(c_.audio_device), c_.audio_min_period);
        }
        break;
    case Action::Menu: open_menu(!menu_open_); break;
    case Action::Hud:
        hud_ = !hud_;
        save("window", "hud", hud_ ? "1" : "0");
        toast(hud_ ? "HUD on" : "HUD off", 1.0);
        break;
    case Action::Dlss5: set_dlss5(!dlss5_, true, false); break;  // F6: for the session, as in the classic engine
    case Action::FrameGen: set_framegen(!framegen_, true); break;
    case Action::BugReport: bug_report(); break;
    case Action::None: break;
    }
}

// ---------------------------------------------------------------- picture

// What the frames are shown as: a 10-bit capture as the mode says (Automatic:
// as the signal turns out to be), anything else SDR. Switched between two
// presents: the shader's colour maths, the swap chain's colour space and its
// HDR10 metadata; the window and the swap chain stay.
//
// Picture = HDR with video.rtx_hdr on an NVIDIA GPU: the signal is watched
// there too, and SDR frames stay SDR, made HDR10 by RTX Video HDR
// (island_scaler.h); the screen stays in HDR (choose_picture).
void Engine::follow_picture() {
    int signal = -1;
    if (c_.live && c_.signal) {
        const Signal found = c_.signal->found.load();
        if (found != Signal::Unknown) signal = found == Signal::Hdr ? 1 : 0;
    }
    if (c_.live && picture_ == Picture::Auto && signal >= 0) r_.found_hdr = signal == 1;
    const PictureChoice pc = choose_picture(int(picture_), c_.live, signal, shown_hdr_, rtx_hdr_, nvidia_gpu_);
    const bool want = pc.frames_hdr;
    const DisplayHdrState state = window_hdr_state(hwnd_);
    const bool display_changed = state != windows_hdr_;
    if (want == shown_hdr_ && pc.rtx_hdr == rtx_now_ && !display_changed) return;
    windows_hdr_ = state;
    if (pc.rtx_hdr != rtx_now_) {
        if (!picture_by_menu_ && pc.rtx_hdr) toast("SDR signal: shown in HDR by RTX Video HDR", 4.0);
        log(L"picture: RTX Video HDR {} ({})", pc.rtx_hdr ? L"on" : L"off",
            picture_by_menu_ ? L"the menu" : pc.rtx_hdr ? L"the signal is SDR" : L"the signal is HDR");
    }
    if (want != shown_hdr_) {
        if (!picture_by_menu_ && !pc.rtx_hdr && !(rtx_now_ && want))
            toast(want ? "HDR signal: showing HDR" : "SDR signal: showing SDR", 4.0);
        log(L"picture: {} now ({})", want ? L"HDR" : L"SDR",
            picture_by_menu_ ? L"the menu" : want ? L"the signal is HDR" : L"the signal is SDR");
    }
    picture_by_menu_ = false;
    shown_hdr_ = want;
    rtx_now_ = pc.rtx_hdr;
    if (display_changed) ++output_check_;  // the render thread asks the display again
    // The swap chain follows on the render thread, between two presents
    // (it logs what it became).
    push_settings();
}

// ---------------------------------------------------------------- stages

RenderSettings Engine::render_settings() const {
    RenderSettings s;
    s.source_hdr = shown_hdr_;
    s.full_range = c_.sdr_full_range && !shown_hdr_;
    s.peak_nits = c_.hdr_peak_nits;
    s.output_check = output_check_;
    s.paper_white = kPaperNits;
    s.scaler.mode = scaling_ == Scaling::Mpv ? ScaleMode::Lanczos : ScaleMode::Fsr;  // FSR 1: also where NVIDIA's cannot
    s.scaler.target_lines = scale_to_;
    s.scaler.sharpen = sharpen_;
    s.chroma = chroma_;
    s.antialiasing = antialiasing_;
    s.smaa_quality = smaa_quality_;
    s.scaler.sharpen_method = SharpenMethod(sharpen_method_);
    s.island.mode = scaling_ == Scaling::Vsr ? IslandMode::Vsr : scaling_ == Scaling::Nvidia ? IslandMode::Sr : IslandMode::None;
    s.island.sr_level = scaling_quality_;
    s.island.target_lines = scale_to_;
    s.island.rtx_hdr = rtx_now_;
    s.low_latency = low_latency_;
    s.framegen_nvidia = framegen_nvidia_;
    s.nvidia_quality = nvidia_quality_;
    s.enhance_first = enhance_first_;
    s.dlss5 = dlss5_;
    Dlss5Tuning &t = s.dlss5_tuning;
    t.intensity = float(d5_.intensity) / 100.0f;
    t.preset = d5_.preset;
    t.style = d5_.style;
    t.local_tone = float(d5_.local_tone) / 100.0f;
    t.structure = float(d5_.structure) / 100.0f;
    t.skin = float(d5_.skin) / 100.0f;
    t.color = float(d5_.color) / 100.0f;
    t.character_mask = d5_.character_mask;
    t.skin_independent = d5_.skin_independent;
    t.ui_correction = d5_.ui_correction;
    t.passes = d5_.passes;
    t.scale = d5_scale_applied_;
    t.white_nits = d5_.white_auto ? 0.0f : float(d5_.white);  // 0: Auto (the exposure governor)
    t.stability = float(d5_.stability) / 100.0f;
    s.framegen = framegen_;
    s.multiplier = multiplier_;
    s.framegen_fast = c_.framegen_fast;
    s.overlay = overlay_;
    s.overlay_generation = overlay_generation_;
    return s;
}

void Engine::set_framegen(bool on, bool say) {
    if (on && rs_.framegen == "unavailable") {
        if (say) toast("Frame generation cannot run here: " + rs_.framegen_why, 4.0);
        return;
    }
    framegen_ = on;
    save("framegen", "enabled", on ? "1" : "0");
    if (say) toast(on ? "Frame generation: on" : "Frame generation: off");
    push_settings();
}

// keep: saved to glasir.ini (the menu, as the classic menu does); F6 is for the session.
void Engine::set_dlss5(bool on, bool say, bool keep) {
    if (on && rs_.dlss5 == "unavailable" && dlss5_) {
        if (say) toast("DLSS 5 cannot run here: " + rs_.dlss5_why, 4.0);
        return;
    }
    dlss5_ = on;
    if (keep) save("dlss5", "enabled", on ? "on" : "off");
    if (say) toast(on ? "DLSS 5: on" : "DLSS 5: off");
    push_settings();
}

// glasir.ini's words for dlss5.style (settings.cpp reads them).
constexpr const char *kDlss5Styles[] = {"default", "natural", "cinematic"};

// The menu's or IPC's DLSS 5 settings: clamped; choices and switches kept in glasir.ini at once.
void Engine::set_dlss5_settings(const Dlss5Settings &want) {
    Dlss5Settings n = want;
    n.intensity = std::clamp(n.intensity, 0, 100);
    n.preset = std::clamp(n.preset, 0, 1);
    n.style = std::clamp(n.style, 0, 2);
    n.local_tone = std::clamp(n.local_tone, 0, 100);
    n.structure = std::clamp(n.structure, 0, 100);
    n.skin = std::clamp(n.skin, 0, 100);
    n.color = std::clamp(n.color, 0, 100);
    n.passes = std::clamp(n.passes, 1, Dlss5Tuning::kMaxPasses);
    n.scale = std::clamp(n.scale, 50, 100);
    n.white = std::clamp(n.white, 203, 1000);
    n.stability = std::clamp(n.stability, 0, 100);
    if (n == d5_) return;
    const Dlss5Settings was = d5_;
    d5_ = n;
    if (n.preset != was.preset) save("dlss5", "preset", n.preset == 1 ? "1" : "default");
    if (n.style != was.style) save("dlss5", "style", kDlss5Styles[n.style]);
    if (n.character_mask != was.character_mask) save("dlss5", "character_mask", n.character_mask ? "1" : "0");
    if (n.skin_independent != was.skin_independent) save("dlss5", "skin_independent", n.skin_independent ? "1" : "0");
    if (n.ui_correction != was.ui_correction) save("dlss5", "ui_correction", n.ui_correction ? "1" : "0");
    if (n.passes != was.passes) save("dlss5", "passes", std::to_string(n.passes));
    if (n.scale != was.scale) d5_scale_at_ = now_seconds();
    push_settings();
}

void Engine::set_multiplier(int m) {
    multiplier_ = std::clamp(m, 2, 4);
    save("framegen", "multiplier", std::to_string(multiplier_));
    push_settings();
}

void Engine::set_scaling(Scaling s) {
    scaling_ = s;
    save("video", "scaling", scaling_word(int(s)));
    push_settings();
}

void Engine::set_scaling_quality(int q) {
    scaling_quality_ = std::clamp(q, 0, 3);
    save("video", "scaling_quality", scaling_quality_word(scaling_quality_));
    push_settings();
}

// Picture = HDR: an SDR signal through RTX Video HDR (on), or everything as HDR (off).
void Engine::set_rtx_hdr(bool on) {
    rtx_hdr_ = on;
    save("video", "rtx_hdr", on ? "1" : "0");
    picture_by_menu_ = true;
    follow_picture();
    picture_by_menu_ = false;
    push_settings();
}

void Engine::set_low_latency(int mode) {
    low_latency_ = std::clamp(mode, 0, 2);
    save("video", "low_latency", low_latency_word(low_latency_));
    push_settings();
}

void Engine::set_framegen_nvidia(bool on) {
    framegen_nvidia_ = on;
    save("framegen", "method", on ? "nvidia" : "glasir");
    push_settings();
}

void Engine::set_nvidia_quality(int q) {
    nvidia_quality_ = std::clamp(q, 0, 3);
    save("framegen", "nvidia_quality", nvidia_quality_word(nvidia_quality_));
    push_settings();
}

void Engine::set_sharpen(int s) {
    static const char *const kNames[] = {"off", "low", "medium", "high"};
    sharpen_ = std::clamp(s, 0, 3);
    save("video", "sharpen", kNames[sharpen_]);
    push_settings();
}

void Engine::set_chroma(Chroma mode) {
    chroma_ = mode;
    save("video", "chroma", std::string(chroma_name<char>(mode)));
    push_settings();
}

void Engine::set_antialiasing(AntiAliasing mode) {
    antialiasing_ = mode;
    save("video", "antialiasing", std::string(aa_name<char>(mode)));
    push_settings();
}

void Engine::set_smaa_quality(int q) {
    smaa_quality_ = std::clamp(q, 0, 3);
    save("video", "smaa_quality", scaling_quality_word(smaa_quality_));
    push_settings();
}

void Engine::set_sharpen_method(int m) {
    sharpen_method_ = std::clamp(m, 0, 4);
    save("video", "sharpen_method", sharpen_method_word(sharpen_method_));
    push_settings();
}

void Engine::set_scale_to(int lines) {
    scale_to_ = std::max(0, lines);
    save("video", "scale_to", scale_to_ > 0 ? std::to_string(scale_to_) : "screen");
    push_settings();
}

void Engine::set_enhance_first(bool on) {
    enhance_first_ = on;
    save("video", "enhance_before_upscale", on ? "1" : "0");
    push_settings();
}

void Engine::set_picture(Picture p, bool keep) {
    if (keep) save("video", "mode", p == Picture::Auto ? "auto" : p == Picture::Hdr ? "hdr" : "sdr");
    if (!c_.live) {
        // An 8-bit capture: the card has to be opened in another mode.
        if (p != picture_) {
            log(L"picture: starting again for another mode of the card");
            r_.restart = true;
            quit_ = true;
        }
        return;
    }
    picture_ = p;
    picture_by_menu_ = true;
    follow_picture();
    picture_by_menu_ = false;
}

// ---------------------------------------------------------------- screenshot

void Engine::screenshot() {
    if (screenshot_asked_ || shot_saving_) {
        toast("Screenshot: still saving the last one");
        return;
    }
    screenshot_asked_ = true;
    renderer_->screenshot();
}

void Engine::poll_screenshot() {
    Readback rb;
    std::string why;
    if (screenshot_asked_ && renderer_->take_screenshot(rb, why)) {
        screenshot_asked_ = false;
        if (rb.pixels.empty()) {
            shot_error_ = why.empty() ? "no picture" : why;
            log(L"Glasir screenshot: none taken: {}", widen(shot_error_));
            toast("Screenshot: " + shot_error_);
        }
    }
    if (!rb.pixels.empty()) {
        overlay::shot::Frame f;
        f.width = rb.width;
        f.height = rb.height;
        f.format = DXGI_FORMAT_R10G10B10A2_UNORM;
        f.encoding = rb.hdr ? overlay::Encoding::Pq : overlay::Encoding::Sdr;
        f.pixels = std::move(rb.pixels);
        SYSTEMTIME t;
        GetLocalTime(&t);
        const std::wstring stem = std::format(L"Glasir_{:04}-{:02}-{:02}_{:02}{:02}{:02}", t.wYear, t.wMonth, t.wDay,
                                              t.wHour, t.wMinute, t.wSecond);
        if (shot_thread_.joinable()) shot_thread_.join();
        shot_saving_ = true;
        shot_thread_ = std::thread([this, f = std::move(f), stem] {
            CreateDirectoryW(c_.screenshot_dir.c_str(), nullptr);
            std::vector<std::wstring> files;
            std::string error;
            const bool ok = overlay::shot::save(f, c_.screenshot_dir, stem, files, error);
            std::string text;
            for (const auto &file : files) text += (text.empty() ? "" : "|") + narrow(file);
            std::lock_guard<std::mutex> lock(shot_m_);
            shot_done_ = std::make_pair(ok, ok ? text : error);
            shot_saving_ = false;
        });
    }
    std::optional<std::pair<bool, std::string>> done;
    {
        std::lock_guard<std::mutex> lock(shot_m_);
        done.swap(shot_done_);
    }
    if (!done) return;
    if (done->first) {
        ++shots_;
        shot_files_.clear();
        shot_error_.clear();
        for (size_t at = 0; at <= done->second.size();) {
            const size_t bar = std::min(done->second.find('|', at), done->second.size());
            if (bar > at) shot_files_.push_back(done->second.substr(at, bar - at));
            at = bar + 1;
        }
        log(L"Glasir screenshot: saved {}", widen(done->second));
        toast("Screenshot saved");
    } else {
        shot_error_ = done->second;
        log(L"Glasir screenshot: failed: {}", widen(done->second));
        toast("Screenshot failed, see logs\\glasir.log");
    }
}

// ---------------------------------------------------------------- bug report

// F9: the next five frames are saved first (frame_capture.h), then the
// report is made with pictures of them, as the classic engine's add-on and
// Glasir.exe make it together.
void Engine::bug_report() {
    if (!c_.bug_report) return;
    if (report_running_ || report_waits_) {
        toast("Bug report: still saving the last one");
        return;
    }
    toast("Saving a bug report...", 2.0);
    report_waits_ = true;
    if (capture_running_ || c_.captures_dir.empty()) {
        // A timed capture is under way: the report comes without frames.
        report_waits_ = false;
        start_report(L"", L"a capture was already being saved");
        return;
    }
    capture_frames(true);
}

void Engine::capture_frames(bool report) {
    capture_running_ = true;
    report_waits_ = report;
    renderer_->capture_frames(c_.captures_dir);
}

void Engine::poll_capture() {
    if (capture_after_ > 0 && now_seconds() >= capture_after_) {
        // GLASIR_FRAMEGEN_CAPTURE_AFTER: as F9's frames, without a report (tests), as in the classic engine.
        capture_after_ = 0;
        if (!capture_running_ && !report_waits_ && !c_.captures_dir.empty()) capture_frames(false);
    }
    FrameCapture::Result r;
    if (!renderer_->take_capture(r)) return;
    capture_running_ = false;
    if (!r.folder.empty()) {
        ++captures_;
        capture_folder_ = narrow(r.folder);
    }
    if (report_waits_) {
        report_waits_ = false;
        start_report(r.folder, widen(r.why));
    } else {
        toast(r.folder.empty() ? "Frames: none saved, see logs\\glasir.log" : "Frames saved to Captures");
    }
}

void Engine::start_report(const std::wstring &frames, const std::wstring &why_none) {
    if (report_thread_.joinable()) report_thread_.join();
    report_running_ = true;
    report_thread_ = std::thread([this, frames, why_none] {
        const std::wstring text = c_.bug_report(frames, frames.empty() ? why_none : std::wstring());
        std::lock_guard<std::mutex> lock(report_m_);
        report_done_ = narrow(text);
        report_running_ = false;
    });
}

// ---------------------------------------------------------------- IPC

void Engine::run_commands() {
    std::deque<std::vector<std::string>> todo;
    {
        std::lock_guard<std::mutex> lock(cmd_m_);
        todo.swap(commands_);
    }
    for (const auto &w : todo) command(w);
}

void Engine::command(const std::vector<std::string> &w) {
    auto arg = [&](size_t i) { return i < w.size() ? w[i] : std::string(); };
    auto yes = [](const std::string &v) { return v == "yes" || v == "1" || v == "true" || v == "on"; };
    const std::string &what = w[0];
    if (what == "quit" || what == "quit-watch-later" || what == "stop") {
        quit_ = true;
    } else if (what == "keypress" || what == "keydown") {
        act(action_for_name(arg(1)));
    } else if (what == "screenshot") {
        screenshot();
    } else if (what == "set_property" || what == "set") {
        const std::string name = arg(1), value = arg(2);
        if (name == "volume") set_volume(int(std::lround(std::atof(value.c_str()))), false);
        else if (name == "mute") set_mute(yes(value), false);
        else if (name == "fullscreen") yes(value) ? act(fullscreen_ ? Action::None : Action::Fullscreen)
                                                  : act(fullscreen_ ? Action::Fullscreen : Action::None);
        else if (name == "geometry") {
            // WxH: the window's client size (mpv's geometry, as the tools use it).
            int gw = 0, gh = 0;
            if (sscanf_s(value.c_str(), "%dx%d", &gw, &gh) == 2 && gw > 0 && gh > 0) {
                set_mode(false, false);
                RECT r{0, 0, gw, gh};
                AdjustWindowRectExForDpi(&r, DWORD(GetWindowLongPtrW(hwnd_, GWL_STYLE)), FALSE, 0, GetDpiForWindow(hwnd_));
                SetWindowPos(hwnd_, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
            }
        }
    } else if (what == "add" && arg(1) == "volume") {
        set_volume(volume_ + int(std::lround(std::atof(arg(2).c_str()))), false);
    } else if (what == "cycle" && arg(1) == "mute") {
        set_mute(!mute_, true);
    } else if (what == "cycle" && arg(1) == "fullscreen") {
        act(Action::Fullscreen);
    } else if (what == "script-message" || what == "script-message-to") {
        const size_t at = what == "script-message" ? 1 : 2;
        const std::string m = arg(at), a = arg(at + 1);
        if (m == "glasir-window") {
            if (a == "fullscreen") set_mode(true, true);
            else if (a == "borderless") set_mode(false, true);
            else if (a == "windowed") set_mode(false, false);
            else if (a == "again") place_window();
        } else if (m == "glasir-signal" || m == "glasir-picture") {
            // glasir-signal: the picture as said, not kept (tests); glasir-picture: as the menu's Picture.
            const Picture p = a == "hdr" ? Picture::Hdr : a == "sdr" ? Picture::Sdr : Picture::Auto;
            set_picture(p, m == "glasir-picture");
        } else if (m == "glasir-toast") {
            const double ms = std::atof(arg(at + 2).c_str());
            toast(a, ms > 0 ? std::max(0.5, ms / 1000.0) : 1.5);
        } else if (m == "glasir-screenshot") {
            screenshot();
        } else if (m == "glasir-bug-report") {
            bug_report();  // as F9: the frames, then the report
        } else if (m == "glasir-menu") {
            open_menu(a == "toggle" ? !menu_open_ : a != "close");
        } else if (m == "glasir-menu-tab") {
            // quick, dlss5, frames, display (or 0-3); built again at once.
            const int tab = a == "quick" ? 0 : a == "dlss5" ? 1 : a == "frames" ? 2 : a == "display" ? 3 : std::atoi(a.c_str());
            {
                std::lock_guard<std::recursive_mutex> lock(imgui_m_);
                set_menu_tab(tab);
            }
            build_overlay(true);
        } else if (m == "glasir-hud") {
            const bool on = a == "toggle" ? !hud_ : yes(a);
            if (on != hud_) act(Action::Hud);
        } else if (m == "glasir-audio-delay") {
            set_delay(adjust(delay_, a), arg(at + 2) != "quiet");
        } else if (m == "glasir-audio-boost") {
            set_boost(adjust(boost_, a), arg(at + 2) != "quiet");
        } else if (m == "glasir-audio-restart") {
            act(Action::AudioRestart);
        } else if (m == "glasir-scaling") {
            // As glasir.ini's video.scaling: mpv (Lanczos here), fsr, vsr, nvidia (cnn and anime4k: FSR 1 here).
            const int sc = scaling_from(a);
            if (sc >= 0) set_scaling(Scaling(sc));
        } else if (m == "glasir-sr" || m == "glasir-scaling-quality") {
            // NVIDIA SR's quality: low, medium, high, ultra (or 0-3).
            const int q = a.size() == 1 && a[0] >= '0' && a[0] <= '3' ? a[0] - '0' : scaling_quality_from(a);
            if (q >= 0) set_scaling_quality(q);
        } else if (m == "glasir-rtx-hdr") {
            const bool on = a == "toggle" ? !rtx_hdr_ : yes(a);
            if (on != rtx_hdr_) set_rtx_hdr(on);
        } else if (m == "glasir-low-latency") {
            const int mode = low_latency_from(a);
            if (mode >= 0) set_low_latency(mode);
        } else if (m == "glasir-framegen-method") {
            set_framegen_nvidia(a == "nvidia" || a == "vfg");
        } else if (m == "glasir-nvidia-quality") {
            const int q = nvidia_quality_from(a);
            if (q >= 0) set_nvidia_quality(q);
        } else if (m == "glasir-sharpen") {
            set_sharpen(std::atoi(a.c_str()));  // 0 off .. 3 high, as glasir_scaling.lua takes it
        } else if (m == "glasir-chroma") {
            Chroma mode;
            if (parse_chroma<char>(a, mode)) set_chroma(mode);
        } else if (m == "glasir-antialiasing") {
            AntiAliasing mode;
            if (parse_aa<char>(a, mode)) set_antialiasing(mode);
        } else if (m == "glasir-smaa-quality") {
            const int q = scaling_quality_from(a);
            if (q >= 0) set_smaa_quality(q);
        } else if (m == "glasir-sharpen-method") {
            // As glasir.ini's video.sharpen_method: rcas, nis, adaptive, luma, finesharp (or 0-4).
            const int sm = sharpen_method_from(a);
            if (sm >= 0) set_sharpen_method(sm);
        } else if (m == "glasir-target") {
            set_scale_to(a == "screen" ? 0 : std::atoi(a.c_str()));
        } else if (m == "glasir-order") {
            set_enhance_first(a == "enhance-first" || a == "1");
        } else if (m == "glasir-framegen") {
            const bool on = a == "toggle" ? !framegen_ : yes(a);
            if (on != framegen_) set_framegen(on, arg(at + 2) != "quiet");
        } else if (m == "glasir-dlss5") {
            // As F6 (for the session); "quiet" without a toast.
            const bool on = a == "toggle" ? !dlss5_ : yes(a);
            if (on != dlss5_) set_dlss5(on, arg(at + 2) != "quiet", false);
        } else if (m.starts_with("glasir-dlss5-")) {
            // DLSS 5's settings: intensity (0-100 %), tone, structure, skin, color,
            // stability (0-100 hundredths), or +N / -N; preset, style, passes, scale, white
            // (nits or auto); mask, skin-independent, ui (on, off, toggle).
            Dlss5Settings n = d5_;
            const std::string k = m.substr(13);
            auto flag_of = [&](bool now) { return a == "toggle" ? !now : yes(a); };
            if (k == "intensity") n.intensity = adjust(n.intensity, a);
            else if (k == "tone") n.local_tone = adjust(n.local_tone, a);
            else if (k == "structure") n.structure = adjust(n.structure, a);
            else if (k == "skin") n.skin = adjust(n.skin, a);
            else if (k == "color") n.color = adjust(n.color, a);
            else if (k == "stability") n.stability = adjust(n.stability, a);
            else if (k == "preset") n.preset = a == "1" || a == "alternate" ? 1 : a == "default" || a == "0" ? 0 : n.preset;
            else if (k == "style") n.style = a == "natural" || a == "1" ? 1 : a == "cinematic" || a == "2" ? 2
                                             : a == "default" || a == "0" ? 0 : n.style;
            else if (k == "passes") n.passes = std::atoi(a.c_str());
            else if (k == "scale") {
                n.scale = a == "full" ? kDlss5ScaleFull : a == "quality" ? kDlss5ScaleQuality
                        : a == "balanced" ? kDlss5ScaleBalanced : a == "performance" ? kDlss5ScalePerformance
                                                                : adjust(n.scale, a);
            } else if (k == "white") {
                n.white_auto = a == "auto";
                if (!n.white_auto) n.white = adjust(n.white, a);  // HDR white, nits (203-1000), or +N / -N
            } else if (k == "mask") n.character_mask = flag_of(n.character_mask);
            else if (k == "skin-independent") n.skin_independent = flag_of(n.skin_independent);
            else if (k == "ui") n.ui_correction = flag_of(n.ui_correction);
            set_dlss5_settings(n);
            if (arg(at + 2) == "now" && d5_scale_at_ >= 0) {  // the tools: the scale without waiting
                d5_scale_applied_ = d5_.scale;
                d5_scale_at_ = -1;
                push_settings();
            }
        } else if (m == "glasir-multiplier") {
            set_multiplier(std::atoi(a.c_str()));
        }
    }
}

// What the tools ask (on the IPC thread): from the last copy of the state.
std::optional<std::string> Engine::property(const std::string &name) {
    Status s;
    {
        std::lock_guard<std::mutex> lock(status_m_);
        s = status_;
    }
    auto str = [](const std::string &v) { return json_string(v); };
    auto num = [](double v) { return std::format("{}", v); };
    auto flag = [](bool v) { return std::string(v ? "true" : "false"); };
    const std::string gamma = s.hdr ? "pq" : "bt.1886";
    const std::string matrix = s.hdr ? "bt.2020-ncl" : "bt.709";
    const std::string levels = s.full_range ? "full" : "limited";
    const std::string primaries = s.hdr ? "bt.2020" : "bt.709";
    if (name == "pid") return num(GetCurrentProcessId());
    if (name == "estimated-frame-number") return num(double(s.new_frames));
    if (name == "frame-drop-count") return num(double(s.dropped));
    if (name == "estimated-display-fps" || name == "estimated-vf-fps") return num(s.fps);
    if (name == "video-params")
        return std::format("{{\"w\":{},\"h\":{},\"pixelformat\":{},\"colormatrix\":{},\"colorlevels\":{},\"gamma\":{},"
                           "\"primaries\":{}}}",
                           s.width, s.height, str(s.pixelformat), str(matrix), str(levels), str(gamma), str(primaries));
    if (name == "video-out-params")
        return std::format("{{\"w\":{},\"h\":{},\"colormatrix\":{},\"colorlevels\":{},\"gamma\":{},\"primaries\":{}}}",
                           s.width, s.height, str(matrix), str(levels), str(gamma), str(primaries));
    if (name == "video-out-params/gamma") return str(gamma);
    if (name == "video-out-params/primaries") return str(primaries);
    if (name == "target-colorspace-hint") return flag(s.output_hdr);
    if (name == "volume") return num(s.volume);
    if (name == "mute") return flag(s.mute);
    if (name == "fullscreen") return flag(s.fullscreen);
    if (name == "window-id") return num(double(reinterpret_cast<UINT_PTR>(s.hwnd)));
    if (name == "osd-dimensions")
        return std::format("{{\"w\":{},\"h\":{},\"ml\":{},\"mt\":{},\"mr\":{},\"mb\":{}}}", s.client_w, s.client_h,
                           s.picture_rect.left, s.picture_rect.top, s.client_w - s.picture_rect.right,
                           s.client_h - s.picture_rect.bottom);
    if (name == "vf") return std::string("[]");
    const std::string user = "user-data/glasir/";
    if (name.rfind(user, 0) != 0) return std::nullopt;
    const std::string key = name.substr(user.size());
    if (key == "engine") return str("native");
    if (key == "signal") return str(s.hdr ? "hdr" : "sdr");
    if (key == "picture") return str(s.picture);
    if (key == "output") return str(s.output_hdr ? "hdr10" : "sdr");
    if (key == "colorspace") return str(s.colorspace);
    if (key == "swapchains") return num(s.swap_chains);
    if (key == "windows") return num(s.windows);
    if (key == "presented") return num(double(s.presented));
    if (key == "fps") return num(s.fps);
    if (key == "menu") return str(s.menu ? "open" : "closed");
    if (key == "menu-tab") return num(s.menu_tab);
    if (key == "menu-frames") return num(double(s.menu_frames));
    if (key == "hud") return str(s.hud ? "1" : "0");
    if (key == "hud-frames") return num(double(s.hud_frames));
    if (key == "toast") return str(s.toast);
    if (key == "toasts") return num(double(s.toasts));
    if (key == "window") return str(s.window);
    if (key == "screenshots") return num(double(s.screenshots));
    if (key == "screenshot") {
        std::string out = "[";
        for (size_t i = 0; i < s.screenshot_files.size(); ++i) out += (i ? "," : "") + str(s.screenshot_files[i]);
        return out + "]";
    }
    if (key == "screenshot-error") return str(s.screenshot_error);
    if (key == "captures") return num(double(s.captures));
    if (key == "capture") return str(s.capture_folder);
    if (key == "bug-reports") return num(double(s.bug_reports));
    if (key == "gsync") return num(s.gsync);
    if (key == "tearing") return flag(s.tearing);
    if (key == "adapter") return str(s.adapter);
    if (key == "windows-hdr") return str(s.windows_hdr);
    if (key == "audio-status") return str(s.audio_status);
    if (key == "audio-stats") return str(s.audio_stats);
    if (key == "audio-boost") return str(std::to_string(s.boost));
    if (key == "audio-delay") return str(std::to_string(s.delay));
    if (key == "audio-auto-delay") return str("0");
    if (key == "generated") return num(double(s.generated));
    if (key == "keepalives") return num(double(s.keepalives));
    if (key == "stage-runs") return num(double(s.stage_runs));
    if (key == "shown-fps") return num(s.shown_fps);
    if (key == "upscaler") return str(s.upscaler);
    if (key == "scaling-way") return str(s.scaling_way);
    if (key == "sharpen") return str(s.sharpen);
    if (key == "antialiasing-failed") return flag(s.aa_failed);
    if (key == "chroma") return str(s.chroma);
    if (key == "antialiasing") return str(s.antialiasing);
    if (key == "smaa-quality") return str(s.smaa_quality);
    if (key == "sharpen-method") return str(s.sharpen_method);
    if (key == "scale-to") return num(s.scale_to);
    if (key == "scaling") return str(s.scaling);
    if (key == "scaling-quality") return str(s.scaling_quality);
    if (key == "vsr") return str(s.vsr);  // RTX VSR: available, on, unavailable
    if (key == "vsr-why") return str(s.vsr_why);
    if (key == "sr") return str(s.sr);  // NVIDIA SR: available, on, unavailable
    if (key == "sr-why") return str(s.sr_why);
    if (key == "rtx-hdr") return str(s.rtx_hdr);  // off, on, unavailable
    if (key == "rtx-hdr-setting") return str(s.rtx_hdr_setting);
    if (key == "framegen-method") return str(s.framegen_method);
    if (key == "vfg") return str(s.vfg);  // off, starting, on, unavailable
    if (key == "vfg-why") return str(s.vfg_why);
    if (key == "vfg-quality") return str(s.vfg_quality);
    if (key == "vfg-mode") return str(s.vfg_mode);
    if (key == "reflex") return flag(s.reflex);
    if (key == "low-latency") return str(s.low_latency);
    if (key == "low-latency-driver") return str(s.low_latency_driver);
    if (key == "order") return str(s.order);
    if (key == "framegen") return str(s.framegen);
    if (key == "framegen-why") return str(s.framegen_why);
    if (key == "framegen-now") return num(s.framegen_now);
    if (key == "multiplier") return num(s.multiplier);
    if (key == "dlss5") return str(s.dlss5);
    if (key == "dlss5-why") return str(s.dlss5_why);
    if (key == "dlss5-input") return str(s.dlss5_way);
    if (key == "dlss5-size") return str(s.dlss5_w ? std::format("{}x{}", s.dlss5_w, s.dlss5_h) : std::string());
    if (key == "dlss5-evaluates") return num(double(s.dlss5_evaluates));
    if (key == "dlss5-resets") return num(double(s.dlss5_resets));
    const Dlss5Settings &d = s.dlss5_set;
    if (key == "dlss5-intensity") return num(d.intensity);             // %
    if (key == "dlss5-preset") return num(d.preset);                   // asked for
    if (key == "dlss5-preset-now") return num(s.dlss5_preset_now);     // the feature's (-1: none)
    if (key == "dlss5-white-nits") return num(d.white_auto ? double(Dlss5Tuning::kDefaultWhiteNits) : d.white);
    if (key == "dlss5-white-now") return num(s.dlss5_white_now);       // HDR10: the proxy's white now (Auto: governed)
    if (key == "dlss5-key-nits") return num(s.dlss5_key_nits);         // HDR white Auto: the scene's key
    if (key == "dlss5-white") return str(d.white_auto ? std::string("auto") : std::to_string(d.white));
    if (key == "dlss5-style") return num(d.style);
    if (key == "dlss5-tone") return num(d.local_tone);                 // hundredths
    if (key == "dlss5-structure") return num(d.structure);
    if (key == "dlss5-skin") return num(d.skin);
    if (key == "dlss5-color") return num(d.color);
    if (key == "dlss5-stability") return num(d.stability);             // hundredths
    if (key == "dlss5-mask") return flag(d.character_mask);
    if (key == "dlss5-skin-independent") return flag(d.skin_independent);
    if (key == "dlss5-ui") return flag(d.ui_correction);
    if (key == "dlss5-passes") return num(d.passes);
    if (key == "dlss5-passes-now") return num(s.dlss5_passes_now);
    if (key == "dlss5-scale") return num(d.scale);                     // %
    if (key == "dlss5-picture-size")
        return str(s.dlss5_out_w ? std::format("{}x{}", s.dlss5_out_w, s.dlss5_out_h) : std::string());
    // GPU time, ms (medians over a second): DLSS 5, its motion vectors, its
    // evaluate; the scaling; the stages together (what frame generation counts in).
    if (key == "dlss5-ms") return num(s.dlss5_ms);
    if (key == "dlss5-motion-ms") return num(s.dlss5_motion_ms);
    if (key == "dlss5-evaluate-ms") return num(s.dlss5_evaluate_ms);
    if (key == "dlss5-resolve-ms") return num(s.dlss5_resolve_ms);
    if (key == "upscale-ms") return num(s.upscale_ms);
    if (key == "stages-ms") return num(s.stages_ms);
    if (key == "d3d12-errors") return num(double(Presenter::debug_errors()));
    if (key == "test-runs") return num(double(s.test_runs));
    if (key == "test-input") return str(s.test_input);
    if (key == "tearing-now") return flag(s.tearing_now);
    if (key == "refresh-hz") return num(s.refresh_hz);
    if (key == "present-intervals")  // ms between presents over the last second
        return std::format("{{\"mean\":{:.3f},\"sd\":{:.3f},\"max\":{:.3f}}}", s.interval_mean, s.interval_sd,
                           s.interval_max);
    return std::nullopt;
}

void Engine::publish() {
    RECT client{};
    GetClientRect(hwnd_, &client);
    UINT64 slot_published = 0, slot_dropped = 0;
    if (c_.slot) c_.slot->counts(slot_published, slot_dropped);
    std::lock_guard<std::mutex> lock(status_m_);
    Status &s = status_;
    static const char *const kSharpen[] = {"off", "low", "medium", "high"};
    s.new_frames = rs_.new_frames;
    s.presented = rs_.presented;
    s.dropped = slot_dropped + rs_.dropped_uploads;
    s.generated = rs_.generated;
    s.keepalives = rs_.keepalives;
    s.stage_runs = rs_.stage_runs;
    s.shown_fps = rs_.shown_fps;
    s.refresh_hz = rs_.refresh_hz;
    s.upscaler = rs_.upscaler;
    s.scaling_way = rs_.scaling_way;
    s.sharpen = kSharpen[std::clamp(sharpen_, 0, 3)];
    s.aa_failed = rs_.aa_failed;
    s.chroma = chroma_name<char>(chroma_);
    s.antialiasing = aa_name<char>(antialiasing_);
    s.smaa_quality = scaling_quality_word(smaa_quality_);
    s.sharpen_method = sharpen_method_word(sharpen_method_);
    s.scale_to = scale_to_;
    s.scaling = scaling_word(int(scaling_));
    s.scaling_quality = scaling_quality_word(scaling_quality_);
    {
        const bool vsr_now = rs_.scaling_way.find("RTX VSR") != std::string::npos;
        const bool sr_now = rs_.scaling_way.find("NVIDIA SR") != std::string::npos;
        s.vsr = vsr_now ? "on" : rs_.vsr_ok ? "available" : "unavailable";
        s.sr = sr_now ? "on" : rs_.sr_ok ? "available" : "unavailable";
        s.vsr_why = rs_.vsr_why;
        s.sr_why = rs_.sr_why;
    }
    s.rtx_hdr = rs_.rtx_hdr;
    s.rtx_hdr_setting = rtx_hdr_ ? "1" : "0";
    s.framegen_method = framegen_nvidia_ ? "nvidia" : "glasir";
    s.vfg = rs_.vfg;
    s.vfg_why = rs_.vfg_why;
    s.vfg_quality = nvidia_quality_word(nvidia_quality_);
    s.vfg_mode = nvidia_quality_word(std::clamp(rs_.vfg_mode, 0, 2));
    s.reflex = rs_.reflex;
    s.low_latency = low_latency_word(low_latency_);
    s.low_latency_driver = rs_.low_latency_driver < 0 ? "unknown" : rs_.low_latency_driver ? "on" : "off";
    s.order = rs_.order;
    s.framegen = rs_.framegen;
    s.framegen_why = rs_.framegen_why;
    s.framegen_now = rs_.framegen_now;
    s.multiplier = multiplier_;
    s.dlss5 = rs_.dlss5;
    s.dlss5_why = rs_.dlss5_why;
    s.dlss5_way = rs_.dlss5_way;
    s.dlss5_w = rs_.dlss5_w;
    s.dlss5_h = rs_.dlss5_h;
    s.dlss5_evaluates = rs_.dlss5_evaluates;
    s.dlss5_resets = rs_.dlss5_resets;
    s.dlss5_set = d5_;
    s.dlss5_preset_now = rs_.dlss5_preset_now;
    s.dlss5_passes_now = rs_.dlss5_passes_now;
    s.dlss5_out_w = rs_.dlss5_out_w;
    s.dlss5_out_h = rs_.dlss5_out_h;
    s.dlss5_ms = rs_.dlss5_ms;
    s.dlss5_motion_ms = rs_.dlss5_motion_ms;
    s.dlss5_evaluate_ms = rs_.dlss5_evaluate_ms;
    s.dlss5_resolve_ms = rs_.dlss5_resolve_ms;
    s.dlss5_white_now = rs_.dlss5_white_now;
    s.dlss5_key_nits = rs_.dlss5_key_nits;
    s.upscale_ms = rs_.upscale_ms;
    s.stages_ms = rs_.stages_ms;
    s.tearing_now = rs_.tearing_now;
    s.interval_mean = rs_.interval_mean;
    s.interval_sd = rs_.interval_sd;
    s.interval_max = rs_.interval_max;
    s.test_runs = rs_.test_runs;
    s.test_input = rs_.test_w ? std::format("{}x{}", rs_.test_w, rs_.test_h) : std::string();
    s.width = int(c_.layout.width);
    s.height = int(c_.layout.height);
    s.pixelformat = narrow(mpv_format_name(c_.layout.format));
    s.hdr = shown_hdr_;
    s.output_hdr = rs_.output_hdr;
    s.full_range = c_.sdr_full_range && !shown_hdr_;
    s.picture = picture_ == Picture::Auto ? "auto" : picture_ == Picture::Hdr ? "hdr" : "sdr";
    s.window = fullscreen_ ? "fullscreen" : borderless_ ? "borderless" : "windowed";
    s.fullscreen = fullscreen_;
    s.colorspace = rs_.colorspace;
    s.windows_hdr = display_hdr_name(windows_hdr_);
    s.adapter = narrow(presenter_.adapter_name());
    s.tearing = presenter_.tearing();
    s.volume = volume_;
    s.boost = boost_;
    s.delay = delay_;
    s.mute = mute_;
    s.audio_status = audio_status_;
    s.audio_stats = c_.audio_device.empty()
                        ? std::string()
                        : std::format("queue={:.1f}ms underruns={} dropped={}", audio_.queue_ms.load(),
                                      audio_.underruns.load(), audio_.dropped.load());
    s.menu = menu_open_;
    s.menu_tab = menu_tab();  // the menu's state is this thread's (drawn in build_overlay)
    s.hud = hud_;
    s.menu_frames = menu_frames_;
    s.hud_frames = hud_frames_;
    s.toasts = toasts_;
    s.toast = toast_text_;
    s.swap_chains = rs_.swap_chains;
    s.windows = windows_made_;
    s.gsync = rs_.gsync;
    s.screenshots = shots_;
    s.screenshot_files = shot_files_;
    s.screenshot_error = shot_error_;
    s.captures = captures_;
    s.capture_folder = capture_folder_;
    s.bug_reports = reports_;
    s.hwnd = hwnd_;
    s.client_w = client.right;
    s.client_h = client.bottom;
    s.picture_rect = rs_.picture;
    s.fps = rs_.real_fps;
}

// ---------------------------------------------------------------- frame

MenuModel Engine::model() const {
    MenuModel m;
    m.video_w = int(c_.layout.width);
    m.video_h = int(c_.layout.height);
    m.place_w = rs_.picture.right - rs_.picture.left;
    m.place_h = rs_.picture.bottom - rs_.picture.top;
    m.hdr = shown_hdr_;
    m.picture = int(picture_);
    m.live = c_.live;
    m.hdr_available = c_.hdr_available;
    m.output_hdr = rs_.output_hdr;
    m.windows_hdr_off = shown_hdr_ && !m.output_hdr;
    m.fps = rs_.real_fps;
    m.shown_fps = rs_.shown_fps;
    m.gsync = rs_.gsync;
    m.fullscreen = fullscreen_;
    m.borderless = borderless_;
    m.audio = !c_.audio_device.empty() && audio_status_.rfind("error", 0) != 0;
    m.volume = volume_;
    m.boost = boost_;
    m.delay = delay_;
    m.mute = mute_;
    m.hud = hud_;
    m.scaling = int(scaling_);  // Cnn, Anime4k: classic's modes, FSR 1 here (the menu says so)
    m.scaling_quality = scaling_quality_;
    m.nvidia_gpu = nvidia_gpu_;
    m.vsr_ok = rs_.vsr_ok;
    m.sr_ok = rs_.sr_ok;
    m.vsr_why = rs_.vsr_why;
    m.sr_why = rs_.sr_why;
    m.rtx_hdr = rtx_hdr_;
    m.rtx_now = rtx_now_;
    m.rtx_state = rs_.rtx_hdr;
    m.rtx_why = rs_.rtx_hdr_why;
    m.framegen_nvidia = framegen_nvidia_;
    m.vfg_offered = rs_.vfg_offered;
    m.vfg_state = rs_.vfg;
    m.vfg_why = rs_.vfg_why;
    m.nvidia_quality = nvidia_quality_;
    m.vfg_mode = rs_.vfg_mode;
    m.reflex = rs_.reflex;
    m.low_latency = low_latency_;
    m.sharpen = sharpen_;
    m.chroma = chroma_;
    m.antialiasing = antialiasing_;
    m.smaa_quality = smaa_quality_;
    m.aa_failed = rs_.aa_failed;
    m.sharpen_method = sharpen_method_;
    m.scale_to = scale_to_;
    m.enhance_first = enhance_first_;
    m.scaling_way = rs_.scaling_way;
    m.dlss5 = dlss5_;
    m.dlss5_state = rs_.dlss5;
    m.dlss5_why = rs_.dlss5_why;
    m.dlss5_set = d5_;
    const bool d5_on = rs_.dlss5 == "on" && rs_.dlss5_evaluates > 0;
    m.dlss5_w = d5_on ? int(rs_.dlss5_w) : 0;
    m.dlss5_h = d5_on ? int(rs_.dlss5_h) : 0;
    m.dlss5_out_w = d5_on ? int(rs_.dlss5_out_w) : 0;
    m.dlss5_out_h = d5_on ? int(rs_.dlss5_out_h) : 0;
    m.dlss5_passes_now = rs_.dlss5_passes_now;
    m.dlss5_ms = rs_.dlss5_ms;
    m.dlss5_history = rs_.dlss5_history;
    m.dlss5_pq = rs_.dlss5_way == "PQ proxy";
    m.framegen = framegen_;
    m.framegen_available = rs_.framegen != "unavailable";
    m.framegen_state = rs_.framegen;
    m.framegen_why = rs_.framegen_why;
    m.multiplier = multiplier_;
    m.framegen_now = rs_.framegen_now;
    return m;
}

// The overlay (the menu and toasts, the HUD) as Dear ImGui frames, built
// here, on the window's thread (its Win32 backend reads the keyboard and sets
// the cursor), and handed to the render thread as copies of the draw lists.
// Built again every kOverlayTick while the menu or a toast is on, the HUD's
// numbers twice a second; force: at once.
void Engine::build_overlay(bool force) {
    const double now = now_seconds();
    const bool toast_on = now < toast_until_;
    const bool hud_on = hud_ && !menu_open_;
    const bool menu_or_toast = menu_open_ || toast_on;
    const bool had = overlay_ != nullptr;
    if (menu_or_toast != overlay_menu_) force = true;  // a toast came or went: at once
    overlay_menu_ = menu_or_toast;
    if (!menu_or_toast && !hud_on) {
        if (had) {
            overlay_.reset();
            ++overlay_generation_;
            push_settings();
        }
        return;
    }
    const double every = menu_or_toast ? kOverlayTick : 0.5;
    if (!force && had && now - overlay_built_ < every) return;
    overlay_built_ = now;
    if (!presenter_.imgui_ready()) return;

    const UINT w = rs_.width ? rs_.width : 1280, h = rs_.height ? rs_.height : 720;
    const float scale = std::max(0.5f, h / 1080.0f);
    const MenuModel m = model();
    MenuChanges changes;
    auto frame = std::make_shared<OverlayFrame>();
    {
        std::lock_guard<std::recursive_mutex> lock(imgui_m_);
        ImGuiIO &io = ImGui::GetIO();
        for (int pass = 0; pass < 2; ++pass) {
            if (pass == 0 && !menu_or_toast) continue;
            if (pass == 1 && !hud_on) continue;
            ImGui_ImplDX12_NewFrame();
            ImGui_ImplWin32_NewFrame();
            io.DisplaySize = ImVec2(float(w), float(h));  // the swap chain's (the window may be resizing)
            if (styled_scale_ != scale) {
                apply_style(scale);
                styled_scale_ = scale;
            }
            ImGui::NewFrame();
            if (pass == 0) {
                if (menu_open_) {
                    draw_menu(m, changes, scale, menu_opened_);
                    menu_opened_ = false;
                    ++menu_frames_;
                }
                if (toast_on) {
                    const float alpha = float(std::clamp((toast_until_ - now) / kToastFade, 0.0, 1.0));
                    draw_toast(toast_text_, alpha, scale);
                }
            } else {
                frame->hud_rect = draw_hud(status_line(m), scale, w, h);
                ++hud_frames_;
            }
            ImGui::Render();
            frame->copy(pass, ImGui::GetDrawData());
        }
    }
    overlay_ = std::move(frame);
    ++overlay_generation_;
    push_settings();
    apply(changes);
}

// What the menu changed, applied after its frame.
void Engine::apply(const MenuChanges &changes) {
    if (changes.volume) set_volume(*changes.volume, false);
    if (changes.mute) set_mute(*changes.mute, false);
    if (changes.boost) set_boost(*changes.boost, false);
    if (changes.delay) set_delay(*changes.delay, false);
    if (changes.hud) {
        hud_ = *changes.hud;
        save("window", "hud", hud_ ? "1" : "0");
    }
    if (changes.show_as) {
        static const char *const kModes[] = {"fullscreen", "borderless", "windowed"};
        const int a = std::clamp(*changes.show_as, 0, 2);
        if (a == 0) {
            restore_borderless_ = true;
            set_mode(true, true);
        } else {
            set_mode(false, a == 1);
        }
        save("window", "mode", kModes[a]);
    }
    if (changes.picture) set_picture(Picture(*changes.picture), true);
    if (changes.scaling) set_scaling(Scaling(*changes.scaling));
    if (changes.scaling_quality) set_scaling_quality(*changes.scaling_quality);
    if (changes.rtx_hdr) set_rtx_hdr(*changes.rtx_hdr);
    if (changes.low_latency) set_low_latency(*changes.low_latency);
    if (changes.framegen_nvidia) set_framegen_nvidia(*changes.framegen_nvidia);
    if (changes.nvidia_quality) set_nvidia_quality(*changes.nvidia_quality);
    if (changes.sharpen) set_sharpen(*changes.sharpen);
    if (changes.chroma) set_chroma(*changes.chroma);
    if (changes.antialiasing) set_antialiasing(*changes.antialiasing);
    if (changes.smaa_quality) set_smaa_quality(*changes.smaa_quality);
    if (changes.sharpen_method) set_sharpen_method(*changes.sharpen_method);
    if (changes.scale_to) set_scale_to(*changes.scale_to);
    if (changes.enhance_first) set_enhance_first(*changes.enhance_first);
    if (changes.dlss5) set_dlss5(*changes.dlss5, false, true);
    if (changes.dlss5_set) set_dlss5_settings(*changes.dlss5_set);
    if (changes.framegen) set_framegen(*changes.framegen, false);
    if (changes.multiplier) set_multiplier(*changes.multiplier);
    if (changes.close) open_menu(false);
    if (changes.quit) quit_ = true;
}

void Engine::periodic() {
    const double now = now_seconds();
    // DLSS 5's resolution scale, once it has held (set_dlss5_settings).
    if (d5_scale_at_ >= 0 && now - d5_scale_at_ >= 0.3) {
        d5_scale_at_ = -1;
        if (d5_scale_applied_ != d5_.scale) {
            d5_scale_applied_ = d5_.scale;
            push_settings();
        }
    }
    // The signal's verdict at once (an atomic), Windows HDR's state (a query
    // of the display) every 2 s.
    bool signal_moved = false;
    const bool watched = picture_ == Picture::Auto || (picture_ == Picture::Hdr && rtx_hdr_ && nvidia_gpu_);
    if (c_.live && c_.signal && watched) {
        const Signal found = c_.signal->found.load();
        signal_moved = found != Signal::Unknown && (found == Signal::Hdr) != shown_hdr_;
    }
    if (signal_moved || now - last_hdr_check_ >= 2.0) {
        last_hdr_check_ = now;
        follow_picture();  // also when Windows HDR was switched (Win+Alt+B)
    }
    rs_ = renderer_->status();
    if (rs_.device_lost && !quit_) {
        quit_ = true;
    }
    // Frame generation's state, as the render thread has it: logged when it changes.
    const std::string fg = rs_.framegen + (rs_.framegen == "on" ? std::format(" {}x", rs_.framegen_now) : "") +
                           (rs_.framegen_why.empty() ? "" : ": " + rs_.framegen_why);
    if (fg != last_framegen_) {
        if (!last_framegen_.empty() || rs_.framegen != "off") log(L"native: frame generation {}", widen(fg));
        if (rs_.framegen == "unavailable" && framegen_ && !last_framegen_.empty())
            toast("Frame generation cannot run here: " + rs_.framegen_why, 4.0);
        last_framegen_ = fg;
    }
    // DLSS 5's, the same way.
    const std::string d5 = rs_.dlss5 + (rs_.dlss5_why.empty() ? "" : ": " + rs_.dlss5_why);
    if (d5 != last_dlss5_) {
        if (!last_dlss5_.empty() || rs_.dlss5 != "off") log(L"native: DLSS 5 {}", widen(d5));
        if (rs_.dlss5 == "unavailable" && dlss5_ && !last_dlss5_.empty())
            toast("DLSS 5 cannot run here: " + rs_.dlss5_why, 4.0);
        last_dlss5_ = d5;
    }
    // NVIDIA Video Frame Generation's and RTX Video HDR's, the same way (states and reasons, never timings).
    const std::string vfg = rs_.vfg + (rs_.vfg_why.empty() ? "" : ": " + rs_.vfg_why);
    if (vfg != last_vfg_) {
        if (!last_vfg_.empty() || rs_.vfg != "off") log(L"native: NVIDIA Video Frame Generation {}", widen(vfg));
        if (rs_.vfg == "unavailable" && framegen_ && framegen_nvidia_ && !last_vfg_.empty())
            toast("NVIDIA Video Frame Generation cannot run here: Glasir's own makes the frames", 4.0);
        last_vfg_ = vfg;
    }
    const std::string rtx = rs_.rtx_hdr + (rs_.rtx_hdr_why.empty() ? "" : ": " + rs_.rtx_hdr_why);
    if (rtx != last_rtx_) {
        if (!last_rtx_.empty() || rs_.rtx_hdr != "off") log(L"native: RTX Video HDR {}", widen(rtx));
        last_rtx_ = rtx;
    }
    if (now - last_periodic_ >= 0.5) {
        last_periodic_ = now;
        const std::string status = c_.audio_device.empty() ? "off" : audio_.status();
        if (status != audio_status_) {
            if (status.rfind("error:", 0) == 0) toast("Audio " + status, 8.0);
            audio_status_ = status;
        }
        if (audio_notice_at_ > 0 && now >= audio_notice_at_) {
            audio_notice_at_ = 0;
            toast("No sound: the capture card's audio input was not found. Set [audio] device in glasir.ini.", 8.0);
        }
        std::optional<std::string> report;
        {
            std::lock_guard<std::mutex> lock(report_m_);
            report.swap(report_done_);
        }
        if (report) {
            ++reports_;
            toast(*report, 4.0);
        }
    }
    // The cursor goes after a second without moving, over the picture shown full screen.
    const bool hide = !menu_open_ && (fullscreen_ || borderless_) && now - last_mouse_move_ > 1.0 &&
                      GetForegroundWindow() == hwnd_;
    if (hide && !cursor_hidden_) {
        POINT p;
        RECT r;
        GetCursorPos(&p);
        GetWindowRect(hwnd_, &r);
        if (PtInRect(&r, p)) {
            cursor_hidden_ = true;
            SetCursor(nullptr);
        }
    }
}

int Engine::run(std::wstring &error) {
    if (!c_.slot) {
        error = L"no source";
        return 1;
    }
    picture_ = c_.picture;
    shown_hdr_ = c_.live && c_.start_hdr;
    volume_ = std::clamp(c_.volume, 0, 100);
    boost_ = std::clamp(c_.boost, 100, 400);
    delay_ = std::clamp(c_.audio_delay_ms, 0, audio::kMaxDelayMs);
    hud_ = c_.hud;
    scaling_ = c_.scaling;
    sharpen_ = std::clamp(c_.sharpen, 0, 3);
    chroma_ = c_.chroma;
    antialiasing_ = c_.antialiasing;
    smaa_quality_ = std::clamp(c_.smaa_quality, 0, 3);
    sharpen_method_ = std::clamp(c_.sharpen_method, 0, 4);
    scale_to_ = std::max(0, c_.scale_to);
    enhance_first_ = c_.enhance_first;
    dlss5_ = c_.dlss5;
    d5_.intensity = std::clamp(c_.dlss5_intensity, 0, 100);
    d5_.preset = std::clamp(c_.dlss5_preset, 0, 1);
    d5_.style = std::clamp(c_.dlss5_style, 0, 2);
    d5_.local_tone = std::clamp(c_.dlss5_local_tone, 0, 100);
    d5_.structure = std::clamp(c_.dlss5_structure, 0, 100);
    d5_.skin = std::clamp(c_.dlss5_skin, 0, 100);
    d5_.color = std::clamp(c_.dlss5_color, 0, 100);
    d5_.character_mask = c_.dlss5_character_mask;
    d5_.skin_independent = c_.dlss5_skin_independent;
    d5_.ui_correction = c_.dlss5_ui_correction;
    d5_.passes = std::clamp(c_.dlss5_passes, 1, Dlss5Tuning::kMaxPasses);
    d5_.scale = d5_scale_applied_ = std::clamp(c_.dlss5_scale, 50, 100);
    d5_.white_auto = c_.dlss5_white_nits <= 0;
    d5_.white = d5_.white_auto ? int(Dlss5Tuning::kDefaultWhiteNits) : std::clamp(c_.dlss5_white_nits, 203, 1000);
    d5_.stability = std::clamp(c_.dlss5_stability, 0, 100);
    framegen_ = c_.framegen;
    multiplier_ = std::clamp(c_.multiplier, 2, 4);
    scaling_quality_ = std::clamp(c_.scaling_quality, 0, 3);
    low_latency_ = std::clamp(c_.low_latency, 0, 2);
    framegen_nvidia_ = c_.framegen_nvidia;
    nvidia_quality_ = std::clamp(c_.nvidia_quality, 0, 3);
    rtx_hdr_ = c_.rtx_hdr;
    {
        // GLASIR_FRAMEGEN_CAPTURE_AFTER=<s>: F9's frames that many seconds after the start, without a report.
        wchar_t text[16]{};
        const DWORD n = GetEnvironmentVariableW(L"GLASIR_FRAMEGEN_CAPTURE_AFTER", text, 16);
        if (n > 0 && n < 16 && _wtof(text) > 0) capture_after_ = now_seconds() + _wtof(text);
    }
    if (!create_window(error)) return 1;
    std::wstring why;
    if (!presenter_.init(hwnd_, c_.layout, why, c_.gpu_set ? &c_.gpu : nullptr)) {
        error = L"The native engine could not start Direct3D 12: " + why + L". Set engine.backend = classic.";
        DestroyWindow(hwnd_);
        return 1;
    }
    {
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY), &mi);
        log(L"native: on {} ({}), drawn by {}", mi.szDevice,
            c_.monitor.empty() ? L"the primary screen" : L"[display] monitor", presenter_.adapter_name());
    }
    awake_.set(!IsIconic(hwnd_));
    windows_hdr_ = window_hdr_state(hwnd_);
    {
        DXGI_ADAPTER_DESC1 desc{};
        nvidia_gpu_ = presenter_.adapter() && SUCCEEDED(presenter_.adapter()->GetDesc1(&desc)) && desc.VendorId == 0x10DE;
    }
    if (c_.live && picture_ == Picture::Hdr && rtx_hdr_ && nvidia_gpu_) {
        // RTX Video HDR for SDR: the frames start as SDR unless the signal is known to be HDR.
        const PictureChoice pc = choose_picture(int(picture_), c_.live, c_.start_hdr ? 1 : -1, false, rtx_hdr_, nvidia_gpu_);
        shown_hdr_ = pc.frames_hdr;
        rtx_now_ = pc.rtx_hdr;
    }
    static const char *const kSharpen[] = {"off", "low", "medium", "high"};
    log(L"native: picture {} {}x{} @ {:.3f} from \"{}\", shown as {}; Windows HDR {}", format_name(c_.layout.format),
        c_.layout.width, c_.layout.height, c_.fps, c_.source_name,
        rtx_now_ ? L"HDR (SDR frames through RTX Video HDR)" : shown_hdr_ ? L"HDR" : L"SDR",
        widen(display_hdr_name(windows_hdr_)));
    static const wchar_t *const kScaling[] = {L"Lanczos", L"FSR 1", L"RTX VSR", L"FSR 1 (ArtCNN is classic only)",
                                              L"FSR 1 (Anime4K is classic only)", L"NVIDIA SR"};
    log(L"native: stages {}: scaling {}{}, Sharpen {} ({}), Supersample {}; enhancer {}; frame generation {} ({}x{}); "
        L"NVIDIA Reflex {}",
        widen(stage_order_name(enhance_first_)), kScaling[std::clamp(int(scaling_), 0, 5)],
        scaling_ == Scaling::Nvidia ? std::format(L" (quality {})", widen(scaling_quality_word(scaling_quality_)))
                                    : std::wstring(),
        widen(kSharpen[sharpen_]), widen(sharpen_method_word(sharpen_method_)),
        scale_to_ > 0 ? std::to_wstring(scale_to_) : std::wstring(L"off"),
        c_.test_stage ? L"the test stage"
        : dlss5_      ? std::format(L"DLSS 5 (strength {}%, preset {}, style {}, local tone {}, structure {}, "
                                    L"skin {}{}, colour {}, stability {}, UI correction {}, {} pass(es), {} %, HDR white {})",
                                    d5_.intensity, d5_.preset, widen(kDlss5Styles[d5_.style]),
                                    d5_.local_tone, d5_.structure, d5_.skin, d5_.character_mask ? L" with the mask" : L"",
                                    d5_.color, d5_.stability, d5_.ui_correction ? L"on" : L"off", d5_.passes, d5_.scale,
                                    d5_.white_auto ? std::wstring(L"auto") : std::to_wstring(d5_.white))
                      : std::wstring(L"none (DLSS 5 off)"),
        framegen_ ? L"on" : L"off",
        multiplier_,
        framegen_nvidia_ ? std::format(L", made by NVIDIA, quality {}", widen(nvidia_quality_word(nvidia_quality_)))
                         : std::wstring(),
        widen(low_latency_word(low_latency_)));

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    const std::string font = windows_font("segoeui.ttf");
    if (font.empty() || !io.Fonts->AddFontFromFileTTF(font.c_str())) io.Fonts->AddFontDefault();
    const std::string bold = windows_font("seguisb.ttf");
    if (!bold.empty()) io.Fonts->AddFontFromFileTTF(bold.c_str());
    ImGui_ImplWin32_Init(hwnd_);
    if (!presenter_.imgui_init()) log(L"native: the menu's renderer could not start: no menu or toasts");

    // Sound.
    g_audio_log.open(c_.audio_log);
    audio_.delay_ms = delay_;
    update_gain();
    if (c_.audio_device.empty()) {
        g_audio_log.line("audio off (no device)");
        if (c_.audio_missing) audio_notice_at_ = now_seconds() + 4.0;
    } else {
        audio_.start(narrow(c_.audio_device), c_.audio_min_period);
    }

    // IPC.
    command_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    publish();
    IpcHandler handler;
    handler.get_property = [this](const std::string &name) { return property(name); };
    handler.command = [this](const std::vector<std::string> &w) {
        static const char *const kKnown[] = {"quit", "quit-watch-later", "stop", "keypress", "keydown", "screenshot",
                                             "set_property", "set", "add", "cycle", "script-message",
                                             "script-message-to"};
        if (std::none_of(std::begin(kKnown), std::end(kKnown), [&](const char *k) { return w[0] == k; })) return false;
        {
            std::lock_guard<std::mutex> lock(cmd_m_);
            commands_.push_back(w);
        }
        SetEvent(command_event_);
        return true;
    };
    if (!c_.ipc_pipe.empty()) ipc_.start(c_.ipc_pipe, std::move(handler));

    // The render thread: everything on the GPU from here on.
    renderer_ = std::make_unique<Renderer>(presenter_, c_.layout, c_.test_stage);
    renderer_->start(render_settings(), imgui_m_);

    // Frames: the FrameSlot into the upload ring.
    frames_ = std::thread([this] {
        SetThreadDescription(GetCurrentThread(), L"Glasir frames");
        while (!stop_frames_) {
            FrameSlot::TakeInfo info;
            const std::vector<BYTE> *frame = c_.slot->take(100, &info);
            if (!frame) {
                if (c_.slot->stopped()) return;
                continue;
            }
            presenter_.write_frame(frame->data(), frame->size(), info.is_new_frame, info.stamp);
        }
    });

    // The loop: a message, an IPC command, another Glasir, or the overlay's
    // next frame.
    bool source_ended = false;
    // The menu's and toasts' next frame on time (a plain wait rounds up to
    // the system's 15.6 ms tick: about 32 frames a second).
    HANDLE tick = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    while (!quit_) {
        const double now = now_seconds();
        const bool animating = menu_open_ || now < toast_until_ + 0.05;
        HANDLE handles[3] = {command_event_};
        DWORD count = 1, timeout = screenshot_asked_ ? 10 : 100;
        if (c_.quit_event) handles[count++] = c_.quit_event;
        if (animating && tick) {
            LARGE_INTEGER due;
            due.QuadPart = -LONGLONG(std::clamp(overlay_built_ + kOverlayTick - now, 0.0005, kOverlayTick) * 1e7);
            SetWaitableTimer(tick, &due, 0, nullptr, nullptr, FALSE);
            handles[count++] = tick;
        } else if (animating) {
            timeout = DWORD(kOverlayTick * 1000);
        }
        MsgWaitForMultipleObjectsEx(count, handles, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) quit_ = true;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (c_.quit_event && WaitForSingleObject(c_.quit_event, 0) == WAIT_OBJECT_0) {
            log(L"another Glasir started: closing");
            r_.quit_by_other = true;
            break;
        }
        run_commands();
        if (quit_) break;
        if (c_.slot->stopped() && !source_ended) {
            source_ended = true;
            log(L"native: the source ended");
            quit_ = true;
            break;
        }
        periodic();
        poll_screenshot();
        poll_capture();
        build_overlay(false);
        publish();
    }
    if (tick) CloseHandle(tick);
    awake_.set(false);

    // Closing: frames, the render thread, IPC, sound, the menu's renderer,
    // the presenter, the window.
    stop_frames_ = true;
    if (frames_.joinable()) frames_.join();
    rs_ = renderer_->status();
    renderer_->stop();
    ipc_.stop();
    audio_.halt();
    g_audio_log.line(std::format("audio closed: {} underruns, {} samples dropped", audio_.underruns.load(),
                                 audio_.dropped.load()));
    g_audio_log.close();
    if (shot_thread_.joinable()) shot_thread_.join();
    if (report_thread_.joinable()) report_thread_.join();
    poll_screenshot();
    presenter_.imgui_shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    r_.presented = presenter_.presented();
    r_.new_frames = rs_.new_frames;
    r_.generated = rs_.generated;
    log(L"native: {} frames presented, {} new frames shown, {} made in between, {} keepalives, {} swap chain(s), "
        L"{} window(s), {} dropped on upload",
        presenter_.presented(), rs_.new_frames, rs_.generated, rs_.keepalives, presenter_.swap_chains_created(),
        windows_made_, presenter_.dropped_uploads());
    presenter_.shutdown();
    if (command_event_) CloseHandle(command_event_);
    command_event_ = nullptr;
    HWND hwnd = hwnd_;
    hwnd_ = nullptr;
    DestroyWindow(hwnd);

    // What was changed while playing is kept for next time (mute is not: a
    // muted start would be a surprise), as the classic engine keeps it.
    std::vector<IniValue> values;
    if (volume_ != c_.volume) values.push_back({"audio", "volume", std::to_string(volume_)});
    if (boost_ != c_.boost) values.push_back({"audio", "boost", std::to_string(boost_)});
    if (delay_ != c_.audio_delay_ms) values.push_back({"audio", "delay_ms", std::to_string(delay_)});
    auto hundredths = [](int v) { return std::format("{:.2f}", v / 100.0); };
    if (d5_.intensity != c_.dlss5_intensity) values.push_back({"dlss5", "intensity", std::to_string(d5_.intensity)});
    if (d5_.local_tone != c_.dlss5_local_tone) values.push_back({"dlss5", "local_tone", hundredths(d5_.local_tone)});
    if (d5_.structure != c_.dlss5_structure) values.push_back({"dlss5", "structure", hundredths(d5_.structure)});
    if (d5_.skin != c_.dlss5_skin) values.push_back({"dlss5", "skin", hundredths(d5_.skin)});
    if (d5_.color != c_.dlss5_color) values.push_back({"dlss5", "color", hundredths(d5_.color)});
    if (d5_.stability != c_.dlss5_stability) values.push_back({"dlss5", "stability", hundredths(d5_.stability)});
    if (d5_.scale != c_.dlss5_scale) values.push_back({"dlss5", "resolution_scale", std::to_string(d5_.scale)});
    const int white_now = d5_.white_auto ? 0 : d5_.white;
    if (white_now != c_.dlss5_white_nits)
        values.push_back({"dlss5", "hdr_white_nits", white_now ? std::to_string(white_now) : std::string("auto")});
    for (const auto &v : values)
        log(L"keeping {}.{} = {} in {}", widen(v.section), widen(v.key), widen(v.value), c_.settings_path);
    if (!values.empty() && !c_.settings_path.empty()) ini_save_values(c_.settings_path, values);
    if (rs_.device_lost) {
        error = L"The GPU was reset (driver update or crash). Start Glasir again.";
        return 1;
    }
    return 0;
}

}  // namespace

int run(const Config &config, Result &result, std::wstring &error) {
    Engine engine(config, result);
    return engine.run(error);
}

}  // namespace glasir::native
