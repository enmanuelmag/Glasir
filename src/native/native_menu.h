// SPDX-License-Identifier: MIT
// The native engine's in-game menu (Tab), toasts and corner HUD (F7), in
// Dear ImGui with the look of the classic engine's (src/common/ui_style.h
// and ui_widgets.h: cards, switches, rows of choices). A wider panel at the
// right with four tabs: Quick (what is switched for a session), DLSS 5 (its
// state and GPU time over the last 30 s, then Image and Look, after
// RenoDX-DLSS5's own page), Frame gen & scaling, Display & sound. Sliders
// have a reset to their default beside their value. PageUp / PageDown (or
// Ctrl+Left / Right) move between the tabs. The classic menu talks to mpv
// and ReShade; this one shows the native engine's state and returns what
// was changed, which the engine applies and keeps in glasir.ini.
//
// What the native engine does not have (ArtCNN, Anime4K), and NVIDIA's parts
// where they cannot run, are in the menu, falling back, with a note saying so.
#pragma once
#include "../common/antialiasing.h"
#include "../common/chroma.h"
#include <windows.h>

#include <optional>
#include <string>
#include <vector>

namespace glasir::native {

// DLSS 5's settings as the menu, IPC and glasir.ini [dlss5] have them
// (hundredths for 0.00-1.00, % for Strength and the resolution scale);
// dlss5_stage.h's Dlss5Tuning is what the stage is given.
struct Dlss5Settings {
    int intensity = 100;          // Strength, 0-100 %
    int preset = 0;               // the model: 0 default, 1 the other
    int style = 0;                // 0 default, 1 natural, 2 cinematic
    int local_tone = 100, structure = 100, skin = 45, color = 100;  // hundredths
    bool character_mask = false, skin_independent = true, ui_correction = false;
    int passes = 1;               // stack passes, 1-4
    int scale = 100;              // resolution scale, 50-100 %
    bool white_auto = true;       // HDR white: auto (203 nits, lower in dark scenes) or white
    int white = 203;              // the manual HDR white, nits
    int stability = 70;           // Temporal stability, hundredths
    bool operator==(const Dlss5Settings &) const = default;
};

struct MenuModel {
    int video_w = 0, video_h = 0;  // the capture
    int place_w = 0, place_h = 0;  // its rectangle on the screen
    bool hdr = false;              // shown as HDR now
    int picture = 0;               // glasir.ini video.mode: 0 auto, 1 sdr, 2 hdr
    bool live = false;             // a 10-bit capture: Picture switches without starting again
    bool hdr_available = false;    // the card has an HDR mode
    bool windows_hdr_off = false;  // HDR is shown, and Windows HDR is off on this display
    bool output_hdr = false;       // the swap chain is HDR10
    double fps = 0;                // new frames a second from the source
    double shown_fps = 0;          // frames presented a second
    int gsync = -1;                // as the NVIDIA driver has it: 1 on, 0 off, -1 not known
    bool fullscreen = false, borderless = true;
    bool audio = false;            // the card's sound plays (or is starting)
    int volume = 100, boost = 100, delay = 0;
    bool mute = false;
    bool hud = false;
    // The picture's stages.
    int scaling = 0;               // glasir.ini video.scaling (native::Scaling): 0 mpv (Lanczos), 1 fsr, 2 vsr, 5 nvidia
    int scaling_quality = 1;       // NVIDIA SR's: 0 low .. 3 ultra
    bool nvidia_gpu = false;       // NVIDIA's parts are offered
    bool vsr_ok = false, sr_ok = false;  // RTX VSR, NVIDIA SR can run (once asked for)
    std::string vsr_why, sr_why;   // why not (words)
    int sharpen = 0;               // 0 off .. 3 high
    Chroma chroma = Chroma::Hybrid;
    AntiAliasing antialiasing = AntiAliasing::Off;
    int smaa_quality = 2;  // Low, Medium, High (default), Ultra
    bool aa_failed = false;
    int sharpen_method = 0;        // 0 RCAS, 1 NIS, 2 Adaptive, 3 Luma Bilateral, 4 FineSharp
    int scale_to = 0;              // Supersample's height, 0 off
    bool enhance_first = false;
    std::string scaling_way;       // what the scaling did to the last picture ("" nothing)
    bool dlss5 = false;            // switched on
    std::string dlss5_state;       // on, unavailable, off
    std::string dlss5_why;         // why unavailable (words)
    Dlss5Settings dlss5_set;       // its settings
    int dlss5_w = 0, dlss5_h = 0;  // the size the model runs at now (0: not running)
    int dlss5_out_w = 0, dlss5_out_h = 0;  // the picture's
    int dlss5_passes_now = 0;
    double dlss5_ms = 0;           // GPU time a frame (median of the last second; 0 none)
    std::vector<float> dlss5_history;  // ... a second for the last 30 s
    bool dlss5_pq = false;         // runs on HDR10 (the proxy)
    bool framegen = false;         // switched on
    bool framegen_available = true;
    std::string framegen_state;    // on, paused, unavailable, off
    std::string framegen_why;      // why paused or unavailable (words)
    int multiplier = 2, framegen_now = 1;
    bool framegen_nvidia = false;  // made by NVIDIA Video Frame Generation
    bool vfg_offered = false;      // it is downloaded, on an NVIDIA GPU
    std::string vfg_state;         // off, starting, on, unavailable
    std::string vfg_why;
    int nvidia_quality = 3;        // 0 low, 1 medium, 2 high, 3 auto
    int vfg_mode = 1;              // the model now (auto's pick)
    bool rtx_hdr = false;          // RTX HDR for SDR (the setting)
    bool rtx_now = false;          // an SDR signal goes through RTX Video HDR now
    std::string rtx_state, rtx_why;  // on, off, unavailable; why (words)
    bool reflex = false;           // NVIDIA Reflex is offered (the driver has it)
    int low_latency = 0;           // 0 off, 1 on, 2 boost
};

// What the user changed in the menu this frame.
struct MenuChanges {
    std::optional<int> volume, boost, delay;
    std::optional<bool> mute, hud;
    std::optional<int> show_as;  // 0 full screen, 1 borderless, 2 window
    std::optional<int> picture;  // 0 auto, 1 sdr, 2 hdr
    std::optional<int> scaling;  // native::Scaling
    std::optional<int> scaling_quality, nvidia_quality, low_latency;
    std::optional<bool> rtx_hdr, framegen_nvidia;
    std::optional<Chroma> chroma;
    std::optional<AntiAliasing> antialiasing;
    std::optional<int> smaa_quality, sharpen, sharpen_method;
    std::optional<int> scale_to;  // 0 off, else a height
    std::optional<bool> enhance_first, framegen, dlss5;
    std::optional<Dlss5Settings> dlss5_set;
    std::optional<int> multiplier;
    bool close = false, quit = false;
};

// The theme, at this scale (1 at 1080 lines).
void apply_style(float scale);

// The menu's two top lines.
std::string picture_line(const MenuModel &m);
std::string status_line(const MenuModel &m);

// The tab shown: 0 Quick, 1 DLSS 5, 2 Frame gen & scaling, 3 Display & sound
// (IPC's glasir-menu-tab; the menu opens on the one it was closed on).
void set_menu_tab(int tab);
int menu_tab();

// Draws the menu (between NewFrame and Render). opened: its first frame.
void draw_menu(const MenuModel &m, MenuChanges &changes, float scale, bool opened);

// A toast at the top of the picture; alpha fades it out.
void draw_toast(const std::string &text, float alpha, float scale);

// The corner HUD; returns its rectangle (for the dimmer HDR pass).
RECT draw_hud(const std::string &text, float scale, UINT width, UINT height);

}  // namespace glasir::native
