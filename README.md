# Glasir

**Your console, with PC graphics.**

[![Latest release](https://img.shields.io/github/v/release/Abhito/Glasir?label=download)](https://github.com/Abhito/Glasir/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/Abhito/Glasir/total)](https://github.com/Abhito/Glasir/releases)
![Windows 11](https://img.shields.io/badge/Windows-11-0078D4)
[![Licence: MIT](https://img.shields.io/badge/licence-MIT-green)](LICENSE)

Plug your PS5, Xbox Series or Switch 2 into a capture card and play it on
your Windows PC, with frame generation, DLSS 5 and AI upscaling applied live.
No calibration and no tweaking: pick your card and press **Play**.

**[⬇ Download Glasir](https://github.com/Abhito/Glasir/releases/latest)**
for Windows 11 · [How to install](#-installing)

> Made for console-only games, like **GTA VI** at launch on PS5 and Xbox
> Series, or **The Legend of Zelda: Ocarina of Time** on Switch 2: play them
> on your PC screen, smoother and sharper than the capture card shows them.

---

## 🚀 Three steps, no tweaking

**1. Pick your card.** Glasir finds the card, its sound and a mode that
suits your screen. Frame generation is on from the start, and DLSS 5 too on
an NVIDIA RTX 30, 40 or 50 series GPU.

![Glasir's window: the capture card, DLSS 5 and frame generation on one page](docs/images/launcher.png)

**2. Press Play.** The picture fills the screen. SDR or HDR is read from the
picture itself, and followed when the game changes it.

**3. Press `Tab` while you play** for the menu. Changes apply at once, and
the top lines say what is happening to the picture: here a 4K capture
scaled to a 1440p screen, sharpened, DLSS 5, in HDR, at 30 → 60 fps.

![Glasir's in-game menu over a game](docs/images/menu.jpg)

<details>
<summary>More of the window and the menu</summary>

The window's **Graphics** page, for what you set once:

![Glasir's Graphics page: DLSS 5, frame generation, scaling and sharpening](docs/images/launcher-graphics.png)

The menu's **Frame gen & scaling** tab, which says when a setting does
nothing as things are ("Not used now"):

![The menu's frame generation and scaling tab](docs/images/menu-frame-gen.png)

</details>

---

## ✨ Features

- **30 fps games, smooth at 60.** Frame generation on any GPU (NVIDIA, AMD
  or Intel), or NVIDIA Video Frame Generation on an RTX 40 or 50 series.
- **DLSS 5 neural rendering** on NVIDIA RTX 30, 40 and 50 series GPUs.
- **HDR that looks right from the start.** SDR or HDR is detected from the
  picture, with nothing to calibrate. RTX Video HDR can turn SDR games into
  HDR.
- **Sharper than the card sends it.** AI upscaling (NVIDIA Super Resolution,
  RTX Video Super Resolution), FSR 1, sharpening and supersampling.
- **Even frame pacing.** G-SYNC / FreeSync, and repeated frames from the card
  are dropped, so 30 fps stays an even 30.
- **Low-latency sound** from the card, with boost and lip-sync delay.
- **NVIDIA Reflex**, as an option.
- **Screenshots** (`s`, HDR too), **one-click updates** and **bug reports**
  (`F9`).
- **No other programs needed.** Glasir draws the picture with its own
  Direct3D 12 engine, full screen with G-SYNC kept on.

> [!NOTE]
> Frame generation makes motion smoother, not the game more responsive: the
> console still runs at its own rate, and the generated frames add a few
> milliseconds.
>
> It doubles the frame rate (2x). **3x and 4x** are provided as is and are
> not recommended: they cost more GPU time, add more delay, and more of what
> you see is made up. When they cannot hold, Glasir shows the highest
> multiple that does and the menu says so in red.

---

## 📋 Requirements

| | |
|---|---|
| **System** | Windows 11, 64-bit |
| **Capture card** | Any card Windows' own video capture can open. Others run in a basic mode (no frame generation), and Glasir says so. |
| **GPU** | Any DirectX 12 GPU. NVIDIA RTX 30/40/50 for DLSS 5, RTX 40/50 for NVIDIA Video Frame Generation. |
| **Screen** | A G-SYNC or FreeSync screen is best, but not needed. |

**Tested with** a PS5 and a Switch 2 (SDR and HDR), an AVerMedia Live Gamer
Ultra 2.1 and a StreamLine Mini+ GC311G2 (1080p60 SDR), an RTX 5070 Ti, and a
3440x1440 165 Hz G-SYNC HDR screen. AMD and Intel GPUs and other cards are
not tested yet: [reports are welcome](#-something-wrong).

---

## 📦 Installing

1. **[Download the latest Glasir](https://github.com/Abhito/Glasir/releases/latest)**
   (`Glasir-x.y.z.zip`, under "Assets").
2. **Unzip it** into a folder you can write to, e.g. `C:\Games\Glasir` (not
   Program Files).
3. **Start `Glasir.exe`.** On an RTX 30, 40 or 50 series GPU it offers to
   download DLSS 5 (about 250 MB).
4. **Pick your capture card and press Play.**

To remove Glasir, delete its folder. When a new version is out, Glasir's
window offers **Update Glasir**; your settings, screenshots and downloads
are kept.

<details>
<summary>What Glasir downloads, and updates</summary>

- **DLSS 5**, on an RTX 30, 40 or 50 series GPU: from
  [RHI's mirror](https://github.com/RankFTW/rhi-repo) and
  [NVIDIA DLSS](https://github.com/NVIDIA/DLSS). Say no and Glasir plays
  without it; its window still offers it later.
- **The classic engine** (System page), when you press Play with it:
  [mpv](https://github.com/zhongfly/mpv-winbuild),
  [ReShade](https://reshade.me) with add-on support, and DLSS 5's add-ons
  for it (DLSS5-Feeder and RenoDX-DLSS5).
- **Only if you ask for it**, after you accept NVIDIA's licences: NVIDIA
  Video Frame Generation and NVIDIA Super Resolution, one package from
  [NVIDIA's package index](https://pypi.nvidia.com/nvidia-vfx/) (about
  440 MB).

Each Glasir downloads the versions it was tested with, checked against their
SHA-256 (NVIDIA's DLLs also against NVIDIA's signature). If a version is no
longer offered, the newest takes its place. `engine\components.ini` says what
is installed; `Glasir.exe --setup` installs them again.

Updates come from [Glasir's releases](https://github.com/Abhito/Glasir/releases),
checked against GitHub's SHA-256. If anything goes wrong, the version you have
stays as it was. Glasir asks GitHub only when its window opens
(`[update] check = 0` in `glasir.ini` turns that off); `Glasir.exe --update`
updates from a command line.

</details>

---

## 🎮 Using it

The window's pages: **Play** (card, DLSS 5, frame generation), **Graphics**
(scaling, sharpening, Reflex), **Display & Sound** (window, screen, sound) and
**System** (engine, GPU, downloads, bug report). Everything is saved in
`glasir.ini`, where every key is explained.

To skip the window, switch off "Open this window when Glasir starts" (System
page) or start `Glasir.exe --play`. Hold **Shift** while starting to see it
again.

### Keys

| Key | What it does |
|---|---|
| `Tab` | The menu (`Esc` or `Tab` closes it) |
| `f`, double-click | Full screen on / off |
| `Up` / `Down`, mouse wheel | Volume |
| `m` | Mute |
| `Ctrl+Up` / `Ctrl+Down` | Audio boost (up to 400 %) |
| `[` / `]` | Audio delay -/+ 10 ms (lip sync) |
| `Ctrl+r` | Restart the sound (after changing the output device) |
| `F6` | DLSS 5 on / off |
| `F7` | Status HUD (SDR/HDR, fps, G-SYNC) |
| `F8` | Frame generation on / off |
| `F9` | Save a bug report |
| `s` | Screenshot |
| `Home` | ReShade's overlay (classic engine) |
| `q`, `Esc` | Quit |

### SDR and HDR

**Picture** (window and menu):

- **Automatic** (default): Glasir reads SDR or HDR from the picture and
  switches while you play, about a second after SDR shows up and about five
  after HDR.
- **SDR** or **HDR**: you choose. Use these if Automatic gets a game wrong
  (a console set to 5000 nits or more can read as SDR in very bright scenes;
  a dim, grey SDR scene can read as HDR). SDR also offers the card's 8-bit
  modes, often larger or faster.

HDR needs HDR on in Windows (Settings, Display). After a start with an
8-bit mode, changing Picture restarts the picture for a moment.

**RTX HDR for SDR** (NVIDIA RTX, Picture = HDR, off by default): the screen
stays in HDR and SDR games are turned into HDR by RTX Video HDR. Leave it off
for a console whose HDR Automatic takes for SDR.

### Scaling

A capture smaller than the screen (1080p on 1440p) is scaled up before
DLSS 5. Pick how under **Scaling**:

| Scaling | GPU | What it's like |
|---|---|---|
| Lanczos | any | Plain, the lightest |
| **AMD FSR 1** | any | Sharper edges |
| **Video super resolution** (VSR) | NVIDIA RTX, Intel | The GPU's video engine |
| **NVIDIA Super Resolution** | NVIDIA RTX | NVIDIA's AI model, with a Quality setting. An optional download |
| **ArtCNN** / **Anime4K** | any | Neural networks for fine detail / drawn styles. Classic engine only |

- **Sharpen** (Off, Low, Medium, High): sharpens the picture on any GPU for
  next to no GPU time. High also brings up a game's grain.
- **Enhanced Chroma Reconstruction** (native engine, on by default) uses
  brightness and colour edges to refine subsampled colour before RGB conversion,
  anti-aliasing and scaling. It applies to NV12 and P010 (4:2:0) and YUY2
  and UYVY (4:2:2). Switch it off in **Graphics** or **Tab → Frame gen & scaling**
  to use linear interpolation. In `[video]`, `chroma = hybrid` enables the
  feature and `chroma = linear` disables it.
- **Anti-Aliasing** (native engine, off by default) runs at capture resolution
  before scaling. In **Graphics** or **Tab → Frame
  gen & scaling**, choose **Off**, **FXAA** (FXAA 3.11 Quality, one pass),
  **SMAA 1x** (three passes), **Temporal AA** or
  **NVIDIA DLAA**. With SMAA selected, **SMAA Quality**
  offers Low, Medium, High (default) and Ultra. High and Ultra also search
  diagonals and handle corners. At 1:1, leave
  Supersample off and compare diagonal lines and game text. Spatial filters can
  soften game text. Glasir draws its own menu and HUD afterwards.
  In `glasir.ini`, set `antialiasing = off`, `fxaa`, `smaa`, `temporal` or `dlaa` under `[video]`.
  Set `smaa_quality` to `low`, `medium`, `high` or `ultra`.
  Temporal AA estimates motion from captured frames and blends matching
  detail before scaling. A still input or a new history starts unfiltered.
  The capture provides no game depth, camera jitter or motion vectors.
  Fast motion, scene changes and HUD transitions can leave trails or
  temporarily reduce filtering. This mode needs no NVIDIA runtime.
  NVIDIA DLAA uses the RTX driver's NGX Super Sampling feature at 1:1
  with the DLAA quality setting. It requires SDR and the optional
  `engine/nvngx_dlss.dll` from the native DLSS 5 download. DLSS 5 enhancement
  can stay off. Glasir estimates motion from video and supplies flat depth
  and zero jitter. Expect different results from in-game DLAA, including
  possible trails and softer text. If unavailable, the AA pass leaves the
  input unchanged and the menu reports the failure.
- **Supersample** (off by default): scales to 1440p, 4K or 8K first, then
  to the screen, for smoother edges at more GPU time.
- For the most real detail, capture **larger** than the screen (a 4K mode
  on a 1440p screen): Glasir scales it down and keeps thin lines whole.

<details>
<summary>More on scaling</summary>

- Where a scaling cannot run, FSR 1 takes its place.
- A capture of the screen's height needs no scaling.
- **Sharpen** is FSR 1's sharpening pass (RCAS); with FSR 1 it adds to it.
  With NVIDIA Super Resolution it sharpens the capture first. DLSS 5 keeps
  most of it.
- **NVIDIA Super Resolution**: Quality is Low, Medium (default), High or
  Ultra. A higher one takes more GPU time, which DLSS 5 and frame generation
  also need: if frame generation falls short of double, pick a lower one or
  FSR 1. Glasir's window offers the download ("Download it").
- **VSR's quality** (1 to 4, Auto) is the driver's setting: set it in the
  NVIDIA app (System, Video, Super resolution).
- **Supersample** helps most with FSR 1, a little with VSR, and next to none
  with ArtCNN, Anime4K or Lanczos. Glasir says "Not used" where it does
  nothing. It adds no detail the capture does not have. `glasir.ini`
  (`[video] scale_to`) also takes any even height from 480 to 4320.
- With the **classic engine**, G-SYNC does not run while NVIDIA's VSR does;
  pick another scaling there for G-SYNC. The native engine keeps it.

</details>

### Window modes

The menu's **Show as**: **Borderless** (default), **Full screen** (`f`) or
**Window**. Both full screen modes get Windows' Independent Flip, so they are
as fast as exclusive full screen. On an ultrawide screen the picture gets
black bars, which DLSS 5 and frame generation skip (native engine).

### More settings

<details>
<summary>Engines: native or classic</summary>

**Engine** (System page) picks what shows the picture:

- **Native (Direct3D 12)**, the default: Glasir's own engine, with every
  feature above and no other program to install. G-SYNC stays on, also with
  RTX VSR and RTX Video HDR.
- **Classic (mpv)**: mpv with ReShade's add-ons, as in Glasir up to 0.4.
  Adds ArtCNN and Anime4K, and plays cards that only offer DirectShow (Glasir
  uses it for those automatically when mpv is installed).

`Glasir.exe --engine classic` (or `native`) picks one for a single start.

With the classic engine, DLSS 5 also works on the black bars (more GPU time);
**Skip the black bars** (`[window] skip_black_bars = 1`) avoids that but can
stop frame generation reaching double on some PCs (see
[Troubleshooting](docs/TROUBLESHOOTING.md)).

</details>

<details>
<summary>NVIDIA Video Frame Generation's quality</summary>

With "Made by: NVIDIA" (RTX 40 or 50 series), **Quality** is Low, Medium
(default), High or **Auto**. Auto picks the largest model that keeps up and
changes it as the load changes, shown in the menu ("Auto: High"):

- It steps down within about a second when frames fall behind, and up after
  some seconds with time to spare.
- The first switch to a model pauses the picture for a moment while it loads.
- With DLSS 5 on it mostly stays at Medium or below. Where even Low cannot
  keep up, frame generation pauses.

</details>

<details>
<summary>NVIDIA Reflex</summary>

On an NVIDIA GPU, **NVIDIA Reflex** (Graphics page; the menu's Display &
sound tab; `[video] low_latency`) is Off (default), On, or Boost (On with the
GPU kept at full clock).

Measured with a test picture (not yet with a console): with frame generation
and without DLSS 5, frames reached the screen 2 to 5 ms sooner and were paced
evenly. With DLSS 5, or with neither, it made no difference. Boost did no
better than On.

</details>

<details>
<summary>Screenshots</summary>

`s` saves the picture as shown to `Screenshots\` (after scaling and DLSS 5,
without the menu or black bars): a PNG in SDR; in HDR a `.jxr` (Photos shows
it in HDR) and an SDR PNG for sharing.

</details>

<details>
<summary>Tuning DLSS 5</summary>

The menu's **DLSS 5** tab tunes it while you play: strength, model and
style, local tone, structure, colour, character mask and skin, UI correction
(keeps a still HUD sharp), passes and resolution scale. Saved in
`glasir.ini` (`[dlss5]`).

With the classic engine, use ReShade's overlay (`Home`): RenoDX-DLSS5 on the
Add-ons tab, DLSS5_Feed on the Home tab.

</details>

---

## 🩺 Something wrong?

See **[Troubleshooting](docs/TROUBLESHOOTING.md)** first (frame generation
not doubling, VRR, HDR, black bars).

To report a problem, press **`F9`** while it happens. Glasir saves a zip in
`Bug reports\` (logs, settings, GPU, drivers, screens, and pictures of the
frames on screen). [Open an issue](https://github.com/Abhito/Glasir/issues),
say what you saw, and attach it.

<details>
<summary>More about bug reports and logs</summary>

- The full frames are kept in `Captures\` (about 100 MB each time, never sent
  anywhere). Keep the folder the report names until the issue is closed.
- **Save a bug report** (System page) or `Glasir.exe --bug-report` saves one
  without frames. Your Windows user name is replaced by `%USERPROFILE%`.
- Logs are in `logs\`. The classic engine also logs to `engine\ReShade.log`
  and `engine\dlss5-feed.log`.

</details>

---

## 🛠 Building

Needs Visual Studio 2026 (or 2022) with "Desktop development with C++", and
CMake 3.25 or newer.

```
build.cmd                # Visual Studio 2026
build.cmd vs2022         # Visual Studio 2022
build.cmd package        # ... and the release zip, out\Glasir-x.y.z.zip
```

This builds, runs the tests and puts the app in `out\Glasir`. Third-party
programs are not in the repo:

```
out\Glasir\Glasir.exe --setup --no-dialogs   # DLSS 5's runtime (RTX 30/40/50) into out\Glasir\engine
out\Glasir\Glasir.exe --setup --no-dialogs --components mpv,reshade,dlss5   # the classic engine's
out\Glasir\Glasir.exe --list                 # the capture cards and their modes
```

`--components` takes `mpv`, `reshade`, `dlss5` (classic engine),
`dlss5-runtime` (native engine) and `vfg`. Setup installs the versions in
`src/app/components.json`; `--setup --newest` takes the newest instead.

Testing without a capture card (needs ffmpeg and Python):

```
python tools\native_smoke.py                 # the native engine: every check (a few minutes)
python tools\smoke_raw.py                    # the classic engine: NV12, a 30 fps game captured at 60
python tools\smoke_raw.py --format p010 --hdr
python tools\picture_check.py                # SDR, HDR and back while playing (--mode hdr: RTX HDR for SDR)
python tools\probe.py --set video.mode=hdr   # with a real card, in a small window
```

<details>
<summary>Making a release</summary>

To move to newer versions of mpv, ReShade or DLSS 5's parts first: run
`Glasir.exe --setup --newest` on a copy of the app folder, play with them
(SDR and HDR, DLSS 5, frame generation), then
`python tools\pin_components.py --engine COPY\engine` writes them into
`src/app/components.json`.

`build.cmd package` makes `out\Glasir-x.y.z.zip` (the version is set in the
root `CMakeLists.txt`). Publish it as an asset of a GitHub release tagged
`vx.y.z`; the update check finds the newest release's `Glasir-x.y.z.zip`
and GitHub's SHA-256 for it. `Glasir.exe --update-from Glasir-x.y.z.zip`
installs a zip from disk (to try one before publishing).

</details>

---

## 📄 Licence

- Glasir is under the [MIT licence](LICENSE).
- The frame generation code is under the [Mozilla Public License 2.0](LICENSES/MPL-2.0.txt):
  you can use it in any project, including closed-source ones, but changes
  to those files must stay public.
- Each source file says which one applies in its first line
  (`SPDX-License-Identifier:`).
- Third-party components and their licences:
  [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

## 🙏 Credits

Glasir is based on [MPV-SW-Capture](https://github.com/TyRaS-SW/MPV-SW-Capture)
by TyRaS-SW (MIT). Its WASAPI audio plugin is by
[z-er](https://github.com/z-er/MPV-SW-Capture) (MIT). DLSS 5 support uses
[DLSS5-Feeder](https://github.com/jlrouzies-fr/DLSS5-Feeder) by jlrouzies-fr
and RenoDX-DLSS5. Built on [mpv](https://mpv.io) and
[ReShade](https://reshade.me) by crosire.

## 🏷 Trademarks

Glasir is not affiliated with or endorsed by NVIDIA, AMD, Intel, Sony,
Nintendo, Microsoft, Rockstar Games, Take-Two Interactive, or the authors of
the projects above. DLSS, G-SYNC and RTX are trademarks of NVIDIA
Corporation; Grand Theft Auto and GTA are trademarks of Take-Two
Interactive; The Legend of Zelda is a trademark of Nintendo; other names
belong to their owners.
