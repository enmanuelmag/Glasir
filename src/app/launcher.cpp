// SPDX-License-Identifier: MIT
#include "launcher.h"

#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include "audio_endpoint.h"
#include "components.h"
#include "devices.h"
#include "display_hdr.h"
#include "glasir_version.h"
#include "display.h"
#include "gpu.h"
#include "log.h"
#include "settings.h"
#include "ui_style.h"
#include "ui_widgets.h"
#include "chroma_ui.h"
#include "update.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

using Microsoft::WRL::ComPtr;

namespace glasir {
namespace {

// ---------------------------------------------------------------- what the PC has

struct Found {
    std::vector<CaptureDevice> devices;
    std::vector<std::wstring> directshow_only;
    std::vector<AudioInput> audio;
    GpuInfo gpu;          // the GPU the chosen engine draws on (Survey::follow)
    GpuInfo primary_gpu;  // the primary screen's: the classic engine's
    std::vector<Monitor> monitors;
    std::vector<GpuInfo> gpus;
};

// Looked up on a thread of its own: opening every card to read its modes
// takes a moment, and the window should be there at once.
class Survey {
public:
    void start() {
        thread_ = std::thread([this] {
            const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            Found f;
            f.devices = list_devices();
            for (const auto &name : list_directshow_devices()) {
                bool known = false;
                for (const auto &d : f.devices) known = known || names_match(d.name, name);
                if (!known) f.directshow_only.push_back(name);
            }
            f.audio = list_audio_inputs();
            f.gpu = f.primary_gpu = display_gpu();
            f.monitors = list_monitors();
            f.gpus = list_gpus();
            if (SUCCEEDED(com)) CoUninitialize();
            std::lock_guard lock(m_);
            found_ = std::move(f);
            done_ = true;
        });
    }
    ~Survey() {
        if (thread_.joinable()) thread_.join();
    }
    bool done() const { return done_; }
    const Found &found() const { return found_; }  // once done
    // Once done: found().gpu as the choices have it (the native engine's
    // [display] screen and GPU, or the primary screen's for the classic one).
    void follow(bool native, const std::wstring &monitor, const std::wstring &gpu) {
        if (!done_) return;
        const GpuInfo g = native ? pick_display(found_.monitors, found_.gpus, monitor, gpu).gpu : found_.primary_gpu;
        found_.gpu = g.found ? g : found_.primary_gpu;
    }

private:
    std::thread thread_;
    std::mutex m_;
    std::atomic<bool> done_{false};
    Found found_;
};

// ---------------------------------------------------------------- the choices

struct Choice {
    bool native = true;   // [engine] backend: Glasir's own Direct3D 12 engine, else mpv (classic)
    std::wstring device;  // "" = automatic
    UINT32 width = 0, height = 0;
    double fps = 0;
    bool hdr_auto = false;  // SDR or HDR as the signal turns out to be (hdr then says nothing)
    bool hdr = false;
    bool rtx_hdr = false;   // Picture = HDR on an NVIDIA RTX GPU: an SDR signal through RTX Video HDR
    bool dlss5 = true;
    bool framegen = true;
    bool fast = false;
    bool nvidia = false;     // NVIDIA Video Frame Generation makes the frames in between
    int nvidia_quality = 1;  // 0 low, 1 medium, 2 high, 3 auto
    int multiplier = 2;      // frames shown for each of the game's: 2, 3 or 4
    bool audio = true;
    std::wstring audio_device;
    bool audio_auto_delay = false;
    bool borderless = true;
    bool fullscreen = false;  // mpv's own full screen (borderless is then true)
    bool skip_bars = false;
    bool hud = false;
    std::wstring monitor = L"primary";  // [display] monitor (native engine)
    std::wstring gpu = L"auto";         // [display] gpu (native engine)
    bool show = true;
    Settings::Scaling scaling = Settings::Scaling::Mpv;
    int scaling_quality = 1;  // scaling = nvidia: its model, 0 low .. 3 ultra
    int scale_to = 0;         // the height the scaler makes the picture; 0: its place on the screen
    int sharpen = 0;          // the sharpening pass on the picture as shown: 0 off, 1 low, 2 medium, 3 high
    Chroma chroma = Chroma::Hybrid;
    AntiAliasing antialiasing = AntiAliasing::Off;
    int smaa_quality = 2;  // Low, Medium, High (default), Ultra
    int sharpen_method = 0;   // which sharpener (native engine): 0 RCAS, 1 NIS, 2 Adaptive, 3 Luma Bilateral, 4 FineSharp
    int supersample_lines = 0;  // the size Supersample last had in this window (not saved): for switching it on again
    int low_latency = 0;      // NVIDIA Reflex's low latency mode: 0 off, 1 on, 2 on with boost
    UINT32 shown_height = 0;  // the mode the window shows (automatic resolved), for the scaling note
};

struct ModeItem {
    UINT32 width, height;
    double fps;
};

std::string utf8(const std::wstring &s) { return narrow(s); }

// 60 and 59.94 are different modes on most cards, so only a rate within a
// hundredth of a whole number (144.001) is shown as that number.
std::string fps_text(double fps) {
    const double r = std::round(fps);
    return std::abs(fps - r) < 0.01 ? std::format("{:.0f}", r) : std::format("{:.2f}", fps);
}

std::string mode_text(UINT32 w, UINT32 h, double fps) { return std::format("{} x {}  \xC2\xB7  {} fps", w, h, fps_text(fps)); }

// The device's modes Glasir can read in this picture mode, largest first.
std::vector<ModeItem> modes_for(const CaptureDevice *d, bool hdr) {
    std::vector<ModeItem> out;
    if (!d) return out;
    for (const auto &m : d->modes) {
        if (!m.supported || (m.format == PixelFormat::P010) != hdr) continue;
        bool dup = false;
        for (const auto &o : out) dup = dup || (o.width == m.width && o.height == m.height && std::abs(o.fps - m.fps) < 0.01);
        if (!dup) out.push_back({m.width, m.height, m.fps});
    }
    std::sort(out.begin(), out.end(), [](const ModeItem &a, const ModeItem &b) {
        if (a.width * a.height != b.width * b.height) return a.width * a.height > b.width * b.height;
        return a.fps > b.fps;
    });
    return out;
}

// Whether the card also offers this mode in HDR (10-bit, P010).
bool has_hdr(const CaptureDevice *d, UINT32 w, UINT32 h, double fps) {
    if (!d) return false;
    for (const auto &m : d->modes)
        if (m.supported && m.format == PixelFormat::P010 && m.width == w && m.height == h && std::abs(m.fps - fps) < 0.01)
            return true;
    return false;
}

// A list item with "HDR" at its right end when hdr is set.
bool mode_item(const std::string &label, bool on, bool hdr) {
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const bool clicked = ImGui::Selectable(label.c_str(), on);
    if (hdr) {
        const char *tag = "HDR";
        ImGui::SameLine(right - ImGui::CalcTextSize(tag).x - ImGui::GetStyle().ItemSpacing.x);
        ImGui::TextColored(ImGui::GetStyleColorVec4(on || ImGui::IsItemHovered() ? ImGuiCol_Text : ImGuiCol_TextDisabled), "%s", tag);
    }
    return clicked;
}

// ---------------------------------------------------------------- the window

struct Window {
    HWND hwnd = nullptr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swapchain;
    ComPtr<ID3D11RenderTargetView> rtv;
    UINT resize_w = 0, resize_h = 0;
    float dpi_scale = 1;
    bool closed = false;
};
Window *g_window = nullptr;

void make_target(Window &w) {
    ComPtr<ID3D11Texture2D> back;
    w.swapchain->GetBuffer(0, IID_PPV_ARGS(&back));
    w.device->CreateRenderTargetView(back.Get(), nullptr, &w.rtv);
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    // Ignore auto-repeated Enter key-downs (e.g. Enter still held from launching Glasir
    // or closing a setup dialog) so Enter-to-play only fires on a fresh press.
    if (msg == WM_KEYDOWN && wparam == VK_RETURN && (lparam & (1 << 30)) != 0) return 0;
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam)) return 1;
    Window *w = g_window;
    switch (msg) {
    case WM_SIZE:
        if (w && wparam != SIZE_MINIMIZED) {
            w->resize_w = LOWORD(lparam);
            w->resize_h = HIWORD(lparam);
        }
        return 0;
    case WM_DPICHANGED:
        if (w) {
            w->dpi_scale = HIWORD(wparam) / 96.0f;
            const RECT *r = reinterpret_cast<RECT *>(lparam);
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wparam & 0xFFF0) == SC_KEYMENU) return 0;  // no Alt menu
        break;
    case WM_CLOSE:
        if (w) w->closed = true;
        return 0;
    case WM_DESTROY:
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

bool open_window(Window &w) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    wc.lpszClassName = L"GlasirLauncher";
    RegisterClassExW(&wc);

    // Sized for the monitor the mouse is on, in its DPI.
    POINT cursor{};
    GetCursorPos(&cursor);
    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(monitor, &mi);
    UINT dpi = 96;
    if (HWND desktop = GetDesktopWindow()) dpi = GetDpiForWindow(desktop);
    using GetDpiForMonitorFn = HRESULT(WINAPI *)(HMONITOR, int, UINT *, UINT *);
    if (HMODULE shcore = LoadLibraryW(L"shcore.dll")) {
        if (auto fn = reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor"))) {
            UINT x = 96, y = 96;
            if (SUCCEEDED(fn(monitor, 0, &x, &y))) dpi = x;
        }
    }
    w.dpi_scale = dpi / 96.0f;
    // A fixed size: 780 x 540 inside the frame at 96 DPI (the pages scroll where they are longer).
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT frame{0, 0, LONG(std::lround(780 * w.dpi_scale)), LONG(std::lround(540 * w.dpi_scale))};
    AdjustWindowRectExForDpi(&frame, style, FALSE, 0, dpi);
    const RECT &work = mi.rcWork;
    const int width = std::min(int(frame.right - frame.left), int(work.right - work.left));
    const int height = std::min(int(frame.bottom - frame.top), int(work.bottom - work.top));
    const int x = work.left + (work.right - work.left - width) / 2;
    const int y = work.top + std::max(0L, (work.bottom - work.top - height) / 2);
    w.hwnd = CreateWindowExW(0, wc.lpszClassName, L"Glasir", style, x, y, width, height, nullptr, nullptr, wc.hInstance,
                             nullptr);
    if (!w.hwnd) return false;
    const BOOL dark = TRUE;  // a dark title bar to match
    DwmSetWindowAttribute(w.hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = w.hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                               D3D11_SDK_VERSION, &sd, &w.swapchain, &w.device, nullptr, &w.context);
    if (hr == DXGI_ERROR_UNSUPPORTED)  // no GPU driver: the software one will do for a window
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd,
                                           &w.swapchain, &w.device, nullptr, &w.context);
    if (FAILED(hr)) {
        log(L"launcher: no Direct3D 11 ({})", hresult_text(hr));
        DestroyWindow(w.hwnd);
        return false;
    }
    make_target(w);
    ShowWindow(w.hwnd, SW_SHOWDEFAULT);
    UpdateWindow(w.hwnd);
    SetForegroundWindow(w.hwnd);
    return true;
}

// ---------------------------------------------------------------- drawing
//
// The window in the look of ui_style.h, with ui_widgets.h's controls, at a
// fixed size: a rail at the left (the name, four pages, what the PC has), the
// page at the right (scrolled only where it is longer than the window), and a
// bar along the bottom with what Play will run and Play itself. Play has what
// a player sets for a session (the card, DLSS 5, frame generation); the
// other pages what is set once. What a line is for is in its tooltip; a note
// stays on screen only where it says something to do.

enum Page { PagePlay, PageGraphics, PageDisplay, PageSystem, PageCount };

// The window's own surfaces, around the cards (ui::kCard) on the page.
const ImVec4 kRail(0.063f, 0.063f, 0.078f, 1.0f);    // #101014
const ImVec4 kPane(0.078f, 0.078f, 0.094f, 1.0f);    // the page
const ImVec4 kFooter(0.051f, 0.051f, 0.063f, 1.0f);  // the bar with Play
const ImVec4 kHairline(1.0f, 1.0f, 1.0f, 0.07f);
const ImVec4 kGood(0.45f, 0.84f, 0.55f, 1.0f);  // a green dot: on and working

void dim(const std::string &text) { ui::note(text.c_str()); }

// One pixel at 96 DPI, in the window's pixels (the font is 18 pixels there).
float px(float v) { return std::round(v * ImGui::GetFontSize() / 18.0f); }

// Where a line's control starts, after its label.
float column() { return ImGui::GetFontSize() * 6.0f; }

// A label in the left column and the widget's start.
void row(const char *label) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(column());
    ImGui::SetNextItemWidth(-1);
}

// The text cut to `width` (in the current font) with an ellipsis at its end.
std::string fit(const std::string &text, float width) {
    if (ImGui::CalcTextSize(text.c_str()).x <= width) return text;
    const std::string ellipsis = "\xE2\x80\xA6";
    std::string t = text;
    while (!t.empty()) {
        size_t n = t.size() - 1;
        while (n > 0 && (static_cast<unsigned char>(t[n]) & 0xC0) == 0x80) --n;  // whole UTF-8 characters
        t.resize(n);
        while (!t.empty() && t.back() == ' ') t.pop_back();
        if (ImGui::CalcTextSize((t + ellipsis).c_str()).x <= width) return t + ellipsis;
    }
    return ellipsis;
}

// "NVIDIA GeForce RTX 5070 Ti" -> "RTX 5070 Ti": the GPU's name for a pill.
std::string gpu_short(const std::wstring &name) {
    std::string n = narrow(name);
    for (const char *cut : {"NVIDIA ", "GeForce ", "(R)", "(TM)", " Graphics", "AMD "}) {
        for (size_t at = n.find(cut); at != std::string::npos; at = n.find(cut)) n.erase(at, std::strlen(cut));
    }
    while (!n.empty() && n.back() == ' ') n.pop_back();
    while (!n.empty() && n.front() == ' ') n.erase(0, 1);
    return n.empty() ? narrow(name) : n;
}

// "Save a bug report", on a thread of its own (it takes a second or two).
struct BugReport {
    enum State { Idle, Saving, Saved, Failed };
    std::atomic<int> state{Idle};
    std::wstring error;  // Failed (set before state)
    std::thread thread;
    ~BugReport() {
        if (thread.joinable()) thread.join();
    }
    void start(const std::function<bool(std::wstring &, std::wstring &)> &save) {
        if (state == Saving) return;
        if (thread.joinable()) thread.join();
        state = Saving;
        thread = std::thread([this, save] {
            std::wstring zip, e;
            if (save(zip, e)) {
                // Explorer shows it, chosen, ready to be dragged into a message.
                const std::wstring select = L"/select,\"" + zip + L"\"";
                ShellExecuteW(nullptr, L"open", L"explorer.exe", select.c_str(), nullptr, SW_SHOWNORMAL);
                state = Saved;
            } else {
                error = e;
                state = Failed;
            }
        });
    }
};

// Video super resolution is the GPU's: on another GPU a saved VSR becomes
// FSR 1 - once the GPU is known (the first frames are drawn before it is
// found). On every frame, whichever page is shown.
void keep_scaling_possible(Choice &c, const Found *f) {
    if (!f || !f->gpu.found) return;
    const std::wstring vsr = vsr_kind(f->gpu);
    if (c.scaling == Settings::Scaling::Vsr && vsr == L"none") c.scaling = Settings::Scaling::Fsr;
    if (c.scaling == Settings::Scaling::Nvidia && vsr != L"nvidia") c.scaling = Settings::Scaling::Fsr;  // NVIDIA RTX only
}

// Where NVIDIA keeps the settings a program cannot set for itself (RTX Video
// Super Resolution's quality): the NVIDIA app, or else the NVIDIA Control
// Panel (a Store app, opened by its name in the shell's Apps folder).
void open_nvidia_settings() {
    wchar_t programs[MAX_PATH] = {};
    GetEnvironmentVariableW(L"ProgramW6432", programs, MAX_PATH);
    const std::wstring app = std::wstring(programs) + L"\\NVIDIA Corporation\\NVIDIA app\\CEF\\NVIDIA App.exe";
    if (GetFileAttributesW(app.c_str()) != INVALID_FILE_ATTRIBUTES) {
        ShellExecuteW(nullptr, L"open", app.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    ShellExecuteW(nullptr, L"open",
                  L"shell:AppsFolder\\NVIDIACorp.NVIDIAControlPanel_56jybvy8sckqj!NVIDIACorp.NVIDIAControlPanel", nullptr,
                  nullptr, SW_SHOWNORMAL);
}

// How a capture smaller than the screen is scaled up, then the sharpening
// and Supersample. sr_installed: NVIDIA's Video Super Resolution is
// downloaded. True when its download was asked for.
bool scaling_rows(Choice &c, const Found *f, bool sr_installed) {
    const auto classic_only = [&c](Settings::Scaling v) {
        return c.native && (v == Settings::Scaling::Cnn || v == Settings::Scaling::Anime4k);
    };
    bool download = false;
    const std::wstring vsr = f ? vsr_kind(f->gpu) : L"none";
    const char *vsr_label = vsr == L"intel" ? "Intel Video Super Resolution" : "NVIDIA RTX Video Super Resolution";
    struct Option {
        Settings::Scaling value;
        const char *label;
        const char *tip;
    };
    const Option options[] = {
        {Settings::Scaling::Mpv, "Lanczos (mpv's)", "A classic soft, clean scaler: the lightest on the GPU."},
        {Settings::Scaling::Fsr, "AMD FSR 1 (sharper)", "AMD's edge-adaptive upscaling: sharper than Lanczos, on any GPU."},
        {Settings::Scaling::Vsr, vsr_label,
         "The GPU's own video super resolution, in its video engine (FSR 1 where it cannot run)."},
        {Settings::Scaling::Nvidia, "NVIDIA Super Resolution (quality levels, keeps G-SYNC)",
         "NVIDIA's models for clean pictures, run by Glasir: a choice of quality, and G-SYNC stays on. RTX GPUs."},
        {Settings::Scaling::Cnn, "ArtCNN (neural, the most detail)",
         "A neural scaler with the most detail, for more GPU time. Classic engine only."},
        {Settings::Scaling::Anime4k, "Anime4K (cel-shaded and drawn styles)",
         "Made for cel-shaded and drawn styles, for more GPU time. Classic engine only."},
    };
    // What the scaling has to do as things are: the capture against its place on this screen (16:9), and
    // the size Supersample names.
    const int screen_w = GetSystemMetrics(SM_CXSCREEN), screen_h = GetSystemMetrics(SM_CYSCREEN);
    const int place_h = std::min(screen_h, screen_w * 9 / 16);  // a 16:9 picture's place on this screen
    const int capture_h = int(c.shown_height);                  // 0: not known
    row("Scaling");
    const char *current = options[0].label;
    for (const Option &o : options)
        if (o.value == c.scaling) current = o.label;
    if (ui::begin_combo("##scaling", current)) {
        for (const Option &o : options) {
            const bool off = (o.value == Settings::Scaling::Vsr && vsr == L"none") ||
                             (o.value == Settings::Scaling::Nvidia && vsr != L"nvidia") || classic_only(o.value);
            if (off) ImGui::BeginDisabled();
            if (ImGui::Selectable(o.label, o.value == c.scaling)) c.scaling = o.value;
            ui::tooltip(o.tip);
            if (off) ImGui::EndDisabled();
        }
        ImGui::EndCombo();
    }
    ui::tooltip("How a capture smaller than the screen is scaled up, before DLSS 5.");
    // Nothing for it to scale up: say so, or the choice looks as if it did something.
    if (classic_only(c.scaling))
        dim("Not in the native engine: FSR 1 scales instead. Pick another Scaling, or the classic engine (System).");
    else if (capture_h && capture_h >= place_h && !(c.scale_to > capture_h && c.scaling != Settings::Scaling::Mpv))
        dim(capture_h > place_h ? "Not used now: the capture is larger than the screen, and is scaled down to it."
                                : "Not used now: the capture already fills the screen.");
    else if (capture_h && capture_h < place_h && c.scale_to && c.scale_to <= capture_h &&
             c.scaling != Settings::Scaling::Mpv)
        dim("Not used now: the capture is as large as Supersample's size, so mpv's own scaler takes it to the screen.");
    // NVIDIA's has quality levels, and they are the driver's: a program can
    // only ask for the super resolution, not say how strong (mpv's filter,
    // like every program's, passes "on"). So: where to set it.
    if (c.scaling == Settings::Scaling::Vsr && vsr == L"nvidia") {
        dim("Its quality (1 to 4, or Auto) is set in the NVIDIA app, for every program: System, Video, Super "
            "resolution. Glasir cannot set it. G-SYNC does not run while it does (the driver's doing).");
        if (ImGui::SmallButton("Open the NVIDIA app")) open_nvidia_settings();
    }
    // Glasir's own run of NVIDIA's super resolution: its model is chosen here.
    if (c.scaling == Settings::Scaling::Nvidia) {
        ImGui::PushID("scaling");
        const int q = ui::choice("Quality", {"Low", "Medium", "High", "Ultra"}, c.scaling_quality, column(),
                                 "NVIDIA's model: a higher level is larger and takes more GPU time.",
                                 {"The smallest model: leaves the most GPU time for DLSS 5 and frame generation.",
                                  "A middle model: a good pick beside DLSS 5 or frame generation.",
                                  "A larger model: best without DLSS 5 or frame generation.",
                                  "The largest model: the most GPU time, for when nothing else runs."});
        if (q >= 0) c.scaling_quality = q;
        if (!sr_installed) {
            dim("NVIDIA's Video Super Resolution is not downloaded yet (NVIDIA's package, about 440 MB). Until it is, "
                "FSR 1 scales.");
            if (ImGui::Button("Download it")) download = true;
        } else if (capture_h > place_h && c.scale_to > capture_h) {
            // The add-on only gets the picture at the screen's size: FSR 1 makes Supersample's size in mpv.
            dim("Not used now: the capture is larger than the screen, so FSR 1 makes Supersample's size.");
        }
        ImGui::PopID();
    }
    ui::divider();
    // Apart from the scaling: a sharpening pass on the picture as it is shown.
    const int sharpen = ui::choice(
        "Sharpen", {"Off", "Low", "Medium", "High"}, c.sharpen, column(),
        c.native ? "Sharpens the picture as it is shown, for next to no GPU time. It adds to FSR 1's own, and DLSS 5 "
                   "keeps most of it."
                 : "Sharpens the picture as it is shown, for next to no GPU time. It adds to FSR 1's own; with NVIDIA "
                   "Super Resolution it sharpens the capture first.",
        {"No sharpening pass.", "A light touch.", "Clearly crisper.", "The strongest: also brings up a game's grain."});
    if (sharpen >= 0) c.sharpen = sharpen;
    // Which sharpener runs it (glasir.ini video.sharpen_method): the native engine's five; the classic engine
    // has FSR 1's RCAS alone.
    if (c.sharpen > 0) {
        if (c.native) {
            const int method = ui::choice(
                "Sharpener", {"RCAS", "NIS", "Adaptive", "Luma Bilateral", "FineSharp"}, std::clamp(c.sharpen_method, 0, 4),
                column(), "Which sharpener runs Sharpen.",
                {"FSR 1's sharpener, the default; the only one that sharpens colour too.",
                 "In the manner of NVIDIA Image Scaling: along edges, clean on diagonals; brightness only.",
                 "Most on edges, held back from halos around text and a HUD; brightness only.",
                 "Fine texture only, strong edges and colours left alone; brightness only.",
                 "Brings up fine detail, then evens out thin lines and text; brightness only."});
            if (method >= 0) c.sharpen_method = method;
        } else if (c.sharpen_method != 0) {
            dim("Not used now: the classic engine sharpens with RCAS (FSR 1's) only. The other sharpeners are the "
                "native engine's (System).");
        }
    }
    if (c.native) {
        if (auto chroma = ui::chroma_toggle(c.chroma)) c.chroma = *chroma;
        const int aa = ui::choice(
            "Anti-Aliasing", {"Off", "FXAA", "SMAA 1x", "Temporal AA", "NVIDIA DLAA"}, int(c.antialiasing), column(),
            "Smooths jagged edges before scaling, even at 1:1. May soften game text.",
            {"Leave edges unchanged.", "FXAA 3.11 Quality at capture resolution.", "SMAA 1x traces edges in three passes.",
             "Estimates motion from captured frames to reduce shimmer. May leave trails on moving edges.",
             "RTX and the DLSS runtime, SDR only. Estimated motion and flat depth can cause trails."});
        if (aa >= 0) c.antialiasing = AntiAliasing(aa);
        if (c.antialiasing == AntiAliasing::Smaa) {
            const int preset = ui::choice(
                "SMAA Quality", {"Low", "Medium", "High", "Ultra"}, c.smaa_quality, column(),
                "Higher presets search farther along edges and can take more GPU time.",
                {"Short edge searches.", "Longer searches and more sensitive edge detection.",
                 "Also handles diagonals and corners. The default.", "Longest searches, including faint edges."});
            if (preset >= 0) c.smaa_quality = preset;
        }
    }
    ui::divider();
    // Supersample (glasir.ini video.scale_to): the scaling makes a size of its
    // own, from which mpv's scaler goes to the screen (Glasir's add-on, for
    // NVIDIA Super Resolution) - down from a larger one. One switch to have
    // it or not; its size only while it is on.
    static constexpr int kLines[] = {1440, 2160, 4320};
    if (c.scale_to) c.supersample_lines = c.scale_to;
    bool supersample = c.scale_to > 0;
    if (ui::toggle("Supersample", &supersample,
                   "Scales to a size larger than the screen first, then down to it: smoother edges for more GPU "
                   "time. Off: scaled to the screen only.")) {
        // The size it had before, or the first one taller than the screen and the capture.
        int lines = c.supersample_lines;
        for (int i = 0; lines <= 0 && i < 3; ++i)
            if (kLines[i] > std::max(screen_h, capture_h) || i == 2) lines = kLines[i];
        c.scale_to = supersample ? lines : 0;
    }
    if (c.scale_to) {
        int at = -1;  // a height from glasir.ini that is none of these: none is lit
        for (int i = 0; i < 3; ++i)
            if (kLines[i] == c.scale_to) at = i;
        const int to = ui::choice("Scale to", {"1440p", "4K", "8K"}, at, column(),
                                  "The size the picture is scaled up to before it goes to the screen.",
                                  {"2560x1440: the lightest; supersamples a 1080p screen.",
                                   "3840x2160: supersamples a 1440p screen.",
                                   "7680x4320: the most GPU time. A scaling makes at most 4x the capture's size."});
        if (to >= 0) c.scale_to = kLines[to];
        if (c.scaling == Settings::Scaling::Mpv)
            dim("Not used now: Lanczos goes straight to the screen. Pick another Scaling.");
        else if (capture_h && capture_h >= c.scale_to)
            dim("Not used now: the capture is as large as this size.");
    }
    return download;
}

// The card and its mode as things are: what Automatic picks, the modes offered
// in this picture mode. Worked out on every frame, whichever page is shown
// (the footer and the scaling notes need it); a mode the card does not offer
// goes back to automatic.
struct Resolved {
    const CaptureDevice *automatic = nullptr;
    const CaptureDevice *device = nullptr;
    bool ten_bit_modes = false;  // the card has a 10-bit mode: Automatic watches the signal in it
    bool ten_bit = false;        // the modes listed are 10-bit (P010)
    bool directshow = false;     // the card chosen works only through DirectShow
    std::vector<ModeItem> modes;
    std::optional<VideoMode> picked;  // what the automatic mode is
};

Resolved resolve(Choice &c, const Found *f) {
    Resolved r;
    if (!f) return r;
    ModeRequest request;
    request.hdr = c.hdr && !c.hdr_auto;
    request.max_auto_height = UINT32(GetSystemMetrics(SM_CYSCREEN));
    r.automatic = choose_device(f->devices, L"", request);
    if (!r.automatic && c.hdr_auto) {
        // A card whose only modes are 10-bit (main.cpp does the same).
        ModeRequest ten_bit = request;
        ten_bit.hdr = true;
        r.automatic = choose_device(f->devices, L"", ten_bit);
    }
    r.device = c.device.empty() ? r.automatic : nullptr;
    for (const auto &d : f->devices)
        if (!c.device.empty() && names_match(d.name, c.device)) r.device = &d;
    if (r.device)
        for (const auto &m : r.device->modes) r.ten_bit_modes = r.ten_bit_modes || (m.supported && m.format == PixelFormat::P010);
    r.ten_bit = c.hdr_auto ? r.ten_bit_modes : c.hdr;
    request.hdr = r.ten_bit;
    for (const auto &n : f->directshow_only) r.directshow = r.directshow || (!c.device.empty() && names_match(n, c.device));
    r.modes = modes_for(r.device, r.ten_bit);
    bool mode_ok = c.width == 0;
    for (const auto &m : r.modes)
        mode_ok = mode_ok || (m.width == c.width && m.height == c.height && std::abs(m.fps - c.fps) < 0.01);
    if (!mode_ok && r.device) c.width = c.height = 0, c.fps = 0;  // not offered here: back to automatic
    request.width = request.height = 0;
    request.fps = 0;
    r.picked = r.device ? choose_mode(r.device->modes, request) : std::nullopt;
    c.shown_height = c.width ? c.height : (r.picked ? r.picked->height : 0);
    return r;
}

struct Screen {
    Choice c;
    const Choice original;
    const Found *found = nullptr;
    bool dlss5_installed = false;  // the classic engine's DLSS 5 (add-ons and runtime)
    bool dlss5_runtime = false;    // the native engine's: nvngx_dlssnr.dll and nvngx_dlss.dll
    bool classic_installed = false;  // mpv and ReShade
    bool dlss5_forced = false;  // glasir.ini: [dlss5] enabled = on (try on any GPU)
    bool vfg_installed = false;  // NVIDIA Video Frame Generation is downloaded
    bool sr_installed = false;   // and NVIDIA's Video Super Resolution (the same download)
    std::string versions;  // "mpv 20261031  ·  ReShade 6.8.0  ·  DLSS 5 10.8.0", "" if none
    bool other_versions_native = false;   // native engine's installed components not at tested versions
    bool other_versions_classic = false;  // classic engine's installed components not at tested versions
    const LauncherExtras *extras = nullptr;
    Release release;  // the newer Glasir, once the update check found one
    BugReport *bug = nullptr;
    int page = PagePlay;
    bool page_changed = true;  // the page is shown from its top
    float tile_h = 0;          // Play's two tiles: the taller one's height last frame
    DisplayHdrState windows_hdr = DisplayHdrState::Unknown;
    LauncherAction action = LauncherAction::Quit;
    bool finished = false;
};

// The screen the native engine opens on: [display] monitor's, or the primary
// when it names none or one not connected. nullptr: the classic engine (its
// window opens where this one is), or no screens listed yet.
const Monitor *picture_monitor(const Screen &s) {
    if (!s.found || !s.c.native) return nullptr;
    const DisplayPick p = pick_display(s.found->monitors, s.found->gpus, s.c.monitor, s.c.gpu);
    return p.monitor < 0 ? nullptr : &s.found->monitors[size_t(p.monitor)];
}

void finish(Screen &s, LauncherAction a) {
    s.action = a;
    s.finished = true;
}

void go(Screen &s, int page) {
    if (s.page == page) return;
    s.page = page;
    s.page_changed = true;
}

// A newer Glasir, once the update check found one.
bool update_available(Screen &s) {
    if (!s.extras || !s.extras->update || s.extras->update->state() != UpdateCheck::State::Available) return false;
    if (s.release.tag.empty()) s.release = s.extras->update->release();
    return true;
}

// DLSS 5 as this PC has it.
struct Dlss5State {
    bool gpu = false;        // an RTX 30, 40 or 50
    bool installed = false;  // the engine's DLSS 5 is downloaded
    bool ready = false;      // it can be switched on
};

Dlss5State dlss5_state(const Screen &s) {
    Dlss5State d;
    d.gpu = s.found && dlss5_gpu(s.found->gpu);
    d.installed = s.c.native ? s.dlss5_runtime : s.dlss5_installed;
    d.ready = d.installed && (d.gpu || s.dlss5_forced);
    return d;
}

// ------------------------------------------------ pieces of the window

// A small line of text in a smaller size.
void small_text(const std::string &text, const ImVec4 &ink) {
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.82f);
    ImGui::PushStyleColor(ImGuiCol_Text, ink);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

// A word or two in gold that does something, underlined under the mouse.
bool link(const char *label) {
    const ImVec2 size = ImGui::CalcTextSize(label), p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(label, size, ImGuiButtonFlags_EnableNav);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList *d = ImGui::GetWindowDrawList();
    const ImU32 ink = ImGui::GetColorU32(hovered ? ui::kGoldBright : ui::kGold);
    d->AddText(p, ink, label);
    if (hovered) d->AddLine(ImVec2(p.x, p.y + size.y), ImVec2(p.x + size.x, p.y + size.y), ink, 1.0f);
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return pressed;
}

// The page's name and what it is for.
void page_header(const char *title, const char *subtitle) {
    ImGui::PushFont(ui::bold_font(), ImGui::GetStyle().FontSizeBase * 1.45f);
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y * 0.6f);
    small_text(subtitle, ui::kTextDim);
}

// A tinted panel across the page with a coloured edge at its left: what asks
// for a decision (an update). Ends with end_banner().
void begin_banner(const char *id, const ImVec4 &colour) {
    const ImGuiStyle &st = ImGui::GetStyle();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(colour.x, colour.y, colour.z, 0.10f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, st.FrameRounding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(st.WindowPadding.x * 0.72f, st.WindowPadding.y * 0.5f));
    ImGui::BeginChild(id, ImVec2(0, 0),
                      ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize |
                          ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}

void end_banner(const ImVec4 &colour) {
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRectFilled(a, ImVec2(a.x + px(3), b.y), ImGui::GetColorU32(colour),
                                              ImGui::GetStyle().FrameRounding, ImDrawFlags_RoundCornersLeft);
}

// A message and its buttons in a line, or the buttons under it where they do not fit.
void banner_line(const std::string &text, const ImVec4 &ink, float buttons_w) {
    const float room = ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, ink);
    if (ImGui::CalcTextSize(text.c_str()).x + buttons_w <= room) {
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopStyleColor();
        ImGui::SameLine(room + ImGui::GetStyle().WindowPadding.x - buttons_w + ImGui::GetStyle().ItemSpacing.x);
    } else {
        ImGui::TextWrapped("%s", text.c_str());
        ImGui::PopStyleColor();
    }
}

float small_buttons_width(std::initializer_list<const char *> labels) {
    const ImGuiStyle &st = ImGui::GetStyle();
    float w = 0;
    for (const char *l : labels) w += ImGui::CalcTextSize(l).x + st.FramePadding.x * 2 + st.ItemSpacing.x;
    return w;
}

bool other_versions(const Screen &s) { return s.c.native ? s.other_versions_native : s.other_versions_classic; }

// What asks for a decision stays in sight, at the top of every page: other
// versions installed, a newer Glasir.
void banners(Screen &s) {
    if (!s.versions.empty() && other_versions(s)) {
        begin_banner("other-versions", ui::kGold);
        banner_line("This Glasir was tested with other versions of the programs it runs on.", ui::kText,
                    small_buttons_width({"Update"}));
        if (ImGui::SmallButton("Update")) finish(s, LauncherAction::Setup);
        end_banner(ui::kGold);
    }
    if (update_available(s)) {
        begin_banner("update", ui::kGold);
        const bool page = !s.release.page.empty();
        banner_line("Glasir " + narrow(version_text(s.release.version)) + " is out.", ui::kGold,
                    page ? small_buttons_width({"Update Glasir", "What's new"}) : small_buttons_width({"Update Glasir"}));
        if (ImGui::SmallButton("Update Glasir")) finish(s, LauncherAction::SelfUpdate);
        if (page) {
            ImGui::SameLine();
            if (ImGui::SmallButton("What's new"))
                ShellExecuteW(nullptr, L"open", s.release.page.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        end_banner(ui::kGold);
    }
}

// A panel of a fixed size, for tiles side by side (end_tile: the height its
// contents needed).
void begin_tile(const char *id, float width, float height) {
    const ImGuiStyle &st = ImGui::GetStyle();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::kCard);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, st.FrameRounding * 1.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(st.WindowPadding.x * 0.72f, st.WindowPadding.y * 0.7f));
    ImGui::BeginChild(id, ImVec2(width, height), ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}

float end_tile() {
    const ImGuiStyle &st = ImGui::GetStyle();
    const float need = ImGui::GetCursorPosY() - st.ItemSpacing.y + st.WindowPadding.y;
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    return need;
}

// The rail's small pictures, drawn: Play's triangle, Graphics' spark, a screen, a gear.
void nav_icon(int page, ImVec2 c, float r, ImU32 ink) {
    ImDrawList *d = ImGui::GetWindowDrawList();
    const float t = std::max(1.5f, r * 0.17f);
    switch (page) {
    case PagePlay:
        d->AddTriangleFilled(ImVec2(c.x - r * 0.55f, c.y - r * 0.8f), ImVec2(c.x - r * 0.55f, c.y + r * 0.8f),
                             ImVec2(c.x + r * 0.85f, c.y), ink);
        break;
    case PageGraphics:
        for (int k = 0; k < 8; ++k) {
            const float a = k * 0.785398f - 1.570796f, rad = k % 2 == 0 ? r : r * 0.32f;
            d->PathLineTo(ImVec2(c.x + std::cos(a) * rad, c.y + std::sin(a) * rad));
        }
        d->PathFillConcave(ink);
        break;
    case PageDisplay:
        d->AddRect(ImVec2(c.x - r, c.y - r * 0.78f), ImVec2(c.x + r, c.y + r * 0.42f), ink, r * 0.18f, 0, t);
        d->AddLine(ImVec2(c.x, c.y + r * 0.42f), ImVec2(c.x, c.y + r * 0.8f), ink, t);
        d->AddLine(ImVec2(c.x - r * 0.5f, c.y + r * 0.86f), ImVec2(c.x + r * 0.5f, c.y + r * 0.86f), ink, t);
        break;
    default:
        d->AddCircle(c, r * 0.56f, ink, 24, t);
        for (int k = 0; k < 8; ++k) {
            const float a = k * 0.785398f;
            d->AddLine(ImVec2(c.x + std::cos(a) * r * 0.62f, c.y + std::sin(a) * r * 0.62f),
                       ImVec2(c.x + std::cos(a) * r * 0.98f, c.y + std::sin(a) * r * 0.98f), ink, t * 1.5f);
        }
        d->AddCircleFilled(c, r * 0.2f, ink, 12);
        break;
    }
}

// One of the rail's pages: its picture and name, a gold bar at its left while chosen. True when clicked.
bool nav_item(int page, const char *label, bool chosen, const char *tip) {
    const ImGuiStyle &st = ImGui::GetStyle();
    const float h = std::round(ImGui::GetFrameHeight() * 1.3f), w = ImGui::GetContentRegionAvail().x;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(page);
    const bool pressed = ImGui::InvisibleButton("##nav", ImVec2(w, h), ImGuiButtonFlags_EnableNav);
    ImGui::PopID();
    ui::tooltip(tip);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList *d = ImGui::GetWindowDrawList();
    if (chosen || hovered)
        d->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ImGui::GetColorU32(ImVec4(1, 1, 1, chosen ? 0.075f : 0.04f)),
                         st.FrameRounding);
    if (chosen)
        d->AddRectFilled(ImVec2(p.x, p.y + h * 0.24f), ImVec2(p.x + px(3), p.y + h * 0.76f), ImGui::GetColorU32(ui::kGold),
                         px(2));
    const float r = std::round(ImGui::GetFontSize() * 0.38f);
    const ImVec4 ink = chosen ? ui::kText : hovered ? ImVec4(ui::kText.x, ui::kText.y, ui::kText.z, 0.88f) : ui::kTextDim;
    nav_icon(page, ImVec2(p.x + px(12) + r, p.y + h * 0.5f), r,
             ImGui::GetColorU32(chosen ? ui::kGold : ink));
    const float tx = p.x + px(12) + 2 * r + px(10);
    const ImVec2 ts = ImGui::CalcTextSize(label);
    d->AddText(ImVec2(tx, std::floor(p.y + (h - ts.y) * 0.5f)), ImGui::GetColorU32(ink), label);
    return pressed;
}

// A rounded line of state at the foot of the rail: a dot (colour, unless
// none), its text cut to the line.
void pill(const char *id, const std::string &text, const ImVec4 &ink, const ImVec4 *dot, const char *tip) {
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.8f);
    const float w = ImGui::GetContentRegionAvail().x, h = std::round(ImGui::GetFontSize() * 1.9f);
    const float pad = std::round(ImGui::GetFontSize() * 0.75f), r = std::round(ImGui::GetFontSize() * 0.22f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(w, h));
    if (tip) ui::tooltip(tip);
    ImDrawList *d = ImGui::GetWindowDrawList();
    d->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ImGui::GetColorU32(ImVec4(1, 1, 1, 0.05f)), h * 0.5f);
    float x = p.x + pad;
    if (dot) {
        d->AddCircleFilled(ImVec2(x + r, p.y + h * 0.5f), r, ImGui::GetColorU32(*dot), 12);
        x += 2 * r + px(7);
    }
    const std::string shown = fit(text, p.x + w - pad - x);
    const ImVec2 ts = ImGui::CalcTextSize(shown.c_str());
    d->AddText(ImVec2(x, std::floor(p.y + (h - ts.y) * 0.5f)), ImGui::GetColorU32(ink), shown.c_str());
    ImGui::PopFont();
}

// ------------------------------------------------ the rail

const char *const kPageNames[PageCount] = {"Play", "Graphics", "Display & Sound", "System"};
const char *const kPageTips[PageCount] = {
    "The capture card, and what runs on its picture for this session.",
    "DLSS 5, frame generation, scaling and sharpening.",
    "How the window is shown, HDR's helpers, and the sound.",
    "The engine, starting, the downloads and a bug report.",
};

void draw_rail(Screen &s) {
    const ImGuiStyle &st = ImGui::GetStyle();
    // The name in gold, the version beside it.
    const float y0 = ImGui::GetCursorPosY();
    ImGui::PushFont(ui::bold_font(), st.FontSizeBase * 1.6f);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::kGold);
    ImGui::TextUnformatted("Glasir");
    const float name_h = ImGui::GetItemRectSize().y;
    ImGui::PopStyleColor();
    ImGui::PopFont();
    ImGui::SameLine(0, px(8));
    const float badge_h = ImGui::GetFrameHeight() * 0.82f;
    ImGui::SetCursorPosY(y0 + std::round((name_h - badge_h) * 0.5f) + px(2));
    ui::badge(GLASIR_VERSION, ui::kTextDim);
    ImGui::SetCursorPosY(y0 + name_h + px(2));
    // A short gold bar and what Glasir is for.
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::PushFont(nullptr, st.FontSizeBase * 0.78f);
        const float th = ImGui::GetFontSize();
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x + px(1), p.y + th * 0.5f - px(1)),
                                                  ImVec2(p.x + px(17), p.y + th * 0.5f + px(1)),
                                                  ImGui::GetColorU32(ui::kGold), px(1));
        ImGui::SetCursorScreenPos(ImVec2(p.x + px(24), p.y));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::kTextDim);
        ImGui::TextUnformatted("CONSOLE CAPTURE");
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }
    ImGui::Dummy(ImVec2(0, px(14)));

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(st.ItemSpacing.x, px(4)));
    for (int i = 0; i < PageCount; ++i)
        if (nav_item(i, kPageNames[i], s.page == i, kPageTips[i])) go(s, i);
    ImGui::PopStyleVar();

    // What the PC has, at the rail's foot.
    const Found *f = s.found;
    ImGui::PushFont(nullptr, st.FontSizeBase * 0.8f);
    const float pill_h = std::round(ImGui::GetFontSize() * 1.9f);
    ImGui::PopFont();
    const float gap = px(6);
    const float pills = 3 * pill_h + 2 * gap;
    const float at = ImGui::GetWindowHeight() - px(18) - pills;  // the rail's padding (draw())
    if (at > ImGui::GetCursorPosY()) ImGui::SetCursorPosY(at);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(st.ItemSpacing.x, gap));
    {
        const bool known = f && f->gpu.found;
        const std::string gpu = !f ? "Finding the GPU..." : known ? gpu_short(f->gpu.name) : "GPU not found";
        const bool rtx = f && dlss5_gpu(f->gpu);
        const std::string tip = known ? narrow(f->gpu.name) + (rtx ? "\nRuns DLSS 5." : "\nDLSS 5 needs an NVIDIA RTX 30, 40 or 50 series GPU.")
                                      : std::string("The GPU the display is on.");
        const ImVec4 green = kGood, grey = ui::kTextDim;
        pill("##gpu", gpu, known ? ui::kText : ui::kTextDim, known ? (rtx ? &green : &grey) : nullptr, tip.c_str());
    }
    {
        const char *text = "Windows HDR: unknown";
        ImVec4 dot = ui::kTextDim;
        switch (s.windows_hdr) {
        case DisplayHdrState::On: text = "Windows HDR on", dot = kGood; break;
        case DisplayHdrState::Off: text = "Windows HDR off", dot = ui::kGold; break;
        case DisplayHdrState::Unsupported: text = "SDR display"; break;
        default: break;
        }
        pill("##hdr", text, ui::kText, &dot,
             "Windows' Use HDR for this display (Display settings). An HDR picture needs it on.");
    }
    {
        const ImVec4 dot = s.c.native ? ui::kGold : ui::kTextDim;
        pill("##engine", s.c.native ? "Native D3D12" : "Classic (mpv)", ui::kText, &dot,
             "What shows the picture (System, Engine).");
    }
    ImGui::PopStyleVar();
}

// ------------------------------------------------ the pages

void capture_card(Screen &s, const Resolved &r) {
    Choice &c = s.c;
    const Found *f = s.found;
    ui::section("CAPTURE CARD");
    ui::begin_card("capture");
    if (!f) {
        dim("Looking for capture cards...");
        ui::end_card();
        return;
    }
    row("Card");
    const std::string auto_label =
        r.automatic ? "Automatic (" + utf8(r.automatic->name) + ")" : std::string("Automatic (none found yet)");
    const std::string current = c.device.empty() ? auto_label : utf8(c.device) + (r.directshow ? "  (DirectShow)" : "");
    if (ui::begin_combo("##card", current.c_str())) {
        if (ImGui::Selectable(auto_label.c_str(), c.device.empty())) c.device.clear();
        // Items are told apart by their place, not their text: two cards
        // can share a name, and ImGui warns about matching IDs.
        int id = 0;
        for (const auto &d : f->devices) {
            ImGui::PushID(id++);
            if (ImGui::Selectable(utf8(d.name).c_str(), names_match(d.name, c.device))) c.device = d.name;
            ImGui::PopID();
        }
        for (const auto &n : f->directshow_only) {
            ImGui::PushID(id++);
            if (ImGui::Selectable((utf8(n) + "  (DirectShow)").c_str(), names_match(n, c.device))) c.device = n;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (r.directshow) dim("This card works only through DirectShow: no dedup, so no frame generation.");
    if (f->devices.empty() && f->directshow_only.empty()) dim("No capture card found. Plug it in and start Glasir again.");

    const int picture = ui::choice(
        "Picture", {"Automatic", "SDR", "HDR"}, c.hdr_auto ? 0 : c.hdr ? 2 : 1, column(),
        "Whether the console's picture is shown as SDR or HDR.",
        {"SDR or HDR as the console sends it: told from the picture in the card's 10-bit modes, and followed while "
         "you play.",
         "Always SDR; also offers the card's 8-bit modes, often larger or faster.",
         "Only the card's HDR (10-bit) modes, the screen kept in HDR. RTX GPUs can turn SDR into HDR (Graphics)."});
    if (picture == 0) c.hdr_auto = true;
    else if (picture > 0) c.hdr_auto = false, c.hdr = picture == 2;
    if (c.hdr_auto && r.device && !r.ten_bit_modes) dim("This card has no 10-bit mode: SDR.");
    if (!c.hdr_auto && c.hdr && s.windows_hdr == DisplayHdrState::Off) {
        // In a line with its button where it fits.
        const char *text = "Windows HDR is off on this display.";
        const float button_w = small_buttons_width({"Display settings"});
        if (ImGui::CalcTextSize(text).x + button_w <= ImGui::GetContentRegionAvail().x) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(ui::kGold, "%s", text);
            ImGui::SameLine();
        } else {
            ui::warn(text);
        }
        if (ImGui::SmallButton("Display settings"))
            ShellExecuteW(nullptr, L"open", L"ms-settings:display", nullptr, nullptr, SW_SHOWNORMAL);
        ui::tooltip("Turn on Use HDR in Windows Display settings: an HDR picture needs it.");
    }

    const std::string auto_mode = r.picked ? "Automatic (" + mode_text(r.picked->width, r.picked->height, r.picked->fps) + ")"
                                           : std::string("Automatic");
    row("Mode");
    const std::string mode_label = c.width ? mode_text(c.width, c.height, c.fps) : auto_mode;
    if (ui::begin_combo("##mode", mode_label.c_str())) {
        const bool auto_hdr = !r.ten_bit && r.picked && has_hdr(r.device, r.picked->width, r.picked->height, r.picked->fps);
        if (mode_item(auto_mode, c.width == 0, auto_hdr)) c.width = c.height = 0, c.fps = 0;
        int id = 0;
        for (const auto &m : r.modes) {
            const bool on = m.width == c.width && m.height == c.height && std::abs(m.fps - c.fps) < 0.01;
            ImGui::PushID(id++);
            if (mode_item(mode_text(m.width, m.height, m.fps), on, !r.ten_bit && has_hdr(r.device, m.width, m.height, m.fps))) {
                c.width = m.width;
                c.height = m.height;
                c.fps = m.fps;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (r.device && r.modes.empty())
        dim(r.ten_bit ? "This card has no HDR mode Glasir can read."
                      : "This card has no mode Glasir can read; mpv opens it through DirectShow.");
    ui::end_card();
}

// DLSS 5's switch and what keeps it off. Its effective state (on and possible).
bool dlss5_controls(Screen &s, const char *label) {
    Choice &c = s.c;
    const Found *f = s.found;
    const Dlss5State d = dlss5_state(s);
    if (!d.ready) ImGui::BeginDisabled();
    bool dlss5 = c.dlss5 && d.ready;
    if (ui::toggle(label, &dlss5,
                   "NVIDIA's neural rendering on the picture (RTX 30, 40 or 50 series). Its look is set while "
                   "playing."))
        c.dlss5 = dlss5;
    if (!d.ready) ImGui::EndDisabled();
    if (f && !d.gpu && !s.dlss5_forced)
        dim("Needs an NVIDIA RTX 30, 40 or 50 series GPU" +
            (f->gpu.found ? " (this PC: " + utf8(f->gpu.name) + ")." : std::string(".")));
    else if (f && !d.installed) {
        dim("Not downloaded yet (about 250 MB).");
        if (ImGui::Button("Download DLSS 5")) finish(s, LauncherAction::Setup);
    }
    return c.dlss5 && d.ready;
}

const char *const kFramegenTip =
    "Draws frames between the game's for smoother motion, where the display can show them. The game reacts no "
    "faster.";
const char *const kRateTip =
    "Frames shown for each of the game's. Where the display or GPU cannot keep up, the highest steady rate is shown "
    "(the menu, Tab, says when).";
// Rate's choices, each on its own (no "not recommended" here: the owner had it taken out of these tooltips).
const std::initializer_list<const char *> kRateTips = {
    "Two frames for each of the game's: 30 fps looks like 60, 60 like 120.",
    "Three frames for each of the game's: 30 fps looks like 90.",
    "Four frames for each of the game's: 30 fps looks like 120.",
};

void page_play(Screen &s, const Resolved &r) {
    Choice &c = s.c;
    page_header("Play", "Pick the capture card and what runs on its picture, then press Play.");
    banners(s);
    capture_card(s, r);

    ui::section("QUICK ENHANCEMENTS");
    const float gap = ImGui::GetStyle().ItemSpacing.x * 1.2f;
    const float tile_w = std::floor((ImGui::GetContentRegionAvail().x - gap) * 0.5f);
    const float tile_h = std::max(s.tile_h, ImGui::GetFrameHeight() * 2.5f);
    float need = 0;
    begin_tile("dlss5-tile", tile_w, tile_h);
    dlss5_controls(s, "DLSS 5");
    if (dlss5_state(s).ready) small_text("Neural rendering on the picture.", ui::kTextDim);
    need = std::max(need, end_tile());
    ImGui::SameLine(0, gap);
    begin_tile("framegen-tile", tile_w, tile_h);
    ui::toggle("Frame generation", &c.framegen, kFramegenTip);
    if (c.framegen) {
        const int rate = ui::segmented("rate", {"2x", "3x", "4x"}, c.multiplier - 2, 0, kRateTip, kRateTips);
        if (rate >= 0) c.multiplier = rate + 2;
    } else {
        small_text("Off: the game's own frames only.", ui::kTextDim);
    }
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.82f);
    if (link("More in Graphics")) go(s, PageGraphics);
    ImGui::PopFont();
    need = std::max(need, end_tile());
    s.tile_h = need;
}

void page_graphics(Screen &s) {
    Choice &c = s.c;
    const Found *f = s.found;
    page_header("Graphics", "DLSS 5, frame generation, and how the picture is scaled and sharpened.");
    banners(s);

    ui::section("DLSS 5");
    ui::begin_card("dlss5");
    const bool dlss5 = dlss5_controls(s, "DLSS 5 neural rendering");
    if (dlss5_state(s).ready)
        dim(c.native ? "Its Image and Look settings are in the menu while playing (Tab)."
                     : "Its settings are on ReShade's Home page while playing.");
    ui::end_card();

    ui::section("FRAME GENERATION");
    ui::begin_card("framegen");
    ui::toggle("Frame generation", &c.framegen, kFramegenTip);
    if (c.framegen) {
        const int rate = ui::choice("Rate", {"2x", "3x", "4x"}, c.multiplier - 2, column(), kRateTip, kRateTips);
        if (rate >= 0) c.multiplier = rate + 2;
        // NVIDIA's frame generation in place of Glasir's own, where the GPU runs it.
        const bool nvidia_gpu = f && vfg_gpu(f->gpu);
        if (nvidia_gpu) {
            const int by = ui::choice("Made by", {"Glasir", "NVIDIA"}, c.nvidia ? 1 : 0, column(),
                                      "Whose frame generation makes the frames.",
                                      {"Glasir's own frame generation, on any GPU.",
                                       "NVIDIA Video Frame Generation (RTX 40 or 50 series): a separate download under "
                                       "NVIDIA's licences. Glasir's own steps in where it cannot run."});
            if (by >= 0) c.nvidia = by == 1;
        }
        if (nvidia_gpu && c.nvidia && !s.vfg_installed) {
            dim("NVIDIA Video Frame Generation is not downloaded yet (about 440 MB). Until it is, Glasir's own makes "
                "the frames.");
            if (ImGui::Button("Download it")) finish(s, LauncherAction::SetupVfg);
        } else if (nvidia_gpu && c.nvidia) {
            ImGui::PushID("nvidia");
            const int q = ui::choice("Quality", {"Low", "Medium", "High", "Auto"}, c.nvidia_quality, column(),
                                     "NVIDIA's model: a larger one is cleaner, and takes more GPU time and delay.",
                                     {"The smallest model: the least GPU time and delay.",
                                      "A middle model: the most even frames with DLSS 5 on.",
                                      "The largest model: for 30 fps games with DLSS 5 off.",
                                      "Picks the largest model that keeps up, and again when the load changes."});
            ImGui::PopID();
            if (q >= 0) c.nvidia_quality = q;
            if (c.nvidia_quality == 2 && dlss5) dim("With DLSS 5 on, Medium gives more even frames.");
        } else {
            const int q = ui::choice("Quality", {"High", "Fast"}, c.fast ? 1 : 0, column(),
                                     "How Glasir's frame generation spends GPU time.",
                                     {"The cleanest frames.", "About half the GPU time, a little less clean."});
            if (q >= 0) c.fast = q == 1;
        }
    }
    ui::end_card();

    ui::section("SCALING AND SHARPENING");
    ui::begin_card("scaling");
    if (scaling_rows(c, f, s.sr_installed))
        finish(s, LauncherAction::SetupVfg);  // one package: frame generation and super resolution
    ui::end_card();

    // NVIDIA's helpers, where the GPU has them.
    const bool reflex = f && f->gpu.vendor == kVendorNvidia;
    const bool rtx_hdr = !c.hdr_auto && c.hdr && f && std::wstring(vsr_kind(f->gpu)) == L"nvidia";
    if (reflex || rtx_hdr) {
        ui::section("LATENCY AND HDR");
        ui::begin_card("latency");
        // NVIDIA Reflex, which the frame generation asks the driver for.
        if (reflex) {
            const int latency = ui::choice(
                "NVIDIA Reflex", {"Off", "On", "Boost"}, c.low_latency, column(),
                "NVIDIA's low latency mode. It helps most with frame generation on a GPU with time to spare.",
                {"No low latency mode.",
                 "Frames reach the screen a few milliseconds sooner and more evenly.",
                 "As On, and keeps the GPU at full clock speed: more power and heat."});
            if (latency >= 0) c.low_latency = latency;
        }
        // NVIDIA RTX Video HDR, in the GPU's video processor (as its super resolution).
        if (rtx_hdr)
            ui::toggle("RTX HDR for SDR", &c.rtx_hdr,
                       "When the console sends SDR, NVIDIA RTX Video HDR turns it into HDR (needs Windows HDR on). "
                       "Off: everything is shown as HDR.");
        ui::end_card();
    }
}

void page_display(Screen &s) {
    Choice &c = s.c;
    const Found *f = s.found;
    page_header("Display & Sound", "How the picture's window is shown, and the card's sound.");
    banners(s);

    ui::section("DISPLAY");
    ui::begin_card("display");
    const int shown = ui::choice("Show as", {"Full screen", "Borderless", "Window"}, c.fullscreen ? 0 : c.borderless ? 1 : 2,
                                 column(), "How the picture's window is shown.",
                                 {c.native ? "The screen is Glasir's alone."
                                           : "mpv's own full screen, as f or a double-click switches it.",
                                  "A window without a frame that fills the screen.",
                                  "An ordinary window with a frame, to move and size."});
    if (shown == 0) c.borderless = c.fullscreen = true;
    else if (shown == 1) c.borderless = true, c.fullscreen = false;
    else if (shown == 2) c.borderless = c.fullscreen = false;
    // [display] monitor: the native engine's screen, where there is a choice.
    if (c.native && f && f->monitors.size() > 1) {
        const auto labels = monitor_labels(f->monitors);
        const DisplayPick pick = pick_display(f->monitors, f->gpus, c.monitor, c.gpu);
        std::string primary = "Primary screen";
        for (size_t i = 0; i < f->monitors.size(); ++i)
            if (f->monitors[i].primary) primary += " (" + utf8(labels[i]) + ")";
        row("Screen");
        const std::string current = is_primary_monitor(c.monitor) || pick.monitor_missing
                                        ? primary
                                        : monitor_summary(f->monitors[size_t(pick.monitor)], labels[size_t(pick.monitor)]);
        if (ui::begin_combo("##monitor", current.c_str())) {
            const bool on_primary = is_primary_monitor(c.monitor) || pick.monitor_missing;
            if (ImGui::Selectable(primary.c_str(), on_primary)) c.monitor = L"primary";
            for (size_t i = 0; i < f->monitors.size(); ++i) {
                ImGui::PushID(int(i));
                const bool on = !on_primary && int(i) == pick.monitor;
                if (ImGui::Selectable(monitor_summary(f->monitors[i], labels[i]).c_str(), on)) c.monitor = labels[i];
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ui::tooltip("The screen the picture opens on. VRR: the range the screen's own data gives.");
        if (pick.monitor_missing) dim("Not connected now: the primary screen is used.");
    }
    // The native engine draws the bars itself and keeps the whole screen (independent flip): not needed there.
    if (c.borderless && !c.fullscreen && !c.native)
        ui::toggle("Skip the black bars", &c.skip_bars,
                   "For 16:9 on an ultrawide: DLSS 5 and frame generation work on the picture only. On some PCs this "
                   "costs G-SYNC and full frame generation (the menu, Tab, says when).");
    ui::toggle("Status HUD (F7)", &c.hud, "A small strip in the top-left corner: SDR/HDR, fps, G-SYNC.");
    ui::end_card();

    ui::section("SOUND");
    ui::begin_card("sound");
    ui::toggle("Play the card's sound", &c.audio);
    if (c.audio && f) {
        row("Input");
        const std::string own = "The card's own (automatic)";
        const std::string current = c.audio_device.empty() ? own : utf8(c.audio_device);
        if (ui::begin_combo("##audio", current.c_str())) {
            if (ImGui::Selectable(own.c_str(), c.audio_device.empty())) c.audio_device.clear();
            int id = 0;
            for (const auto &a : f->audio) {
                ImGui::PushID(id++);
                if (ImGui::Selectable(utf8(a.name).c_str(), a.name == c.audio_device)) c.audio_device = a.name;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
    if (c.audio) {
        ui::toggle("Follow frame generation", &c.audio_auto_delay,
                   "Adds frame generation's delay to the audio delay while it runs. Set the audio delay with frame "
                   "generation off.");
        if (c.audio_auto_delay && !c.framegen) dim("Not used now: frame generation is off.");
    }
    ui::end_card();
}

void page_system(Screen &s) {
    Choice &c = s.c;
    page_header("System", "The engine, starting Glasir, the downloads and bug reports.");
    banners(s);

    // What shows the picture: Glasir's own engine, or mpv with ReShade (Glasir up to 0.4).
    ui::section("ENGINE");
    ui::begin_card("engine");
    const int engine = ui::segmented(
        "engine", {"Native (Direct3D 12)", "Classic (mpv)"}, c.native ? 0 : 1, 0, "What shows the picture.",
        {"Glasir shows the picture itself and keeps G-SYNC on with VSR and RTX HDR. Needs no other program.",
         "mpv with ReShade's add-ons, as Glasir up to 0.4: ArtCNN, Anime4K and DirectShow-only cards."});
    if (engine >= 0) c.native = engine == 0;
    dim(c.native ? "Glasir shows the picture itself and keeps G-SYNC on. Needs no other program."
                 : "mpv with ReShade's add-ons, as Glasir up to 0.4: ArtCNN, Anime4K and DirectShow-only cards.");
    if (!c.native && !s.classic_installed) dim("mpv and ReShade are downloaded when you press Play.");
    // [display] gpu: the native engine's GPU, where there is a choice.
    const Found *f = s.found;
    if (c.native && f && f->gpus.size() > 1) {
        const auto labels = gpu_labels(f->gpus);
        const DisplayPick pick = pick_display(f->monitors, f->gpus, c.monitor, c.gpu);
        const std::string automatic =
            "The screen's GPU" + (pick.gpu.found && !pick.gpu_named ? " (" + gpu_short(pick.gpu.name) + ")" : std::string());
        row("GPU");
        std::string current = automatic;
        if (pick.gpu_named)
            for (size_t i = 0; i < f->gpus.size(); ++i)
                if (memcmp(&f->gpus[i].luid, &pick.gpu.luid, sizeof(LUID)) == 0) current = utf8(labels[i]);
        if (ui::begin_combo("##gpu", current.c_str())) {
            if (ImGui::Selectable(automatic.c_str(), !pick.gpu_named)) c.gpu = L"auto";
            for (size_t i = 0; i < f->gpus.size(); ++i) {
                ImGui::PushID(int(i));
                const bool on = pick.gpu_named && memcmp(&f->gpus[i].luid, &pick.gpu.luid, sizeof(LUID)) == 0;
                if (ImGui::Selectable(utf8(labels[i]).c_str(), on)) c.gpu = labels[i];
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ui::tooltip("The GPU that draws the picture, DLSS 5 and frame generation. Another GPU than the screen's "
                    "copies every frame across to it.");
        if (pick.gpu_missing) dim("Not found now: the screen's GPU is used.");
    }
    ui::end_card();

    ui::section("STARTUP");
    ui::begin_card("startup");
    ui::toggle("Open this window when Glasir starts", &c.show);
    if (!c.show) dim("Glasir then plays at once. Hold Shift while starting it to see this window.");
    ui::end_card();

    ui::section("INSTALLED COMPONENTS");
    ui::begin_card("components");
    dim(s.versions.empty() ? std::string("Nothing downloaded yet.") : s.versions);
    const bool other = other_versions(s);
    if (!s.versions.empty() && other)
        ui::warn("This Glasir was tested with other versions of the programs it runs on.");
    if (ImGui::SmallButton(s.versions.empty() ? "Download components"
                           : other            ? "Update components"
                                              : "Download again"))
        finish(s, LauncherAction::Setup);
    if (update_available(s)) {
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, ui::kGold);
        ImGui::TextUnformatted(("Glasir " + narrow(version_text(s.release.version)) + " is out.").c_str());
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::SmallButton("Update Glasir")) finish(s, LauncherAction::SelfUpdate);
        if (!s.release.page.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("What's new"))
                ShellExecuteW(nullptr, L"open", s.release.page.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
    ui::end_card();

    if (s.extras && s.extras->bug_report && s.bug) {
        ui::section("DIAGNOSTICS");
        ui::begin_card("diagnostics");
        const int state = s.bug->state.load();
        if (state == BugReport::Saving) {
            ImGui::AlignTextToFramePadding();
            dim("Saving a bug report...");
        } else {
            if (ImGui::SmallButton("Save a bug report")) s.bug->start(s.extras->bug_report);
            if (state == BugReport::Saved)
                dim("Saved in \"Bug reports\" (logs, settings and the PC; no user name).");
            else if (state == BugReport::Failed)
                dim("Could not save it: " + narrow(s.bug->error));
            else
                dim("F9 while playing adds pictures of the frames on screen.");
        }
        ui::end_card();
    }
}

// ------------------------------------------------ the bar along the bottom

// What Play will run, in a line.
std::string launch_summary(const Screen &s, const Resolved &r, ImVec4 &ink) {
    const Choice &c = s.c;
    const Found *f = s.found;
    ink = ui::kText;
    if (!f) {
        ink = ui::kTextDim;
        return "Looking for capture cards...";
    }
    if (f->devices.empty() && f->directshow_only.empty()) {
        ink = ui::kAlert;
        return "No capture card found";
    }
    const std::string sep = "  \xC2\xB7  ";
    std::string line;
    if (!c.device.empty()) line = utf8(c.device);
    else if (r.automatic) line = utf8(r.automatic->name);
    else {
        ink = ui::kGold;
        line = "No card picked";
    }
    const auto mode = [](UINT32 w, UINT32 h, double fps) { return std::format("{}x{} {} fps", w, h, fps_text(fps)); };
    if (c.width) line += sep + mode(c.width, c.height, c.fps);
    else if (r.picked) line += sep + mode(r.picked->width, r.picked->height, r.picked->fps);
    line += sep + (c.hdr_auto ? (r.ten_bit_modes ? "SDR/HDR auto" : "SDR") : c.hdr ? "HDR" : "SDR");
    line += sep + (c.native ? "Native D3D12" : "Classic");
    return line;
}

void draw_footer(Screen &s, const Resolved &r) {
    const ImGuiStyle &st = ImGui::GetStyle();
    const ImVec2 size = ImGui::GetWindowSize();
    const float pad = px(20);
    const float button_h = std::round(ImGui::GetFrameHeight() * 1.25f);
    const float button_w = std::max(px(140), std::round(ImGui::GetFontSize() * 7.8f));
    const float room = size.x - pad * 3 - button_w;

    // Left: what will run, and a hint under it.
    ImVec4 ink;
    const std::string summary = launch_summary(s, r, ink);
    const float line = ImGui::GetFontSize();
    ImGui::PushFont(nullptr, st.FontSizeBase * 0.8f);
    const float hint_h = ImGui::GetFontSize();
    ImGui::PopFont();
    const float block = line + px(3) + hint_h;
    const float y = std::round((size.y - block) * 0.5f);
    ImGui::SetCursorPos(ImVec2(pad, y));
    ImGui::PushStyleColor(ImGuiCol_Text, ink);
    ImGui::TextUnformatted(fit(summary, room).c_str());
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && ImGui::CalcTextSize(summary.c_str()).x > room)
        ui::tooltip(summary.c_str());
    ImGui::SetCursorPos(ImVec2(pad, y + line + px(3)));
    ImGui::PushFont(nullptr, st.FontSizeBase * 0.8f);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::kTextDim);
    ImGui::TextUnformatted(fit(!s.c.native && !s.classic_installed
                                   ? "mpv and ReShade are downloaded on Play  \xC2\xB7  Tab opens the menu while playing"
                                   : "Enter plays  \xC2\xB7  Tab opens the menu while playing",
                               room)
                               .c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();

    // Right: Play.
    ImGui::SetCursorPos(ImVec2(size.x - pad - button_w, std::round((size.y - button_h) * 0.5f)));
    ImGui::PushStyleColor(ImGuiCol_Button, ui::kGold);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::kGoldBright);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.75f, 0.58f, 0.18f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ui::kOnGold);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, st.FrameRounding * 1.25f);
    ImGui::PushFont(ui::bold_font(), st.FontSizeBase * 1.1f);
    if (ImGui::Button("Play", ImVec2(button_w, button_h))) finish(s, LauncherAction::Play);
    ImGui::PopFont();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
}

// ------------------------------------------------ the whole window

void draw(Screen &s) {
    const ImGuiIO &io = ImGui::GetIO();
    // Enter plays, unless a list is open, something is being typed, or the
    // keyboard's ring is on an item (Enter is then that item's).
    const bool enter = (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) &&
                       !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) &&
                       !ImGui::IsAnyItemActive() && !io.NavVisible;

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kPane);
    ImGui::Begin("launcher", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    Choice &c = s.c;
    const Resolved r = resolve(c, s.found);
    keep_scaling_possible(c, s.found);

    const ImVec2 size = io.DisplaySize;
    const float rail_w = px(185), footer_h = px(64);
    const float body_h = std::max(1.0f, size.y - footer_h);
    const ImU32 hairline = ImGui::GetColorU32(kHairline);
    constexpr ImGuiWindowFlags fixed = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

    // The rail.
    ImGui::SetCursorPos(ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kRail);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(12), px(18)));
    ImGui::BeginChild("rail", ImVec2(rail_w, body_h), ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened,
                      fixed);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    {
        const ImVec2 p = ImGui::GetWindowPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x + rail_w - 0.5f, p.y), ImVec2(p.x + rail_w - 0.5f, p.y + body_h),
                                            hairline, 1.0f);
    }
    draw_rail(s);
    ImGui::EndChild();

    // The page, scrolled where it is longer than the window.
    ImGui::SetCursorPos(ImVec2(rail_w, 0));
    if (s.page_changed) ImGui::SetNextWindowScroll(ImVec2(0, 0));
    s.page_changed = false;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kPane);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(24), px(20)));
    ImGui::BeginChild("page", ImVec2(size.x - rail_w, body_h),
                      ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    switch (s.page) {
    case PageGraphics: page_graphics(s); break;
    case PageDisplay: page_display(s); break;
    case PageSystem: page_system(s); break;
    default: page_play(s, r); break;
    }
    ImGui::Dummy(ImVec2(0, px(2)));
    ImGui::EndChild();

    // The bar with Play.
    ImGui::SetCursorPos(ImVec2(0, body_h));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kFooter);
    ImGui::BeginChild("footer", ImVec2(size.x, footer_h), ImGuiChildFlags_NavFlattened, fixed);
    ImGui::PopStyleColor();
    {
        const ImVec2 p = ImGui::GetWindowPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y + 0.5f), ImVec2(p.x + size.x, p.y + 0.5f), hairline, 1.0f);
    }
    draw_footer(s, r);
    ImGui::EndChild();

    ImGui::End();
    if (enter && !s.finished) finish(s, LauncherAction::Play);
}


// What changed goes into glasir.ini; what did not stays as the user wrote it.
void save(const std::wstring &path, const Choice &c, const Choice &o, bool nr_gpu) {
    std::vector<SettingValue> v;
    auto num = [](double d) { return d == std::floor(d) ? std::format(L"{:.0f}", d) : std::format(L"{:.3f}", d); };
    if (c.native != o.native)
        v.push_back({L"engine", L"backend", engine_name(c.native ? Settings::Engine::Native : Settings::Engine::Classic)});
    if (c.device != o.device) v.push_back({L"capture", L"device", c.device});
    if (c.width != o.width || c.height != o.height || c.fps != o.fps) {
        v.push_back({L"capture", L"width", std::to_wstring(c.width)});
        v.push_back({L"capture", L"height", std::to_wstring(c.height)});
        v.push_back({L"capture", L"fps", num(c.fps)});
    }
    if (c.hdr_auto != o.hdr_auto || (!c.hdr_auto && c.hdr != o.hdr))
        v.push_back({L"video", L"mode", c.hdr_auto ? L"auto" : c.hdr ? L"hdr" : L"sdr"});
    if (c.rtx_hdr != o.rtx_hdr) v.push_back({L"video", L"rtx_hdr", c.rtx_hdr ? L"1" : L"0"});
    if (c.dlss5 != o.dlss5) v.push_back({L"dlss5", L"enabled", c.dlss5 ? (nr_gpu ? L"auto" : L"on") : L"off"});
    if (c.framegen != o.framegen) v.push_back({L"framegen", L"enabled", c.framegen ? L"1" : L"0"});
    if (c.fast != o.fast) v.push_back({L"framegen", L"quality", c.fast ? L"fast" : L"high"});
    if (c.multiplier != o.multiplier) v.push_back({L"framegen", L"multiplier", std::to_wstring(c.multiplier)});
    if (c.nvidia != o.nvidia) v.push_back({L"framegen", L"method", c.nvidia ? L"nvidia" : L"glasir"});
    if (c.nvidia_quality != o.nvidia_quality)
        v.push_back({L"framegen", L"nvidia_quality", nvidia_quality_name(c.nvidia_quality)});
    if (c.audio != o.audio) v.push_back({L"audio", L"enabled", c.audio ? L"1" : L"0"});
    if (c.audio_device != o.audio_device) v.push_back({L"audio", L"device", c.audio_device});
    if (c.audio_auto_delay != o.audio_auto_delay)
        v.push_back({L"audio", L"auto_delay", c.audio_auto_delay ? L"1" : L"0"});
    if (c.borderless != o.borderless || c.fullscreen != o.fullscreen)
        v.push_back({L"window", L"mode", c.fullscreen ? L"fullscreen" : c.borderless ? L"borderless" : L"windowed"});
    if (c.skip_bars != o.skip_bars) v.push_back({L"window", L"skip_black_bars", c.skip_bars ? L"1" : L"0"});
    if (c.hud != o.hud) v.push_back({L"window", L"hud", c.hud ? L"1" : L"0"});
    if (c.monitor != o.monitor) v.push_back({L"display", L"monitor", c.monitor});
    if (c.gpu != o.gpu) v.push_back({L"display", L"gpu", c.gpu});
    if (c.show != o.show) v.push_back({L"launcher", L"show", c.show ? L"1" : L"0"});
    if (c.scaling != o.scaling) v.push_back({L"video", L"scaling", scaling_name(c.scaling)});
    if (c.scaling_quality != o.scaling_quality)
        v.push_back({L"video", L"scaling_quality", scaling_quality_name(c.scaling_quality)});
    if (c.scale_to != o.scale_to) v.push_back({L"video", L"scale_to", scale_to_name(c.scale_to)});
    if (c.sharpen != o.sharpen) v.push_back({L"video", L"sharpen", sharpen_name(c.sharpen)});
    if (c.chroma != o.chroma)
        v.push_back({L"video", L"chroma", std::wstring(chroma_name<wchar_t>(c.chroma))});
    if (c.antialiasing != o.antialiasing)
        v.push_back({L"video", L"antialiasing", std::wstring(aa_name<wchar_t>(c.antialiasing))});
    if (c.smaa_quality != o.smaa_quality)
        v.push_back({L"video", L"smaa_quality", scaling_quality_name(c.smaa_quality)});
    if (c.sharpen_method != o.sharpen_method)
        v.push_back({L"video", L"sharpen_method", sharpen_method_name(Settings::SharpenMethod(c.sharpen_method))});
    if (c.low_latency != o.low_latency) v.push_back({L"video", L"low_latency", low_latency_name(c.low_latency)});
    if (v.empty()) return;
    save_settings(path, v);
    log(L"launcher: {} setting(s) saved to {}", v.size(), path);
}

// What engine\components.ini says is installed, in a line.
std::string versions_line(const std::wstring &engine_dir) {
    const std::wstring ini = engine_dir + L"\\components.ini";
    auto get = [&](const wchar_t *section, const wchar_t *key) {
        wchar_t value[128] = {};
        GetPrivateProfileStringW(section, key, L"", value, 128, ini.c_str());
        return std::wstring(value);
    };
    std::wstring line;
    auto add = [&](const std::wstring &part) { line += (line.empty() ? L"" : L"  \u00B7  ") + part; };
    std::wstring mpv = get(L"mpv", L"version");
    if (!mpv.empty()) add(L"mpv " + mpv.substr(0, mpv.find(L"-git")));
    if (const std::wstring r = get(L"reshade", L"version"); !r.empty()) add(L"ReShade " + r);
    std::wstring renodx = get(L"dlss5", L"renodx");
    if (!renodx.empty()) add(L"DLSS 5 " + renodx.substr(renodx.find_last_of(L'-') + 1));
    // The native engine's DLSS 5 alone: the runtime's version.
    else if (std::wstring nr = get(L"dlss5", L"dlssnr"); !nr.empty())
        add(L"DLSS 5 " + nr.substr(nr.find_last_of(L'-') + 1));
    return narrow(line);
}

Choice from(const Settings &s) {
    Choice c;
    c.native = s.engine == Settings::Engine::Native;
    c.device = s.device;
    c.width = s.width;
    c.height = s.height;
    c.fps = s.fps;
    c.hdr_auto = s.hdr_auto;
    c.hdr = s.hdr;
    c.rtx_hdr = s.rtx_hdr;
    c.dlss5 = s.dlss5 != Settings::Dlss5::Off;
    c.framegen = s.framegen;
    c.fast = s.framegen_fast;
    c.nvidia = s.framegen_nvidia;
    c.nvidia_quality = s.nvidia_quality;
    c.multiplier = s.framegen_multiplier;
    c.audio = s.audio;
    c.audio_device = s.audio_device;
    c.audio_auto_delay = s.audio_auto_delay;
    c.borderless = s.borderless;
    c.fullscreen = s.fullscreen;
    c.skip_bars = s.skip_black_bars;
    c.hud = s.hud;
    c.monitor = s.monitor;
    c.gpu = s.gpu;
    c.show = s.show_launcher;
    c.scaling = s.scaling;
    c.scaling_quality = s.scaling_quality;
    c.scale_to = s.scale_to;
    c.sharpen = s.sharpen;
    c.chroma = s.chroma;
    c.antialiasing = s.antialiasing;
    c.smaa_quality = s.smaa_quality;
    c.sharpen_method = int(s.sharpen_method);
    c.low_latency = s.low_latency;
    return c;
}

std::string windows_font(const char *file) {
    char dir[MAX_PATH] = {};
    GetWindowsDirectoryA(dir, MAX_PATH);
    const std::string path = std::string(dir) + "\\Fonts\\" + file;
    return GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES ? std::string() : path;
}

}  // namespace

LauncherAction run_launcher(const std::wstring &settings_path, const std::wstring &engine_dir,
                            const LauncherExtras &extras) {
    BugReport bug;  // joined last, after the window is gone
    Settings settings;
    std::wstring error;
    if (!load_settings(settings_path, settings, error)) log(L"launcher: {}", error);  // shown again on Play

    Window w;
    g_window = &w;
    if (!open_window(w)) {
        g_window = nullptr;
        return LauncherAction::Play;  // no window: play as before
    }
    Survey survey;
    survey.start();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
#ifdef NDEBUG
    io.ConfigDebugHighlightIdConflicts = false;  // a developer's warning, not for players
#endif
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    const std::string font = windows_font("segoeui.ttf");
    if (font.empty() || !io.Fonts->AddFontFromFileTTF(font.c_str())) io.Fonts->AddFontDefault();
    const std::string bold = windows_font("seguisb.ttf");
    if (!bold.empty()) io.Fonts->AddFontFromFileTTF(bold.c_str());
    ImGui_ImplWin32_Init(w.hwnd);
    ImGui_ImplDX11_Init(w.device.Get(), w.context.Get());

    Screen screen{from(settings), from(settings)};
    screen.dlss5_installed = component_installed(engine_dir, Component::Dlss5);
    screen.dlss5_runtime = component_installed(engine_dir, Component::Dlss5Runtime);
    screen.classic_installed =
        component_installed(engine_dir, Component::Mpv) && component_installed(engine_dir, Component::ReShade);
    screen.dlss5_forced = settings.dlss5 == Settings::Dlss5::On;
    screen.vfg_installed = component_installed(engine_dir, Component::Vfg);
    screen.sr_installed = nvidia_sr_installed(engine_dir);
    screen.versions = versions_line(engine_dir);
    for (Component c : {Component::Dlss5Runtime, Component::Vfg})
        screen.other_versions_native =
            screen.other_versions_native || (component_installed(engine_dir, c) && !component_as_tested(engine_dir, c));
    for (Component c : {Component::Mpv, Component::ReShade, Component::Dlss5, Component::Vfg})
        screen.other_versions_classic =
            screen.other_versions_classic || (component_installed(engine_dir, c) && !component_as_tested(engine_dir, c));
    screen.extras = &extras;
    screen.bug = &bug;
    float style_scale = 0;
    ULONGLONG hdr_checked = 0;
    std::wstring hdr_gdi;  // the screen windows_hdr was read for ("": this window's)

    while (!screen.finished && !w.closed) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (w.closed) break;
        if (IsIconic(w.hwnd)) {
            Sleep(30);
            continue;
        }
        if (w.resize_w && w.resize_h) {
            w.rtv.Reset();
            w.swapchain->ResizeBuffers(0, w.resize_w, w.resize_h, DXGI_FORMAT_UNKNOWN, 0);
            w.resize_w = w.resize_h = 0;
            make_target(w);
        }
        if (style_scale != w.dpi_scale) {
            ui::apply_style(w.dpi_scale * 0.9f, 1.0f);
            style_scale = w.dpi_scale;
        }
        if (survey.done() && !screen.found) screen.found = &survey.found();
        survey.follow(screen.c.native, screen.c.monitor, screen.c.gpu);
        const ULONGLONG tick = GetTickCount64();
        // Windows HDR for the screen the picture goes to: the native engine's
        // (picture_monitor), else the one this window is on.
        const Monitor *shown_on = picture_monitor(screen);
        const std::wstring shown_gdi = shown_on ? shown_on->gdi_name : std::wstring();
        if (!hdr_checked || tick - hdr_checked >= 2000 || shown_gdi != hdr_gdi) {
            hdr_checked = tick;
            hdr_gdi = shown_gdi;
            screen.windows_hdr = shown_on ? display_hdr_state(MonitorFromRect(&shown_on->rect, MONITOR_DEFAULTTOPRIMARY))
                                          : window_hdr_state(w.hwnd);
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        draw(screen);
        ImGui::Render();
        const float clear[4] = {0.078f, 0.078f, 0.094f, 1.0f};
        ID3D11RenderTargetView *target = w.rtv.Get();
        w.context->OMSetRenderTargets(1, &target, nullptr);
        w.context->ClearRenderTargetView(target, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        w.swapchain->Present(1, 0);
    }

    // Kept for Play, and before setup (the window comes back after it).
    if (screen.finished) save(settings_path, screen.c, screen.original, screen.found && dlss5_gpu(screen.found->gpu));
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    w.rtv.Reset();
    w.swapchain.Reset();
    w.context.Reset();
    w.device.Reset();
    DestroyWindow(w.hwnd);
    g_window = nullptr;
    return screen.finished ? screen.action : LauncherAction::Quit;
}

}  // namespace glasir
