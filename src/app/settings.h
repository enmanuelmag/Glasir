// SPDX-License-Identifier: MIT
// glasir.ini: the one settings file. The app writes everything else (mpv's
// options, later ReShade's) from it.
#pragma once
#include "../common/antialiasing.h"
#include "../common/chroma.h"
#include <windows.h>

#include <string>
#include <vector>

namespace glasir {

struct Settings {
    enum class CapturePath { Auto, MediaFoundation, DirectShow };

    // [capture]
    std::wstring device;  // empty: pick automatically
    UINT32 width = 0, height = 0;
    double fps = 0;
    CapturePath path = CapturePath::Auto;
    // [video]
    // mode = auto: a 10-bit capture, shown as what the signal turns out to
    // be (signal_kind.h). hdr is then what it is shown as: what was found
    // last time (auto_found) until the picture says otherwise.
    bool hdr_auto = true;
    bool hdr = false;
    bool auto_found_hdr = true;
    // mode = hdr on an NVIDIA RTX GPU: an SDR signal is shown in HDR by RTX
    // Video HDR (the signal is watched there too). Off, the default: all of
    // it is HDR - mode = hdr is what the docs tell people to choose when
    // Automatic takes their console's HDR for SDR, and watching the signal
    // would bring that back.
    bool rtx_hdr = false;
    bool sdr_full_range = false;
    int hdr_peak_nits = 1000;
    // How the capture is scaled up to the window (glasir_scaling.lua).
    enum class Scaling { Mpv, Fsr, Vsr, Cnn, Anime4k, Nvidia };
    Scaling scaling = Scaling::Mpv;
    // scaling = nvidia: the model of NVIDIA's Video Super Resolution, 0 low,
    // 1 medium, 2 high, 3 ultra (the add-on's SrQuality).
    int scaling_quality = 1;
    // scale_to: the height in lines the scaler makes the picture, whatever
    // the screen's; mpv's own scaler takes it from there to the window (down
    // from a larger one: supersampling). 0 = screen: the picture's place in
    // the window.
    int scale_to = 0;
    // sharpen: FSR 1's sharpening pass (RCAS) on the picture as mpv shows
    // it, whatever scaled it (glasir_scaling.lua, glasir_rcas.glsl): 0 off,
    // 1 low, 2 medium, 3 high.
    Chroma chroma = Chroma::Hybrid;
    AntiAliasing antialiasing = AntiAliasing::Off;
    int smaa_quality = 2;  // Low, Medium, High (default), Ultra
    int sharpen = 0;
    // sharpen_method (native engine only, not in the default file): which
    // sharpener Sharpen runs (src/native/scale.hlsl): rcas (FSR 1's, the
    // default and the classic engine's only one), nis, adaptive, luma
    // (Luma Bilateral), finesharp.
    enum class SharpenMethod { Rcas, Nis, Adaptive, Luma, FineSharp };
    SharpenMethod sharpen_method = SharpenMethod::Rcas;
    // low_latency: NVIDIA Reflex's low latency mode in mpv (the frame
    // generation add-on asks the driver for it): 0 off, 1 on, 2 on with boost
    // (the GPU kept at full clock speed). Nothing on another GPU.
    int low_latency = 0;
    // [frames]
    bool dedup = true;
    int dedup_threshold = 3;
    DWORD dedup_keepalive_ms = 200;
    // [framegen]
    bool framegen = true;
    bool framegen_fast = false;       // quality = fast: about half the GPU time
    // method = nvidia: NVIDIA Video Frame Generation makes the frames in
    // between (an RTX 40 or 50, once it is downloaded); Glasir's own where it
    // cannot run.
    bool framegen_nvidia = false;
    // nvidia_quality: 0 low, 1 medium, 2 high (its model's size), 3 auto (the
    // largest that keeps up, chosen again as the load changes).
    int nvidia_quality = 1;
    int framegen_multiplier = 2;      // multiplier: 2, 3 or 4 frames shown for each of the game's
    bool all_frames_when_off = true;  // frame generation off: every frame (lowest latency)
    // [dlss5]
    enum class Dlss5 { Auto, On, Off };
    Dlss5 dlss5 = Dlss5::Auto;  // auto: on with an RTX 30, 40 or 50 series GPU
    // Native engine only, not in the default file (the menu writes them when
    // changed; the classic engine has RenoDX-DLSS5's own on ReShade's Home).
    // intensity: 0-100 %, Strength: how much of the model's picture is shown (DLSSNR.Intensity).
    // preset: 0 default, 1 the runtime's other model ("default" or "1" in the file).
    // style: 0 default, 1 natural, 2 cinematic (DLSSNR.Style).
    // local_tone, structure, skin, color: 0.00-1.00 in the file, kept here
    // as hundredths. The first three go to the runtime (skin only with
    // character_mask); color is Glasir's (how much of the model's change of
    // colour is kept). skin_independent = 0: skin follows structure.
    // ui_correction: Glasir's (still, sharp-edged parts keep the original).
    // passes: stack passes, 1-4. resolution_scale: 50-100 % (or full,
    // quality, balanced, performance: 100, 67, 58, 50).
    // stability: 0.00-1.00 (hundredths here), Glasir's: how much of the history
    // of the model's change is kept where the game's picture has not changed
    // (dark-scene flicker; src/native/dlss5.hlsl, Stabilize).
    // hdr_white_nits: HDR10, the nits that become the model's white (203-1000),
    // or auto (0 here: 203, lowered slowly in dark scenes: the native engine's
    // exposure governor, src/native/dlss5_stage.h).
    int dlss5_intensity = 100;
    int dlss5_preset = 0;
    int dlss5_style = 0;
    int dlss5_local_tone = 100, dlss5_structure = 100, dlss5_skin = 45, dlss5_color = 100;
    bool dlss5_character_mask = false, dlss5_skin_independent = true, dlss5_ui_correction = false;
    int dlss5_passes = 1;
    int dlss5_scale = 100;
    int dlss5_white_nits = 0;
    int dlss5_stability = 70;
    // [audio]
    bool audio = true;
    std::wstring audio_device;  // empty: the card's own audio input
    int volume = 100;           // 0-100 %
    int boost = 100;            // 100-400 %
    int audio_delay_ms = 0;     // 0-1000
    bool audio_auto_delay = false;  // automatically add frame generation's nominal pacing delay
    bool audio_min_period = true;
    // [window]
    bool borderless = true;
    // window.mode = fullscreen: mpv's own full screen (f, double-click);
    // borderless is then true too, where leaving it goes.
    bool fullscreen = false;
    bool skip_black_bars = false;  // full screen: mpv's window takes the picture only (backdrop.h)
    bool hud = false;              // compact status strip in the top-left corner (F7)
    // [display] (native engine; display.h): the screen the picture opens on,
    // "primary" or a screen's name as display.h's monitor_labels has it, and
    // the GPU that draws it, "auto" (the screen's) or a GPU's name.
    std::wstring monitor = L"primary";
    std::wstring gpu = L"auto";
    // [launcher]
    bool show_launcher = true;  // Glasir.exe opens its window first
    // [update]
    bool update_check = true;  // the launcher looks for a newer Glasir
    // [debug]
    bool mpv_log = false;
    // [engine] backend: what shows the picture. native (the default):
    // Glasir's own Direct3D 12 presenter (src/native): Lanczos / FSR 1 / RTX
    // VSR / NVIDIA SR scaling, Sharpen, Supersample, RTX Video HDR for SDR,
    // DLSS 5 hosted directly, frame generation (fg_interp or NVIDIA's) and
    // NVIDIA Reflex, without mpv or ReShade. classic: mpv with ReShade's
    // add-ons, for ArtCNN / Anime4K and cards offered through DirectShow only.
    enum class Engine { Classic, Native };
    Engine engine = Engine::Native;
    // [video] enhance_before_upscale (native engine only, not in the default
    // file): 1 runs the enhancer (DLSS 5) on the capture before it
    // is scaled to the window; 0 (the default) scales first.
    bool enhance_before_upscale = false;
};

// Reads the file; a missing file is created with the defaults. Unknown keys
// are logged and skipped. False with a message for a value that makes no sense.
bool load_settings(const std::wstring &path, Settings &s, std::wstring &error);
// Reads the file and these --set overrides (section.key=value) without
// writing anything or logging unknown keys: for a look before setup (which
// engine). Bad lines are skipped. False if the file cannot be parsed.
bool peek_settings(const std::wstring &path, const std::vector<std::wstring> &overrides, Settings &s);

// "mpv", "fsr", "vsr", "cnn", "anime4k", "nvidia": glasir.ini's and glasir_scaling.lua's names.
const wchar_t *scaling_name(Settings::Scaling scaling);
// "low", "medium", "high", "auto": glasir.ini's framegen.nvidia_quality and the add-on's VfgQuality.
const wchar_t *nvidia_quality_name(int quality);
// "low", "medium", "high", "ultra": glasir.ini's video.scaling_quality and the add-on's SrQuality.
const wchar_t *scaling_quality_name(int quality);
// "screen" or the lines: glasir.ini's video.scale_to.
std::wstring scale_to_name(int scale_to);
// "off", "low", "medium", "high": glasir.ini's video.sharpen.
const wchar_t *sharpen_name(int sharpen);
// "rcas", "nis", "adaptive", "luma", "finesharp": glasir.ini's video.sharpen_method.
const wchar_t *sharpen_method_name(Settings::SharpenMethod method);
// "classic" or "native": glasir.ini's engine.backend and the --engine argument.
const wchar_t *engine_name(Settings::Engine engine);
bool parse_engine(const std::wstring &name, Settings::Engine &engine);
// "off", "on", "boost": glasir.ini's video.low_latency and the add-on's LowLatency.
const wchar_t *low_latency_name(int low_latency);
// "default" or "1": glasir.ini's dlss5.preset.
const wchar_t *dlss5_preset_name(int preset);
// "default", "natural", "cinematic": glasir.ini's dlss5.style.
const wchar_t *dlss5_style_name(int style);

// One setting, as "section.key=value" (the command line's --set).
bool apply_override(Settings &s, const std::wstring &assignment, std::wstring &error);

// The file written when there is none: every key at its default, explained.
const char *default_settings_text();

struct SettingValue {
    std::wstring section, key, value;
};
// The text with these values set: an existing key keeps its line (spacing,
// a comment after it), a missing one is added at the end of its section (the
// section at the end of the file if there is none). Everything else stays.
std::string update_settings_text(const std::string &text, const std::vector<SettingValue> &values);
// update_settings_text on the file, which is replaced as a whole.
bool save_settings(const std::wstring &path, const std::vector<SettingValue> &values);

// One-time migration for upgrades from 0.4.x (classic): imports custom
// [RenoDX.DLSS5] tuning from engine\ReShade.ini into glasir.ini's [dlss5]
// section, recording [setup] dlss5_migrated = 1 in engine\components.ini so
// it runs once and never overwrites native tuning. Returns true if any setting
// was written to glasir.ini.
bool migrate_renodx_dlss5_settings(const std::wstring &settings_path, const std::wstring &engine_dir);

}  // namespace glasir
