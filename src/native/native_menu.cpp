// SPDX-License-Identifier: MIT
#include "native_menu.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>

#include <imgui.h>

#include "ui_style.h"
#include "ui_widgets.h"
#include "chroma_ui.h"

namespace glasir::native {
namespace {

enum Tab { kQuick, kDlss5, kFrames, kDisplay, kTabs };

struct State {
    int tab = kQuick;
    int drawn_tab = -1; // the tab drawn last, to move the keyboard's ring with a change
    int supersample_lines = 0;  // the size Supersample last had, for switching it on again
};
State g_state;

// Where the choices start after their label (room for "NVIDIA Reflex").
float column() { return ImGui::GetFontSize() * 6.3f; }

const char *const kSharpenNames[] = {"", "Low", "Medium", "High"};
// Before "Sharpen" in the menu's first line (RCAS, the default, unnamed).
const char *const kSharpenMethods[] = {"", "NIS ", "Adaptive ", "Luma Bilateral ", "FineSharp "};
const ImVec4 kGreen(0.36f, 0.84f, 0.52f, 1.0f);  // running
const ImVec4 kBlue(0.45f, 0.70f, 1.0f, 1.0f);    // HDR10

bool dlss5_running(const MenuModel &m) { return m.dlss5 && m.dlss5_state == "on"; }

// ------------------------------------------------------------------ parts used on more than one tab

void dlss5_toggle(const MenuModel &m, MenuChanges &c) {
    bool on = m.dlss5;
    if (ui::toggle("DLSS 5", &on,
                   "NVIDIA's neural rendering: more detail and cleaner edges (RTX 30, 40, 50). F6 switches it for "
                   "the session; here it is kept."))
        c.dlss5 = on;
    if (m.dlss5 && m.dlss5_state == "unavailable" && !m.dlss5_why.empty()) {
        const std::string why = "Not running: " + m.dlss5_why + ".";
        ui::alert(why.c_str());
    }
}

void framegen_controls(const MenuModel &m, MenuChanges &c, bool full) {
    if (!m.framegen_available) ImGui::BeginDisabled();
    bool fg = m.framegen && m.framegen_available;
    if (ui::toggle("Frame generation", &fg, "Makes frames between the game's for smoother motion. F8 switches it "
                                            "for the session."))
        c.framegen = fg;
    if (!m.framegen_available) {
        ImGui::EndDisabled();
        const std::string why = "Frame generation cannot run here: " + m.framegen_why + ".";
        ui::note(why.c_str());
        return;
    }
    if (!m.framegen) return;
    const int frames = ui::choice("Rate", {"2x", "3x", "4x"}, std::clamp(m.multiplier, 2, 4) - 2, column(),
                                  "Frames shown for each of the game's. Where the display or GPU cannot keep up, "
                                  "the highest steady rate is shown.",
                                  {"Two frames for each of the game's: 30 fps looks like 60, 60 like 120.",
                                   "Three frames for each of the game's: 30 fps looks like 90.",
                                   "Four frames for each of the game's: 30 fps looks like 120."});
    if (frames >= 0) c.multiplier = frames + 2;
    if (full) {
        // NVIDIA Video Frame Generation, where it is downloaded (or chosen).
        if (m.vfg_offered || m.framegen_nvidia) {
            const int by = ui::choice("Made by", {"Glasir", "NVIDIA"}, m.framegen_nvidia ? 1 : 0, column(),
                                      "Whose frame generation makes the frames.",
                                      {"Glasir's own frame generation, on any GPU.",
                                       "NVIDIA Video Frame Generation (RTX 40 or 50 series)."});
            if (by >= 0) c.framegen_nvidia = by == 1;
        }
        // Chosen, but it could not run: Glasir's own makes the frames.
        const bool fallen_back = m.framegen_nvidia && m.vfg_state == "unavailable";
        if (fallen_back) {
            const std::string why =
                "NVIDIA Video Frame Generation could not run (" + m.vfg_why + "): Glasir's own makes the frames.";
            ui::warn(why.c_str());
        } else if (m.framegen_nvidia) {
            static const char *const kPicked[] = {"Auto: Low", "Auto: Medium", "Auto: High"};
            const char *const pick =
                m.nvidia_quality == 3 && m.vfg_state == "on" ? kPicked[std::clamp(m.vfg_mode, 0, 2)] : "Auto";
            ImGui::PushID("nvidia");
            const int q = ui::choice("Quality", {"Low", "Medium", "High", pick}, std::clamp(m.nvidia_quality, 0, 3),
                                     column(),
                                     "NVIDIA's model: a larger one is cleaner, and takes more GPU time and delay.",
                                     {"The smallest model: the least GPU time and delay.",
                                      "A middle model: the most even frames with DLSS 5 on.",
                                      "The largest model: for 30 fps games with DLSS 5 off.",
                                      "Picks the largest model that keeps up, and again when the load changes."});
            ImGui::PopID();
            if (q >= 0) c.nvidia_quality = q;
            if (m.nvidia_quality == 2 && dlss5_running(m)) ui::note("With DLSS 5 on, Medium gives more even frames.");
        }
    }
    if (m.framegen_state == "paused" && !m.framegen_why.empty()) {
        const std::string why = "Paused: " + m.framegen_why + ".";
        ui::note(why.c_str());
    } else if (m.framegen_now > 1 && m.framegen_now < m.multiplier && !m.framegen_why.empty()) {
        char text[160];
        std::snprintf(text, sizeof(text), "Showing %dx: %s.", m.framegen_now, m.framegen_why.c_str());
        ui::note(text);
    }
}

void scaling_choice(const MenuModel &m, MenuChanges &c) {
    // native::Scaling for each choice: Lanczos, FSR 1, and NVIDIA's on an NVIDIA GPU (or chosen).
    static constexpr int kModes[] = {0, 1, 2, 5};
    const bool nvidia_modes = m.nvidia_gpu || m.scaling == 2 || m.scaling == 5;
    int mode_at = -1;
    for (int i = 0; i < 4; ++i)
        if (kModes[i] == m.scaling) mode_at = i;
    const char *const kTip = "How the capture is scaled to its place on the screen.";
    // One for each choice; with two choices the last two go unused.
    const std::initializer_list<const char *> kTips = {
        "As mpv scales: soft and clean, the lightest on the GPU.",
        "AMD's edge-adaptive upscaling: sharper. Scaling down is Lanczos either way.",
        "NVIDIA RTX Video Super Resolution; its quality is set in the NVIDIA app (System, Video). G-SYNC stays on.",
        "NVIDIA's Video Super Resolution with quality levels, run by Glasir. G-SYNC stays on.",
    };
    const int scaling = nvidia_modes
                            ? ui::choice("Scaling", {"Lanczos", "FSR 1", "VSR", "NVIDIA SR"}, mode_at, column(), kTip, kTips)
                            : ui::choice("Scaling", {"Lanczos", "FSR 1"}, mode_at, column(), kTip, kTips);
    if (scaling >= 0) c.scaling = kModes[scaling];
}

void picture_choice(const MenuModel &m, MenuChanges &c) {
    if (!(m.hdr || m.hdr_available)) return;
    const int picture = ui::choice(
        "Picture", {"Auto", "SDR", "HDR"}, m.picture, column(),
        m.live ? "Whether the picture is shown as SDR or HDR."
               : "Whether the picture is shown as SDR or HDR. A change restarts the picture in another mode.",
        {"Tells SDR from HDR by the picture, and follows the console.", "Always SDR, whatever the console sends.",
         "Always HDR, whatever the console sends."});
    if (picture >= 0) c.picture = picture;
}

void sound_volume(const MenuModel &m, MenuChanges &c) {
    int volume = m.volume;
    if (ui::slider_reset("Volume", "##volume", &volume, 0, 100, 2, 100, "%d %%")) c.volume = volume;
    bool mute = m.mute;
    if (ui::toggle("Mute", &mute)) c.mute = mute;
}

// The DLSS 5 tab's graph: GPU time a second over the last 30 s.
void sparkline(const std::vector<float> &values, float frame_ms) {
    const float w = ImGui::GetContentRegionAvail().x, h = ImGui::GetFontSize() * 3.2f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(w, h));
    ImDrawList *d = ImGui::GetWindowDrawList();
    const float round = ImGui::GetStyle().FrameRounding;
    d->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ImGui::GetColorU32(ImVec4(0, 0, 0, 0.28f)), round);
    constexpr int kSlots = 30;
    float top = 2.0f;
    for (float v : values) top = std::max(top, v * 1.25f);
    top = std::ceil(top);
    const float pad = h * 0.10f, x0 = p.x + 4, x1 = p.x + w - 4, y0 = p.y + pad, y1 = p.y + h - pad;
    auto ys = [&](float v) { return y1 - (y1 - y0) * std::clamp(v / top, 0.0f, 1.0f); };
    // A line at half the scale, and the frame's time where it fits.
    d->AddLine(ImVec2(x0, ys(top * 0.5f)), ImVec2(x1, ys(top * 0.5f)), ImGui::GetColorU32(ImVec4(1, 1, 1, 0.07f)));
    if (frame_ms > 0 && frame_ms < top)
        d->AddLine(ImVec2(x0, ys(frame_ms)), ImVec2(x1, ys(frame_ms)), ImGui::GetColorU32(ImVec4(1.0f, 0.45f, 0.40f, 0.45f)));
    const int n = int(values.size());
    const float step = (x1 - x0) / float(kSlots - 1);
    ImVec2 last;
    bool have = false;
    for (int i = 0; i < n; ++i) {
        const float x = x1 - step * float(n - 1 - i);
        if (values[i] <= 0) {
            have = false;
            continue;
        }
        const ImVec2 at(x, ys(values[i]));
        d->AddRectFilled(ImVec2(at.x - step * 0.5f + 1, at.y), ImVec2(at.x + step * 0.5f - 1, y1),
                         ImGui::GetColorU32(ImVec4(ui::kGold.x, ui::kGold.y, ui::kGold.z, 0.16f)));
        if (have) d->AddLine(last, at, ImGui::GetColorU32(ui::kGold), std::max(1.5f, h * 0.035f));
        last = at;
        have = true;
    }
    if (have) d->AddCircleFilled(last, std::max(2.5f, h * 0.05f), ImGui::GetColorU32(ui::kGoldBright), 12);
    // The scale, small, at the top left; the time span at the bottom right.
    char text[32];
    std::snprintf(text, sizeof(text), "%.0f ms", top);
    const float fs = ImGui::GetFontSize() * 0.72f;
    d->AddText(ImGui::GetFont(), fs, ImVec2(p.x + 6, p.y + 3), ImGui::GetColorU32(ui::kTextDim), text);
    const char *const span = "30 s";
    const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0.0f, span);
    d->AddText(ImGui::GetFont(), fs, ImVec2(p.x + w - ts.x - 6, p.y + h - ts.y - 3), ImGui::GetColorU32(ui::kTextDim), span);
}

// ------------------------------------------------------------------ the tabs

void tab_quick(const MenuModel &m, MenuChanges &c) {
    ui::section("THIS SESSION");
    ui::begin_card("quick");
    dlss5_toggle(m, c);
    ui::divider();
    framegen_controls(m, c, false);
    ui::divider();
    scaling_choice(m, c);
    picture_choice(m, c);
    if (m.hdr && m.windows_hdr_off)
        ui::warn("Windows HDR is off on this display. Press Win+Alt+B or turn on Use HDR in Windows Display settings.");
    ui::end_card();

    ui::section("SOUND");
    ui::begin_card("quick_sound");
    sound_volume(m, c);
    if (!m.audio) ui::note("The card's sound is off or not found (logs\\audio.log).");
    ui::end_card();

    ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y * 0.5f));
    const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    if (ImGui::Button("Close", ImVec2(half, ImGui::GetFrameHeight() * 1.15f))) c.close = true;
    ImGui::SameLine();
    if (ImGui::Button("Quit Glasir", ImVec2(half, ImGui::GetFrameHeight() * 1.15f))) c.quit = true;
}

void tab_dlss5(const MenuModel &m, MenuChanges &c) {
    Dlss5Settings d = m.dlss5_set;
    const Dlss5Settings defaults;
    const bool running = dlss5_running(m) && m.dlss5_w > 0;

    // State and cost.
    ui::section("STATUS");
    ui::begin_card("dlss5_status");
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = ImGui::GetFrameHeight(), r = ImGui::GetFontSize() * 0.28f;
        const ImVec4 dot = running ? kGreen : m.dlss5 && m.dlss5_state == "unavailable" ? ui::kAlert
                           : m.dlss5                                                     ? ui::kGold
                                                                                         : ui::kTextDim;
        ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + r, p.y + h * 0.5f), r, ImGui::GetColorU32(dot), 16);
        ImGui::Indent(r * 2 + ImGui::GetStyle().ItemInnerSpacing.x * 1.5f);
        dlss5_toggle(m, c);
        ImGui::Unindent(r * 2 + ImGui::GetStyle().ItemInnerSpacing.x * 1.5f);
    }
    if (running) {
        ui::badge(m.dlss5_pq ? "HDR10" : "SDR", m.dlss5_pq ? kBlue : ui::kText);
        char text[96];
        ImGui::SameLine();
        if (m.dlss5_w != m.dlss5_out_w || m.dlss5_h != m.dlss5_out_h)
            std::snprintf(text, sizeof(text), "%dx%d \xE2\x86\x92 %dx%d", m.dlss5_w, m.dlss5_h, m.dlss5_out_w, m.dlss5_out_h);
        else
            std::snprintf(text, sizeof(text), "%dx%d", m.dlss5_w, m.dlss5_h);
        ui::badge(text, ui::kText);
        ImGui::SameLine();
        ui::badge("F6", ui::kGold);
        if (m.dlss5_passes_now > 1) {
            ImGui::SameLine();
            std::snprintf(text, sizeof(text), "%d passes", m.dlss5_passes_now);
            ui::badge(text, ui::kGold);
        }
        const double fps = m.shown_fps >= 1 ? m.shown_fps : m.fps;
        const float frame_ms = fps >= 1 ? float(1000.0 / fps) : 0.0f;
        ImGui::PushFont(ui::bold_font(), ImGui::GetStyle().FontSizeBase * 1.1f);
        if (m.dlss5_ms > 0 && frame_ms > 0)
            std::snprintf(text, sizeof(text), "NR %.1f ms of a %.1f ms frame", m.dlss5_ms, frame_ms);
        else if (m.dlss5_ms > 0)
            std::snprintf(text, sizeof(text), "NR %.1f ms a frame", m.dlss5_ms);
        else
            std::snprintf(text, sizeof(text), "NR idle (a still picture)");
        ImGui::TextUnformatted(text);
        ImGui::PopFont();
        ui::tooltip("DLSS 5's GPU time per new game frame, against the time between frames shown. The graph covers "
                    "30 s; the red line is the frame's time.");
        sparkline(m.dlss5_history, frame_ms);
    } else if (m.dlss5 && m.dlss5_state == "on") {
        ui::note("Starting: the model loads (a second or two the first time).");
    } else if (!m.dlss5) {
        ui::note("Off. The settings below are kept for when it is on.");
    }
    ui::end_card();

    // Image: strength, the model, where and at what size it runs.
    ui::section("IMAGE");
    ui::begin_card("dlss5_image");
    ui::slider_reset("Strength", "##d5_strength", &d.intensity, 0, 100, 5, defaults.intensity, "%.2f", 100.0f,
                     "How much of DLSS 5's picture is shown: 1.00 the model's own, lower blends the capture back in. "
                     "Costs nothing.");
    ImGui::PushID("d5");
    int v = ui::choice("Style", {"Default", "Natural", "Cinematic"}, std::clamp(d.style, 0, 2), column(),
                       "The model's look (DLSSNR.Style). Switching restarts its history for a moment.",
                       {"The runtime's own look.", "Forces the Natural look.", "Forces the Cinematic look."});
    if (v >= 0) d.style = v;
    v = ui::choice("Model", {"Default", "Alternate"}, std::clamp(d.preset, 0, 1), column(),
                   "Which of the runtime's two models runs. Switching stops the picture for a moment.",
                   {"Render preset 0: the usual model.",
                    "Render preset 1: larger, changes the picture a little more, about 1.7x the GPU time."});
    if (v >= 0) d.preset = v;
    ui::divider();
    static constexpr int kScales[] = {100, 67, 58, 50};  // dlss5_stage.h's kDlss5Scale*
    int scale_at = -1;
    for (int i = 0; i < 4; ++i)
        if (kScales[i] == d.scale) scale_at = i;
    const char *const kScaleTip =
        "The size DLSS 5 works at; lower takes less GPU time and the picture stays sharp. A change stops the picture "
        "for a moment.";
    v = ui::choice("Resolution", {"Full", "Quality", "Balanced", "Perf."}, scale_at, column(), kScaleTip,
                   {"100 %: the picture's own size.", "67 %: a little less GPU time.", "58 %: less GPU time.",
                    "50 %: Performance, about half the GPU time."});
    if (v >= 0) d.scale = kScales[v];
    ui::slider_reset("Resolution scale", "##d5_scale", &d.scale, 50, 100, 1, defaults.scale, "%d %%", 0.0f, kScaleTip);
    if (running && (m.dlss5_w != m.dlss5_out_w || m.dlss5_h != m.dlss5_out_h)) {
        char text[96];
        std::snprintf(text, sizeof(text), "Working at %dx%d for a %dx%d picture.", m.dlss5_w, m.dlss5_h, m.dlss5_out_w,
                      m.dlss5_out_h);
        ui::note(text);
    }
    v = ui::choice("Hook point", {"After scaling", "Before scaling"}, m.enhance_first ? 1 : 0, column(),
                   "Where DLSS 5 runs: before or after the picture is scaled.",
                   {"On the picture at the screen's size, as in the classic engine.",
                    "On the capture at its own size, then scaled: less GPU time on a smaller capture."});
    if (v >= 0) c.enhance_first = v == 1;
    if (m.hdr || m.rtx_now) {
        ui::divider();
        v = ui::choice("HDR white", {"Auto", "Manual"}, d.white_auto ? 0 : 1, column(),
                       "The brightness DLSS 5 takes as white in HDR. The picture's brightness stays the console's.",
                       {"203 nits, lowered in dark scenes (to 64) so DLSS 5 sees shadows clearly.",
                        "A fixed white, set below."});
        if (v >= 0) d.white_auto = v == 0;
        if (!d.white_auto) {
            ui::slider_reset("HDR diffuse white", "##d5_white", &d.white, 203, 1000, 10, 203, "%d nits", 0.0f,
                             "Higher: DLSS 5 works on more of the highlights, and the rest looks darker to it. 203 "
                             "is Auto's in a normal scene.");
        }
    }
    ImGui::PopID();
    ui::end_card();

    // Look: what the model makes of the picture, and what Glasir keeps of it.
    ui::section("LOOK");
    ui::begin_card("dlss5_look");
    ui::slider_reset("Local tone", "##d5_tone", &d.local_tone, 0, 100, 5, defaults.local_tone, "%.2f", 100.0f,
                     "How much the model reworks brightness and contrast region by region. Lower keeps the game's "
                     "lighting.");
    ui::slider_reset("Structure", "##d5_structure", &d.structure, 0, 100, 5, defaults.structure, "%.2f", 100.0f,
                     "How much the model reworks fine structure and detail.");
    ui::slider_reset("Color strength", "##d5_color", &d.color, 0, 100, 5, defaults.color, "%.2f", 100.0f,
                     "How much of the model's colour change is kept. Lower keeps the game's colours, with the "
                     "model's light and detail.");
    ui::slider_reset("Temporal stability", "##d5_stability", &d.stability, 0, 100, 5, defaults.stability, "%.2f",
                     100.0f,
                     "Calms DLSS 5's flicker in dark scenes by keeping some of its earlier frames where the game's "
                     "picture is unchanged. Motion is not blurred.");
    ui::divider();
    ui::toggle("Character mask", &d.character_mask,
               "Lets the model find people, so Character / skin applies to them. Changes the rest slightly too.");
    ImGui::BeginDisabled(!d.character_mask);
    int skin = d.skin_independent ? d.skin : d.structure;
    // While skin follows Structure there is nothing to set here (nor to reset).
    ImGui::BeginDisabled(!d.skin_independent);
    if (ui::slider_reset("Character / skin", "##d5_skin", &skin, 0, 100, 5, defaults.skin,
                         d.skin_independent ? "%.2f" : "%.2f = Structure", 100.0f,
                         d.character_mask ? "How much the model reworks skin: 0 the least (no plastic look), 1 the "
                                            "model's own."
                                          : "Needs the Character mask: without it there is no skin to rework.") &&
        d.skin_independent)
        d.skin = skin;
    ImGui::EndDisabled();
    ui::toggle("Independent skin", &d.skin_independent,
               "On: skin keeps its own value. Off: skin follows Structure.");
    ImGui::EndDisabled();
    ui::divider();
    ui::toggle("UI correction", &d.ui_correction,
               "Keeps the HUD crisp: sharp edges still for about a second (text, icons, bars) are shown as the "
               "game drew them.");
    ImGui::PushID("d5look");
    v = ui::choice("Stack passes", {"1", "2", "3", "4"}, std::clamp(d.passes, 1, 4) - 1, column(),
                   "How many times the model runs on each frame, each on the last one's picture.",
                   {"One pass: the model as it is.", "Two passes: stronger, about twice the GPU time.",
                    "Three passes: stronger still, about three times the GPU time.",
                    "Four passes: the strongest, about four times the GPU time."});
    ImGui::PopID();
    if (v >= 0) d.passes = v + 1;
    if (d.passes > 1 && running && m.dlss5_passes_now < d.passes) {
        char text[96];
        std::snprintf(text, sizeof(text), "Only %d pass(es) could start.", m.dlss5_passes_now);
        ui::warn(text);
    }
    ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y * 0.25f));
    {
        Dlss5Settings fresh = defaults;
        fresh.white_auto = d.white_auto;
        fresh.white = d.white;
        fresh.preset = d.preset;
        fresh.scale = d.scale;
        fresh.intensity = d.intensity;
        const bool look_default = d.local_tone == fresh.local_tone && d.structure == fresh.structure &&
                                  d.color == fresh.color && d.stability == fresh.stability && d.skin == fresh.skin &&
                                  d.style == fresh.style &&
                                  d.character_mask == fresh.character_mask &&
                                  d.skin_independent == fresh.skin_independent &&
                                  d.ui_correction == fresh.ui_correction && d.passes == fresh.passes;
        ImGui::BeginDisabled(look_default);
        if (ImGui::Button("Reset the look", ImVec2(ImGui::GetContentRegionAvail().x, 0))) d = fresh;
        ImGui::EndDisabled();
        ui::tooltip("Puts every Look setting, and Style, back to its default.");
    }
    ui::end_card();
    if (!(d == m.dlss5_set)) c.dlss5_set = d;
}

void tab_frames(const MenuModel &m, MenuChanges &c) {
    ui::section("FRAME GENERATION");
    ui::begin_card("frames_fg");
    framegen_controls(m, c, true);
    ui::end_card();

    ui::section("SCALING");
    ui::begin_card("frames_scaling");
    scaling_choice(m, c);
    const bool upscaling = m.place_w > 0 && (m.place_w > m.video_w * 1.001 || m.place_h > m.video_h * 1.001);
    const bool target_larger = m.scale_to > 0 && m.video_h > 0 && m.scale_to > m.video_h * 1.001;
    if (m.scaling == 5) {
        ImGui::PushID("scaling");
        const int q = ui::choice("Quality", {"Low", "Medium", "High", "Ultra"}, std::clamp(m.scaling_quality, 0, 3),
                                 column(), "NVIDIA's model: a higher level is larger and takes more GPU time.",
                                 {"The smallest model: leaves the most GPU time for DLSS 5 and frame generation.",
                                  "A middle model: a good pick beside DLSS 5 or frame generation.",
                                  "A larger model: best without DLSS 5 or frame generation.",
                                  "The largest model: the most GPU time, for when nothing else runs."});
        ImGui::PopID();
        if (q >= 0) c.scaling_quality = q;
    }
    if (m.scaling == 3 || m.scaling == 4) {
        ui::note("Not in the native engine: ArtCNN and Anime4K are in engine.backend = classic. FSR 1 scales instead.");
    } else if (m.scaling == 2 && !m.vsr_ok && !m.vsr_why.empty() && (upscaling || target_larger)) {
        const std::string why = "RTX VSR cannot run here (" + m.vsr_why + "): FSR 1 scales instead.";
        ui::warn(why.c_str());
    } else if (m.scaling == 5 && !m.sr_ok && !m.sr_why.empty() && (upscaling || target_larger)) {
        const std::string why = "NVIDIA Super Resolution cannot run here (" + m.sr_why + "): FSR 1 scales instead.";
        ui::warn(why.c_str());
    } else if (m.place_w > 0 && m.place_w <= m.video_w && m.place_h <= m.video_h && m.scale_to <= 0)
        ui::note(m.place_w < m.video_w ? "Not used now: the capture is larger than the window, and is scaled down to "
                                         "it (Lanczos)."
                                       : "Not used now: the capture already fills the window.");
    const int sharpen = ui::choice("Sharpen", {"Off", "Low", "Medium", "High"}, std::clamp(m.sharpen, 0, 3), column(),
                                   "Sharpens the picture as it is shown, for next to no GPU time. It adds to FSR 1's "
                                   "own.",
                                   {"No sharpening pass.", "A light touch.", "Clearly crisper.",
                                    "The strongest: also brings up a game's grain."});
    if (sharpen >= 0) c.sharpen = sharpen;
    if (m.sharpen > 0) {
        const int method = ui::choice(
            "Sharpener", {"RCAS", "NIS", "Adaptive", "Luma Bilateral", "FineSharp"}, std::clamp(m.sharpen_method, 0, 4),
            column(), "Which sharpener runs Sharpen.",
            {"FSR 1's sharpener, the default; the only one that sharpens colour too.",
             "In the manner of NVIDIA Image Scaling: along edges, clean on diagonals; brightness only.",
             "Most on edges, held back from halos around text and a HUD; brightness only.",
             "Fine texture only, strong edges and colours left alone; brightness only.",
             "Brings up fine detail, then evens out thin lines and text; brightness only."});
        if (method >= 0) c.sharpen_method = method;
    }
    c.chroma = ui::chroma_toggle(m.chroma);
    const int aa = ui::choice(
        "Anti-Aliasing", {"Off", "FXAA", "SMAA 1x", "Temporal AA", "NVIDIA DLAA"}, int(m.antialiasing), column(),
        "Smooths jagged edges before scaling, even at 1:1. May soften game text.",
        {"Leave edges unchanged.", "FXAA 3.11 Quality at capture resolution.", "SMAA 1x traces edges in three passes.",
             "Estimates motion from captured frames to reduce shimmer. May leave trails on moving edges.",
             "RTX and the DLSS runtime, SDR only. Estimated motion and flat depth can cause trails."});
    if (aa >= 0) c.antialiasing = AntiAliasing(aa);
    if (m.antialiasing == AntiAliasing::Smaa) {
        const int preset = ui::choice(
            "SMAA Quality", {"Low", "Medium", "High", "Ultra"}, m.smaa_quality, column(),
            "Higher presets search farther along edges and can take more GPU time.",
            {"Short edge searches.", "Longer searches and more sensitive edge detection.",
             "Also handles diagonals and corners. The default.", "Longest searches, including faint edges."});
        if (preset >= 0) c.smaa_quality = preset;
    }
    ui::divider();
    static constexpr int kLines[] = {1440, 2160, 4320};
    if (m.scale_to > 0) g_state.supersample_lines = m.scale_to;
    bool on = m.scale_to > 0;
    if (ui::toggle("Supersample", &on,
                   "Scales to a size larger than the screen first, then down to it: smoother edges for more GPU "
                   "time. Off: scaled to the screen only.")) {
        int lines = g_state.supersample_lines;
        for (int i = 0; lines <= 0 && i < 3; ++i)
            if (kLines[i] > std::max(m.place_h, m.video_h) || i == 2) lines = kLines[i];
        c.scale_to = on ? lines : 0;
    }
    if (m.scale_to > 0) {
        int at = -1;
        for (int i = 0; i < 3; ++i)
            if (kLines[i] == m.scale_to) at = i;
        const int to = ui::choice("Scale to", {"1440p", "4K", "8K"}, at, column(),
                                  "The size the picture is scaled up to before it goes to the screen.",
                                  {"2560x1440: the lightest; supersamples a 1080p screen.",
                                   "3840x2160: supersamples a 1440p screen.",
                                   "7680x4320: the most GPU time. A scaling makes at most 4x the capture's size."});
        if (to >= 0) c.scale_to = kLines[to];
        if (m.scaling == 0)
            ui::note("Not used now: Lanczos goes straight to the screen. Pick FSR 1.");
        else if (m.video_h > 0 && m.scale_to <= m.video_h)
            ui::note("Not used now: the capture is as large as this size.");
    }
    ui::end_card();
}

void tab_display(const MenuModel &m, MenuChanges &c) {
    ui::section("DISPLAY");
    ui::begin_card("display");
    const int shown = ui::choice("Show as", {"Full screen", "Borderless", "Window"}, m.fullscreen ? 0 : m.borderless ? 1 : 2,
                                 column(), "How the picture's window is shown.",
                                 {"The screen is Glasir's alone.", "A window without a frame that fills the screen.",
                                  "An ordinary window with a frame, to move and size."});
    if (shown >= 0) c.show_as = shown;
    picture_choice(m, c);
    if (m.hdr || m.hdr_available) {
        // NVIDIA RTX Video HDR, on an NVIDIA GPU: the screen stays in HDR and an SDR signal is turned into HDR.
        const bool rtx_offered = m.live && m.picture == 2 && m.nvidia_gpu;
        bool rtx = m.rtx_hdr;
        if (rtx_offered &&
            ui::toggle("RTX HDR for SDR", &rtx,
                       "When the console sends SDR, NVIDIA RTX Video HDR turns it into HDR. Off: everything is "
                       "shown as HDR."))
            c.rtx_hdr = rtx;
        if (m.picture == 0) {
            ui::note(m.hdr ? "The console sends HDR." : "The console sends SDR.");
        } else if (rtx_offered && m.rtx_hdr && m.rtx_now) {
            const std::string why = "The console sends SDR. RTX Video HDR could not start here (" + m.rtx_why + ").";
            ui::note(m.rtx_state == "unavailable" ? why.c_str() : "The console sends SDR: shown in HDR by RTX Video HDR.");
        }
    }
    if (m.hdr && m.windows_hdr_off)
        ui::warn("Windows HDR is off on this display. Press Win+Alt+B or turn on Use HDR in Windows Display settings.");
    bool hud = m.hud;
    if (ui::toggle("Status HUD", &hud,
                   "A small strip in the top-left corner: SDR/HDR, fps, G-SYNC. F7 switches it while playing."))
        c.hud = hud;
    // NVIDIA Reflex's low latency mode, where the driver has it.
    if (m.reflex) {
        const int latency = ui::choice("NVIDIA Reflex", {"Off", "On", "Boost"}, std::clamp(m.low_latency, 0, 2), column(),
                                       "NVIDIA's low latency mode. It helps most with frame generation on a GPU with "
                                       "time to spare.",
                                       {"No low latency mode.",
                                        "Frames reach the screen a few milliseconds sooner and more evenly.",
                                        "As On, and keeps the GPU at full clock speed: more power and heat."});
        if (latency >= 0) c.low_latency = latency;
    }
    ui::end_card();

    ui::section("SOUND");
    ui::begin_card("sound");
    sound_volume(m, c);
    if (!m.audio) {
        ui::note("The card's sound is off or not found (logs\\audio.log).");
    } else {
        int boost = m.boost;
        if (ui::slider_reset("Boost", "##boost", &boost, 100, 400, 10, 100, "%d %%")) c.boost = boost;
        int delay = m.delay;
        if (ui::slider_reset("Audio delay", "##delay", &delay, 0, 500, 5, 0, "%d ms", 0.0f,
                             "Holds the sound back to match the picture."))
            c.delay = delay;
    }
    ui::end_card();
}

}  // namespace

void apply_style(float scale) { ui::apply_style(scale, 0.96f); }

void set_menu_tab(int tab) { g_state.tab = std::clamp(tab, 0, kTabs - 1); }
int menu_tab() { return g_state.tab; }

std::string picture_line(const MenuModel &m) {
    if (m.video_w <= 0 || m.video_h <= 0) return {};
    char text[200];
    std::snprintf(text, sizeof(text), "%dx%d", m.video_w, m.video_h);
    std::string out = text;
    std::string by = m.scaling_way;
    if (m.sharpen > 0)
        by += std::string(by.empty() ? "" : ", ") + kSharpenMethods[std::clamp(m.sharpen_method, 0, 4)] + "Sharpen " +
              kSharpenNames[std::min(m.sharpen, 3)];
    // In the order it happens: DLSS 5 on the capture before the scaling, or
    // on the scaled picture after it (with its resolution scale and passes).
    const bool dlss5 = dlss5_running(m);
    std::string d5 = ", DLSS 5";
    if (m.dlss5_set.scale < 100) d5 += " " + std::to_string(m.dlss5_set.scale) + "%";
    if (m.dlss5_set.passes > 1) d5 += " \xC3\x97" + std::to_string(m.dlss5_set.passes);
    if (dlss5 && m.enhance_first) out += d5;
    if (m.antialiasing == AntiAliasing::Dlaa)
        out += m.aa_failed ? ", DLAA unavailable (unfiltered)" : ", NVIDIA DLAA";
    if (m.antialiasing == AntiAliasing::Temporal)
        out += m.aa_failed ? ", Temporal AA unavailable" : ", Temporal AA";
    if (m.antialiasing == AntiAliasing::Fxaa) out += m.aa_failed ? ", FXAA unavailable" : ", FXAA";
    if (m.antialiasing == AntiAliasing::Smaa) {
        static constexpr const char *levels[] = {"Low", "Medium", "High", "Ultra"};
        out += m.aa_failed ? ", SMAA unavailable" : std::string(", SMAA 1x ") + levels[m.smaa_quality];
    }
    if (m.place_w > 0 && (std::abs(m.place_w - m.video_w) > 2 || std::abs(m.place_h - m.video_h) > 2)) {
        std::snprintf(text, sizeof(text), " \xE2\x86\x92 %dx%d", m.place_w, m.place_h);
        out += text;
    }
    if (!by.empty()) out += " (" + by + ")";
    if (dlss5 && !m.enhance_first) out += d5;
    return out;
}

std::string status_line(const MenuModel &m) {
    std::string out = m.rtx_now ? "SDR (RTX HDR)" : m.hdr ? "HDR" : "SDR";
    if (m.picture == 0) out += " (auto)";
    if ((m.hdr || m.rtx_now) && m.windows_hdr_off) out += "  \xC2\xB7  Windows HDR off";
    if (m.fps >= 1) {
        char text[64];
        if (m.framegen && m.framegen_now > 1 && m.shown_fps > m.fps * 1.2)
            std::snprintf(text, sizeof(text), "  \xC2\xB7  %.0f \xE2\x86\x92 %.0f fps", m.fps, m.shown_fps);
        else
            std::snprintf(text, sizeof(text), "  \xC2\xB7  %.0f fps", m.fps);
        out += text;
    }
    if (m.gsync == 1) out += "  \xC2\xB7  G-SYNC";
    out += "  \xC2\xB7  native";
    return out;
}

void draw_menu(const MenuModel &m, MenuChanges &c, float scale, bool opened) {
    ImGuiIO &io = ImGui::GetIO();
    const ImGuiStyle &style = ImGui::GetStyle();
    const float width = std::min(io.DisplaySize.x, std::max(io.DisplaySize.x * 0.30f, 580.0f * scale));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - width, 0));
    ImGui::SetNextWindowSize(ImVec2(width, io.DisplaySize.y));
    if (opened) ImGui::SetNextWindowFocus();
    ImGui::Begin("Glasir", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse);
    if (opened) ImGui::SetNavCursorVisible(true);
    // A faint gold edge on the panel's left.
    {
        const ImVec2 p = ImGui::GetWindowPos();
        ImGui::GetWindowDrawList()->AddLine(p, ImVec2(p.x, p.y + ImGui::GetWindowHeight()),
                                            ImGui::GetColorU32(ImVec4(ui::kGold.x, ui::kGold.y, ui::kGold.z, 0.35f)),
                                            std::max(1.0f, scale * 1.5f));
    }

    // Header: the name, the picture's way to the screen and its state.
    ImGui::PushFont(ui::bold_font(), style.FontSizeBase * 1.5f);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::kGold);
    ImGui::TextUnformatted("Glasir");
    ImGui::PopStyleColor();
    ImGui::PopFont();
    const std::string way = picture_line(m);
    if (!way.empty()) ui::note(way.c_str());
    ui::note(status_line(m).c_str());
    ImGui::Dummy(ImVec2(0, style.ItemSpacing.y * 0.2f));

    // The tabs; PageUp / PageDown or Ctrl+Left / Right move between them.
    int tab = std::clamp(g_state.tab, 0, kTabs - 1);
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsAnyItemActive()) {
        const bool ctrl = io.KeyCtrl;
        if (ImGui::IsKeyPressed(ImGuiKey_PageDown, false) || (ctrl && ImGui::IsKeyPressed(ImGuiKey_RightArrow, false)))
            tab = (tab + 1) % kTabs;
        if (ImGui::IsKeyPressed(ImGuiKey_PageUp, false) || (ctrl && ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false)))
            tab = (tab + kTabs - 1) % kTabs;
    }
    // The ring on the tab when the menu has just opened: the caller's opened, as for the focus above.
    const bool ring = tab != g_state.drawn_tab || opened;
    const int clicked = ui::tab_row("tabs", {"Quick", "DLSS 5", "Frame gen & scaling", "Display & sound"}, tab, ring);
    if (clicked >= 0) tab = clicked;
    const bool switched = tab != g_state.drawn_tab;
    g_state.tab = g_state.drawn_tab = tab;

    // The tab's page, scrolling between the tabs and the keys' line.
    static const char *const kKeys = "Tab/Esc close \xC2\xB7 PgUp/PgDn tabs \xC2\xB7 F6 DLSS 5 \xC2\xB7 F7 HUD "
                                     "\xC2\xB7 F8 frame gen \xC2\xB7 S shot \xC2\xB7 F9 report";
    const float keys_size = style.FontSizeBase * 0.85f * style.FontScaleMain;
    const float keys_h = ImGui::GetFont()->CalcTextSizeA(keys_size, FLT_MAX, ImGui::GetContentRegionAvail().x, kKeys).y;
    const float footer = keys_h + style.ItemSpacing.y * 1.5f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, style.ItemSpacing.y * 0.5f));
    ImGui::BeginChild("##page", ImVec2(0, -footer), ImGuiChildFlags_NavFlattened | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    if (switched) ImGui::SetScrollY(0);
    ImGui::PushID(tab);
    switch (tab) {
    case kQuick: tab_quick(m, c); break;
    case kDlss5: tab_dlss5(m, c); break;
    case kFrames: tab_frames(m, c); break;
    default: tab_display(m, c); break;
    }
    ImGui::PopID();
    ImGui::Dummy(ImVec2(0, style.ItemSpacing.y));
    ImGui::EndChild();

    ImGui::PushFont(nullptr, style.FontSizeBase * 0.85f);
    ui::note(kKeys);
    ImGui::PopFont();
    ImGui::End();
}

void draw_toast(const std::string &text, float alpha, float scale) {
    const ImGuiIO &io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.05f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.88f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * scale, 10.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##toast", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushFont(ui::bold_font(), ImGui::GetStyle().FontSizeBase * 1.25f);
    ImGui::PushTextWrapPos(io.DisplaySize.x * 0.5f);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::End();
    ImGui::PopStyleVar(4);
}

RECT draw_hud(const std::string &text, float scale, UINT width, UINT height) {
    // On the foreground draw list, not a window (as the classic HUD: a new
    // window is hidden on its first frame and sized a frame late).
    const float margin = 14.0f * scale;
    const float pad_x = 12.0f * scale, pad_y = 6.0f * scale;
    const float rounding = 7.0f * scale;
    ImFont *font = ImGui::GetFont();
    const float font_size = ImGui::GetStyle().FontSizeBase * 0.90f;
    const ImVec2 ts = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, text.c_str(), text.c_str() + text.size());
    const ImVec2 p0(margin, margin);
    const ImVec2 p1(margin + ts.x + pad_x * 2.0f, margin + ts.y + pad_y * 2.0f);
    ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
    bg.w = 0.68f;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(p0, p1, ImGui::ColorConvertFloat4ToU32(bg), rounding);
    dl->AddText(font, font_size, ImVec2(p0.x + pad_x, p0.y + pad_y),
                ImGui::ColorConvertFloat4ToU32(ImVec4(0.84f, 0.85f, 0.87f, 0.90f)), text.c_str(),
                text.c_str() + text.size());
    auto cx = [&](float v) { return LONG(std::clamp(int(std::lround(v)), 0, int(width))); };
    auto cy = [&](float v) { return LONG(std::clamp(int(std::lround(v)), 0, int(height))); };
    return RECT{cx(p0.x - 2.0f), cy(p0.y - 2.0f), cx(p1.x + 2.0f), cy(p1.y + 2.0f)};
}

}  // namespace glasir::native
