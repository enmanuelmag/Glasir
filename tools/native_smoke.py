# SPDX-License-Identifier: MIT
"""End-to-end checks of the native engine (--engine native) without a capture card.

Pipes ffmpeg test patterns into Glasir.exe --engine native --input-raw (the
path a card's frames take), drives it over Glasir's IPC pipe (the native
engine answers a part of mpv's protocol: src/native/ipc_server.h) and checks
what it shows. Each check opens a 1280x720 window for a few seconds; nothing
takes the keyboard (keys are sent over IPC), and the window is looked at with
PrintWindow, never a copy of the screen.

    python tools/native_smoke.py                  # all of them
    python tools/native_smoke.py play colours     # some: play, hdr, switch, overlay, colours,
                                                  # seam, order, scaling, sharpen, framegen, fg_overlay, heap,
                                                  # dlss5, dlss5_tune, dlss5_scale, dlss5_look, dlss5_dark,
                                                  # dlss5_stable,
                                                  # menu_look, reflex, vsr, rtx, nvsr, vfg,
                                                  # nvidia_dlss5, bug_report

DLSS 5 is off in every check but dlss5 ([dlss5] enabled = auto would switch
it on with an RTX GPU and change the pictures the others compare).

play      NV12, YUY2, UYVY and P010 (SDR) play at the source's rate; clean exit
hdr       P010 HDR10: shown as HDR, the swap chain HDR10 where Windows HDR is on
switch    a P010 pattern that looks SDR, then HDR, then SDR (video.mode = auto),
          then the Picture choices: the picture follows, in one window and one
          swap chain
chroma    Enhanced reconstruction against a 4:4:4 reference, all four formats
colours   SDR screenshots of a still pattern in each format against ffmpeg's
          own conversion of the same frame (BT.709 limited)
overlay   the menu (Tab), the HUD (F7), a toast, and a screenshot (s): drawn
          (PrintWindow) and saved; the screenshot's files are removed after
seam      the test stage (GLASIR_NATIVE_TEST_STAGE=1, an enhancer that copies
          the picture and marks its corner green) runs on a still picture
          once: with the menu open (redrawn about 60 times a second) the
          stages do not run again; the mark is in the screenshot
order     a 640x360 capture in a 1280x720 window: the enhancer gets the
          window's size (upscale, enhance: the default) or the capture's
          (enhance_before_upscale), switched while playing
scaling   Lanczos, FSR 1, Sharpen (RCAS) and Supersample (scale_to), switched
          while playing, on a still 640x360 pattern in a 1280x720 window, SDR
          and P010 HDR10: valid pictures, Lanczos as PIL's, each as sharp as
          it should be against bilinear
dlaa      DLAA switching, fallback and moving edges in SDR and HDR10
aa        FXAA and SMAA at 1:1 and scaled, SDR and HDR, then back to Off
sharpen   the five sharpeners (video.sharpen_method: rcas, nis, adaptive,
          luma, finesharp; script-message glasir-sharpen-method) at Low,
          Medium and High on a still textured picture that Lanczos scales
          from 640x360 to 1280x720, SDR and HDR10 (mastered at 1000 nits),
          under the Direct3D 12 debug layer (GLASIR_D3D12_DEBUG=1): each
          sharper than off and Low < Medium < High, its colours kept, the
          method kept in glasir.ini; no errors; clean exits
framegen  fg_interp 2x on a 30 fps source with dedup: about 60 frames shown a
          second, every other one made in between; F8 switches it off and on
          while playing; 3x and 4x (provided as is, not recommended: as many
          as hold, at least 2x); the time between presents; clean exit
fg_overlay
          the overlay adds no presents of its own while the video moves: 2x
          frame generation on a 30 fps source shows ~60 a second with the menu
          open and with the HUD on (it was ~90: the overlay's frames went out
          between the video's), frame generation off ~30 with the menu open
heap      the Direct3D 12 debug layer with GPU-based validation on
          (GLASIR_D3D12_DEBUG=2, its messages in glasir.log): the menu open over a moving picture that FSR 1
          scales, frame generation off (the overlay drawn into a list the
          scaler's heap was bound on): no errors
dlss5     DLSS 5 (needs an RTX GPU and engine\nvngx_dlssnr.dll): on a still
          textured picture it changes it (against F6 off) without moving its
          levels, SDR and P010 HDR10 (highlights kept); on a moving one it runs
          once a frame with GPU time measured, F6 switches it off and on, both
          orders (its size follows), with 2x frame generation on a 30 fps
          source (~60 shown); the motion vectors of a pan (GLASIR_DLSS5_MV_LOG);
          the SDR pan with the Direct3D 12 debug layer on (GLASIR_D3D12_DEBUG=1):
          no errors; clean exit
dlss5_tune
          DLSS 5's tuning over IPC on a still picture (dedup's keepalives: it is
          made again with each change): intensity 0 is F6 off's picture, 50 about
          half of 100's change; preset 1 makes the feature again, and back; the
          HDR white point (Auto, then 300 and 1000 nits) changes the HDR
          picture, its highlights kept; the preset is kept in glasir.ini at
          once, intensity and the white point at the end (glasir.ini is put
          back after)
dlss5_scale
          DLSS 5's resolution scale on a moving 1920x1080 picture: 100 % against
          50 % (the model at 960x540, its change brought back to full size):
          the GPU time per frame falls, the pictures are valid, the presets
          (quality: 67 %) give their sizes, the menu's slider
          makes a new size only once it has held; then 50 % with the look
          controls, 2 stack passes and UI correction under the Direct3D 12
          debug layer (GLASIR_D3D12_DEBUG=1), SDR and HDR10: no errors; clean
          exits
dlss5_look
          DLSS 5's look over IPC on a still picture (every frame new: dedup off),
          SDR and P010 HDR10: local tone 0, structure 0, colour 0 and UI
          correction each bring the picture nearer the original; style natural
          and cinematic change it; the character mask with skin 0; a 50 %
          resolution scale changes it about as much as 100 %; 2 stack passes
          run two evaluates and change it; each picture valid, the levels kept
          but by a style or stacked passes; what is kept in glasir.ini (put
          back after); clean exits
dlss5_dark
          DLSS 5 on a dark P010 HDR10 scene (a true black band, a band at
          0.15 nits, dark texture around 1.4 nits, the capture's noise new
          each frame) under the Direct3D 12 debug layer (GLASIR_D3D12_DEBUG=1):
          HDR white Auto's governor brings the white down and holds it; the
          black and near-black bands keep their levels against F6 off (no grey
          floor), the dark texture is changed with its levels kept, and it
          flickers no more than the source (the spread of five screenshots);
          no D3D12 errors, clean exit. Then, to compare (not checked): the
          black guard off (GLASIR_DLSS5_BLACK_GUARD=0), the white fixed at
          515 nits (as before the governor), and both (as before)
dlss5_stable
          DLSS 5's temporal stability (dlss5.stability; dlss5.hlsl, Stabilize)
          at 0, 0.70 and 1.00, five frames in a row each
          (GLASIR_FRAMEGEN_CAPTURE_AFTER, 16-bit PQ; removed after), on dark
          HDR10 scenes: still without and with the capture's noise, the owner's
          dark game frame (Captures\20261213-221345-659\f01.png, read only, if
          there), a dark pan (4 px a frame: the motion vectors' sign) and a
          100-nit box moving 8 px a frame over a dark background (no trail):
          the flicker of shadows under 5 nits (frame-to-frame |diff|,
          temporal sd, sign flips; with noise, what DLSS 5 adds over the
          source's own, which stays) falls with stability, their level stays,
          the pan's too, no trail behind the box; GPU time of the resolve
          (user-data/glasir/dlss5-resolve-ms); then SDR, HDR10,
          50 % and 2 stack passes with stability under the Direct3D 12 debug
          layer (GLASIR_D3D12_DEBUG=1): no errors; clean exits
menu_look the menu at 1920x1080: each tab (glasir-menu-tab) drawn (PrintWindow);
          the captures go to %TEMP%\\glasir_menu_<tab>.png and are removed
          unless --keep
reflex    NVIDIA Reflex (an NVIDIA GPU; skipped elsewhere): started as boost,
          then off, on, boost and off again over IPC while 2x frame generation
          runs; the driver's word follows; still ~60 shown; clean exit
vsr       RTX VSR (video.scaling = vsr, an NVIDIA RTX GPU) on a still 640x360
          picture in a 1280x720 window, SDR and P010 HDR10: it scales (sharper
          than bilinear), with Supersample (then Lanczos down), and falls back
          to FSR 1 when switched away; one swap chain; clean exit
rtx       RTX Video HDR for SDR (Picture = HDR, video.rtx_hdr = 1): a P010
          pattern that looks SDR, then HDR, then SDR: SDR goes through RTX
          Video HDR on an HDR10 swap chain, HDR as it is; switched off and on
          over IPC; with VSR in the same pass; clean exit
nvsr      NVIDIA SR (video.scaling = nvidia; needs engine\nvidia-vfg): SDR and
          P010 HDR10, quality switched live, Supersample (Catmull-Rom to the
          window), its timings kept out of IPC; clean exit
vfg       NVIDIA Video Frame Generation (framegen.method = nvidia; needs
          engine\nvidia-vfg and an RTX 40/50): ~60 shown from 30, quality
          switched (auto picks), method switched live; clean exit
bug_report
          F9 (keypress F9, then script-message glasir-bug-report) with 2x frame
          generation on a 30 fps source, SDR and P010 HDR10: Captures\<date-time>
          gets f01-f05.png and the four between_*.png (16-bit where the swap
          chain is HDR10, else 8-bit), the real frames move, and the new
          Glasir-bug-report-*.zip in "Bug reports" has their JPEG pictures,
          glasir.ini and logs\glasir.log; GLASIR_FRAMEGEN_CAPTURE_AFTER saves
          frames without a report. Only the folders and zips the check made
          are removed after
nvidia_dlss5
          DLSS 5 with NVIDIA Video Frame Generation, then DLSS 5 with NVIDIA SR:
          both run, and Glasir ends with exit code 0 (0.4.0 crashed at exit
          where NGX was shared)
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile

import numpy as np
from PIL import Image

PIPE = r'\\.\pipe\glasir'
FFMPEG_FORMAT = {'nv12': 'nv12', 'p010': 'p010le', 'yuy2': 'yuyv422', 'uyvy': 'uyvy422'}
APP = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'out', 'Glasir')


class Ipc:
    def __init__(self, timeout=15, process=None):
        deadline = time.time() + timeout
        while True:
            try:
                self.pipe = open(PIPE, 'r+b', buffering=0)
                break
            except OSError:
                if time.time() > deadline or (process and process.poll() is not None):
                    raise
                time.sleep(0.1)
        self.rid = 0
        self.buf = b''

    def __call__(self, *command):
        self.rid += 1
        self.pipe.write((json.dumps({'command': list(command), 'request_id': self.rid}) + '\n').encode())
        while True:
            while b'\n' in self.buf:
                line, self.buf = self.buf.split(b'\n', 1)
                msg = json.loads(line)
                if msg.get('request_id') == self.rid:
                    return msg
            chunk = self.pipe.read(4096)
            if not chunk:
                raise OSError('pipe closed')
            self.buf += chunk

    def get(self, name):
        return self('get_property', name).get('data')

    def user(self, key):
        return self.get('user-data/glasir/' + key)

    def close(self):
        try:
            self.pipe.close()
        except OSError:
            pass


BASELINE = ['video.scaling=mpv', 'video.scaling_quality=medium', 'video.sharpen=off', 'video.sharpen_method=rcas',
            'video.scale_to=screen', 'video.antialiasing=off', 'video.chroma=linear',
            'video.rtx_hdr=0', 'video.low_latency=off', 'framegen.method=glasir', 'framegen.nvidia_quality=auto',
            'video.enhance_before_upscale=0', 'dlss5.intensity=100', 'dlss5.preset=default',
            'dlss5.hdr_white_nits=auto', 'dlss5.style=default', 'dlss5.local_tone=1', 'dlss5.structure=1',
            'dlss5.skin=0.45', 'dlss5.color=1', 'dlss5.character_mask=0', 'dlss5.skin_independent=1',
            'dlss5.ui_correction=0', 'dlss5.passes=1', 'dlss5.resolution_scale=100', 'dlss5.stability=0.7']


class Run:
    """Glasir.exe --engine native on an ffmpeg pattern."""

    def __init__(self, fmt='nv12', size='1280x720', fps=60, game_fps=30, sets=(), vf='', source=None, env=None,
                 inputs=None):
        self.width, self.height = (int(v) for v in size.split('x'))
        src = source or f'testsrc2=size={size}:rate={game_fps:g}'
        filters = f'fps={fps:g},' + (vf + ',' if vf else '') + f'format={FFMPEG_FORMAT[fmt]}'
        # inputs: ffmpeg's input arguments in place of the lavfi source (e.g. a picture looped).
        self.ffmpeg = subprocess.Popen(
            ['ffmpeg', '-hide_banner', '-loglevel', 'fatal', '-re'] + (inputs or ['-f', 'lavfi', '-i', src]) +
            ['-vf', filters, '-f', 'rawvideo', '-'], stdout=subprocess.PIPE)
        command = [os.path.join(APP, 'Glasir.exe'), '--engine', 'native', '--no-dialogs', '--input-raw', '-',
                   '--raw-format', fmt, '--set', f'capture.width={self.width}', '--set',
                   f'capture.height={self.height}', '--set', f'capture.fps={fps:g}', '--set', 'window.mode=windowed',
                   '--set', 'window.hud=0', '--set', 'dlss5.enabled=off']
        # What the checks switch over IPC is kept in glasir.ini: each run starts from the same settings.
        for s in BASELINE + list(sets):
            command += ['--set', s]
        self.glasir = subprocess.Popen(command, stdin=self.ffmpeg.stdout, env=dict(os.environ, **(env or {})))
        self.ffmpeg.stdout.close()
        self.ipc = Ipc(15, self.glasir)

    def finish(self):
        """Quits over IPC; returns Glasir's exit code (None if it had to be killed)."""
        try:
            self.ipc('quit')
        except (OSError, ValueError):
            pass
        self.ipc.close()
        try:
            code = self.glasir.wait(15)
        except subprocess.TimeoutExpired:
            self.glasir.kill()
            code = None
        self.ffmpeg.kill()
        # Windows may still hold the raw input open until ffmpeg exits.
        self.ffmpeg.wait(timeout=5)
        return code


def log_lines():
    path = os.path.join(APP, 'logs', 'glasir.log')
    if not os.path.exists(path):
        return []
    with open(path, encoding='utf-8-sig', errors='replace') as f:
        return [line.rstrip() for line in f]


def clean_exit(code):
    lines = log_lines()  # Glasir starts a new log each run (the last is glasir-previous.log)
    closed = any('native engine closed (code 0)' in line for line in lines)
    errors = [line for line in lines if ' error: ' in line or 'present failed' in line or 'GPU was lost' in line]
    for line in errors:
        print('   log: ' + line)
    return code == 0 and closed and not errors


# ------------------------------------------------------------------ PrintWindow

user32 = ctypes.WinDLL('user32', use_last_error=True)
gdi32 = ctypes.WinDLL('gdi32', use_last_error=True)


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [('biSize', wt.DWORD), ('biWidth', wt.LONG), ('biHeight', wt.LONG), ('biPlanes', wt.WORD),
                ('biBitCount', wt.WORD), ('biCompression', wt.DWORD), ('biSizeImage', wt.DWORD),
                ('biXPelsPerMeter', wt.LONG), ('biYPelsPerMeter', wt.LONG), ('biClrUsed', wt.DWORD),
                ('biClrImportant', wt.DWORD)]


def print_window(hwnd):
    """The window's client area as an RGB array, drawn by PrintWindow (flag 3), whatever covers it."""
    user32.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
    rect = wt.RECT()
    user32.GetClientRect(hwnd, ctypes.byref(rect))
    w, h = rect.right, rect.bottom
    user32.GetDC.restype = wt.HDC
    gdi32.CreateCompatibleDC.restype = wt.HDC
    gdi32.CreateCompatibleBitmap.restype = wt.HBITMAP
    gdi32.SelectObject.restype = wt.HGDIOBJ
    gdi32.SelectObject.argtypes = [wt.HDC, wt.HGDIOBJ]
    gdi32.CreateCompatibleBitmap.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int]
    gdi32.CreateCompatibleDC.argtypes = [wt.HDC]
    gdi32.GetDIBits.argtypes = [wt.HDC, wt.HBITMAP, wt.UINT, wt.UINT, ctypes.c_void_p, ctypes.c_void_p, wt.UINT]
    gdi32.DeleteObject.argtypes = [wt.HGDIOBJ]
    gdi32.DeleteDC.argtypes = [wt.HDC]
    user32.ReleaseDC.argtypes = [wt.HWND, wt.HDC]
    user32.PrintWindow.argtypes = [wt.HWND, wt.HDC, wt.UINT]
    screen = user32.GetDC(hwnd)
    dc = gdi32.CreateCompatibleDC(screen)
    bmp = gdi32.CreateCompatibleBitmap(screen, w, h)
    old = gdi32.SelectObject(dc, bmp)
    user32.PrintWindow(hwnd, dc, 3)
    info = BITMAPINFOHEADER()
    info.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    info.biWidth, info.biHeight, info.biPlanes, info.biBitCount = w, -h, 1, 32
    pixels = (ctypes.c_ubyte * (w * h * 4))()
    gdi32.GetDIBits(dc, bmp, 0, h, pixels, ctypes.byref(info), 0)
    gdi32.SelectObject(dc, old)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(dc)
    user32.ReleaseDC(hwnd, screen)
    return np.frombuffer(pixels, np.uint8).reshape(h, w, 4)[:, :, 2::-1].copy()


# ------------------------------------------------------------------ checks

def check_play(_):
    ok = True
    for fmt in ('nv12', 'yuy2', 'uyvy', 'p010'):
        r = Run(fmt, sets=['video.mode=sdr'])
        time.sleep(2)
        n0, t0, d0 = r.ipc.get('estimated-frame-number') or 0, time.time(), r.ipc.get('frame-drop-count')
        time.sleep(3)
        n1, t1, d1 = r.ipc.get('estimated-frame-number') or 0, time.time(), r.ipc.get('frame-drop-count')
        fps = (n1 - n0) / (t1 - t0)
        vp = r.ipc.get('video-params') or {}
        out = r.ipc.get('video-out-params') or {}
        cs, chains = r.ipc.user('colorspace'), r.ipc.user('swapchains')
        code = r.finish()
        good = (abs(fps - 30) < 4.5 and vp.get('w') == r.width and vp.get('pixelformat') ==
                {'nv12': 'nv12', 'p010': 'p010', 'yuy2': 'yuyv422', 'uyvy': 'uyvy422'}[fmt] and
                out.get('gamma') == 'bt.1886' and cs == 'RGB_FULL_G22_NONE_P709' and chains == 1 and d1 == d0 and
                clean_exit(code))
        print(f'  {fmt}: {fps:.1f} fps shown (30 new a second), {vp.get("w")}x{vp.get("h")} {vp.get("pixelformat")}, '
              f'{out.get("gamma")}, {cs}, swap chains {chains}, dropped {d0} while starting and {d1 - d0} after, exit {code}: '
              f'{"ok" if good else "FAIL"}')
        ok = ok and good
    return ok


def check_hdr(_):
    r = Run('p010', sets=['video.mode=hdr', 'video.rtx_hdr=0'])
    time.sleep(3)
    out = r.ipc.get('video-out-params') or {}
    signal, output, cs = r.ipc.user('signal'), r.ipc.user('output'), r.ipc.user('colorspace')
    windows_hdr, gsync, n = r.ipc.user('windows-hdr'), r.ipc.user('gsync'), r.ipc.get('estimated-frame-number')
    code = r.finish()
    want_out = 'hdr10' if windows_hdr == 'on' else 'sdr'
    good = signal == 'hdr' and out.get('gamma') == 'pq' and output == want_out and (n or 0) > 30 and clean_exit(code)
    print(f'  P010 as HDR: signal {signal}, gamma {out.get("gamma")}, swap chain {output} ({cs}), Windows HDR '
          f'{windows_hdr}, G-SYNC {gsync} (windowed), {n} frames, exit {code}: {"ok" if good else "FAIL"}')
    return good


def check_switch(a):
    each = a.each
    # The 10-bit pattern as SDR comes; "HDR" with white at 675 and the colours
    # a third as far from grey (tools/picture_check.py's pattern).
    pale = ("lutyuv=y='val*0.65+64':u='(val-512)*0.3+512':v='(val-512)*0.3+512'"
            f":enable='between(mod(t,{2 * each:g}),{each:g},{2 * each:g})'")
    r = Run('p010', sets=['video.mode=auto', 'video.auto_found=sdr', 'video.rtx_hdr=0'],
            vf='format=yuv420p10le,' + pale, env={'GLASIR_SIGNAL_LOG': '1'})
    changes = []
    start = time.time()
    windows_hdr = r.ipc.user('windows-hdr')
    menu = [(each * 2.2, 'hdr'), (each * 2.2 + 1.5, 'sdr'), (each * 2.2 + 3, 'auto')]
    while time.time() - start < each * 4 + 2:
        t = time.time() - start
        while menu and t >= menu[0][0]:
            print(f'  {t:5.1f} s  menu: Picture {menu[0][1]}')
            r.ipc('script-message', 'glasir-signal', menu.pop(0)[1])
        now = (r.ipc.user('signal'), r.ipc.user('output'), r.ipc.user('colorspace'))
        if not changes or changes[-1][1] != now:
            changes.append((t, now))
            print(f'  {t:5.1f} s  signal {now[0]}, swap chain {now[1]} ({now[2]})')
        time.sleep(0.2)
    chains, wins, pid = r.ipc.user('swapchains'), r.ipc.user('windows'), r.ipc.get('pid')
    code = r.finish()
    # The properties are read one at a time: a reading taken during a switch
    # can mix the two (gone at the next one), so only readings that lasted count.
    ends = [c[0] for c in changes[1:]] + [time.time() - start]
    changes = [c for c, end in zip(changes, ends) if end - c[0] >= 0.3]
    kinds = [c[1][0] for c in changes]
    collapsed = [k for i, k in enumerate(kinds) if i == 0 or kinds[i - 1] != k]
    want_out = 'hdr10' if windows_hdr == 'on' else 'sdr'
    outs_ok = all(c[1][1] == (want_out if c[1][0] == 'hdr' else 'sdr') for c in changes)
    # sdr, hdr (the signal), sdr (the signal), hdr, sdr (the menu), hdr (the signal, Automatic again).
    good = (collapsed[:6] == ['sdr', 'hdr', 'sdr', 'hdr', 'sdr', 'hdr'] and outs_ok and chains == 1 and
            wins == 1 and clean_exit(code))
    print(f'  pictures in order: {" -> ".join(collapsed)}; one window ({wins}), one swap chain ({chains}), '
          f'process {pid} throughout; exit {code}: {"ok" if good else "FAIL"}')
    return good


def check_colours(_):
    ok = True
    size = '1280x720'
    with tempfile.TemporaryDirectory() as tmp:
        for fmt in ('nv12', 'yuy2', 'uyvy', 'p010'):
            raw = os.path.join(tmp, f'bars.{fmt}')
            # The still frame, in the format, and ffmpeg's RGB of exactly it (BT.709, limited range).
            subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i',
                            f'smptehdbars=size={size}:rate=30', '-frames:v', '1', '-vf',
                            f'scale=out_color_matrix=bt709:out_range=tv,format={FFMPEG_FORMAT[fmt]}', '-f',
                            'rawvideo', raw], check=True)
            ref = os.path.join(tmp, f'ref_{fmt}.png')
            subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'rawvideo', '-pix_fmt',
                            FFMPEG_FORMAT[fmt], '-s', size, '-i', raw, '-vf',
                            'scale=in_color_matrix=bt709:in_range=tv:flags=bilinear+accurate_rnd+full_chroma_int,'
                            'format=rgb24', ref], check=True)
            r = Run(fmt, size=size, sets=['video.mode=sdr'],
                    source=f'smptehdbars=size={size}:rate=30',
                    vf='scale=out_color_matrix=bt709:out_range=tv')
            time.sleep(2)
            r.ipc('set_property', 'geometry', size)  # the picture 1:1, no scaling
            time.sleep(1)
            before = r.ipc.user('screenshots') or 0
            r.ipc('keypress', 's')
            deadline = time.time() + 10
            while (r.ipc.user('screenshots') or 0) == before and time.time() < deadline:
                time.sleep(0.2)
            files = r.ipc.user('screenshot') or []
            code = r.finish()
            png = [f for f in files if f.lower().endswith('.png')]
            if not png:
                print(f'  {fmt}: no screenshot ({r.ipc}): FAIL')
                ok = False
                continue
            got = np.asarray(Image.open(png[0]).convert('RGB'), np.float64)
            want = np.asarray(Image.open(ref).convert('RGB'), np.float64)
            for f in files:
                os.remove(f)
            if got.shape != want.shape:
                print(f'  {fmt}: screenshot {got.shape} vs {want.shape}: FAIL')
                ok = False
                continue
            diff = np.abs(got - want)
            # Away from the bars' edges (where chroma upsampling may differ by a pixel).
            edges = np.zeros(diff.shape[:2], bool)
            g = np.abs(np.diff(want.mean(axis=2), axis=1)) > 8
            edges[:, 1:] |= g
            edges[:, :-1] |= g
            g = np.abs(np.diff(want.mean(axis=2), axis=0)) > 8
            edges[1:, :] |= g
            edges[:-1, :] |= g
            flat = diff[~edges]
            good = flat.mean() < 1.5 and np.percentile(flat, 99.5) <= 4 and clean_exit(code)
            print(f'  {fmt}: screenshot vs ffmpeg: mean |diff| {flat.mean():.2f}, 99.5th percentile '
                  f'{np.percentile(flat, 99.5):.0f}, max {flat.max():.0f} (8-bit steps, away from edges); '
                  f'exit {code}: {"ok" if good else "FAIL"}')
            ok = ok and good
    return ok


def check_chroma_strokes():
    # Reflect about an even luma column so the left-sited chroma grid
    # maps onto itself. A plain flip of an even-width frame shifts it.
    size = '1280x720'
    y, x = np.indices((720, 1280))
    stroke = (x == 640) | (x == 641)
    luma = np.where(stroke, 80, 32).astype(np.uint8)
    chroma = np.stack((np.where(stroke, 104, 128), np.where(stroke, 224, 128)), axis=-1)
    pad = np.pad(chroma, ((0, 0), (1, 1), (0, 0)), mode='edge')
    half = (pad[:, :-2:2] + 2 * pad[:, 1:-1:2] + pad[:, 2::2]) / 4
    uv = np.rint((half[::2] + half[1::2]) / 2).reshape(360, 1280).astype(np.uint8)
    shots = []
    with tempfile.TemporaryDirectory() as tmp:
        for mirrored in (False, True):
            path = os.path.join(tmp, 'stroke.nv12')
            # Reflect whole CbCr pairs, never individual bytes.
            if mirrored:
                image = np.roll(luma[:, ::-1], 1, axis=1)
                pairs = np.roll(uv.reshape(360, 640, 2)[:, ::-1], 1, axis=1).reshape(360, 1280)
            else:
                image, pairs = luma, uv
            np.vstack((image, pairs)).tofile(path)
            r = Run(size=size, sets=['video.mode=sdr', 'framegen.enabled=0', 'video.chroma=hybrid'],
                    inputs=['-stream_loop', '-1', '-f', 'rawvideo', '-pixel_format', 'nv12',
                            '-video_size', size, '-framerate', '30', '-i', path],
                    env={'GLASIR_D3D12_DEBUG': '1'})
            try:
                time.sleep(1.5)
                r.ipc('set_property', 'geometry', size)
                time.sleep(1.5)
                shot = take_screenshot(r)
                if shot is None or shot.shape != (720, 1280, 3) or r.ipc.user('d3d12-errors') != 0:
                    return False
                shots.append(np.roll(shot[:, ::-1], 1, axis=1) if mirrored else shot)
            finally:
                code = r.finish()
            if not clean_exit(code):
                return False
    a, b = (shot[16:-16, 632:650] for shot in shots)
    difference = np.abs(a - b).max()
    print(f'  NV12 two-pixel stroke: mirror max {difference:.0f} RGB levels')
    return difference <= 6


def check_chroma(_):
    # Reference is full-resolution BT.709 Y'CbCr. Subsample to the existing
    # left-sited chroma grid with a 1:2:1 horizontal filter and, for 4:2:0,
    # average the two rows. The top half is a neutral luma-only control.
    size = '1280x720'
    y, x = np.indices((720, 1280))
    edge = (x + y // 2) % 64 < 32
    luma = np.where(edge, 160, 65).astype(np.uint8)
    chroma = np.stack((np.where(edge, 95, 155), np.where(edge, 167, 93)), axis=-1)
    chroma[:360] = 128
    pad = np.pad(chroma, ((0, 0), (1, 1), (0, 0)), mode='edge')
    half = (pad[:, :-2:2] + 2 * pad[:, 1:-1:2] + pad[:, 2::2]) / 4
    yy = (luma.astype(float) - 16) / 219
    u, v = ((chroma.astype(float) - 128) / 224).transpose(2, 0, 1)
    reference = 255 * np.clip(np.stack((yy + 1.5748 * v, yy - 0.187324 * u - 0.468124 * v,
                                       yy + 1.8556 * u), axis=-1), 0, 1)
    ok = True
    with tempfile.TemporaryDirectory() as tmp:
        for fmt in ('nv12', 'p010', 'yuy2', 'uyvy'):
            path = os.path.join(tmp, fmt + '.raw')
            if fmt in ('nv12', 'p010'):
                uv = np.rint((half[::2] + half[1::2]) / 2).reshape(360, 1280)
                raw = np.vstack((luma, uv))
                if fmt == 'p010':
                    raw = raw.astype('<u2') << 8
                else:
                    raw = raw.astype(np.uint8)
            else:
                raw = np.empty((720, 2560), dtype=np.uint8)
                u, v = np.rint(half).transpose(2, 0, 1).astype(np.uint8)
                if fmt == 'yuy2':
                    raw[:, 0::4], raw[:, 1::4], raw[:, 2::4], raw[:, 3::4] = luma[:, ::2], u, luma[:, 1::2], v
                else:
                    raw[:, 0::4], raw[:, 1::4], raw[:, 2::4], raw[:, 3::4] = u, luma[:, ::2], v, luma[:, 1::2]
            raw.tofile(path)
            r = Run(fmt, size=size, sets=['video.mode=sdr', 'framegen.enabled=0', 'video.chroma=linear'],
                    inputs=['-stream_loop', '-1', '-f', 'rawvideo', '-pixel_format', FFMPEG_FORMAT[fmt],
                            '-video_size', size, '-framerate', '30', '-i', path],
                    env={'GLASIR_D3D12_DEBUG': '1'})
            try:
                time.sleep(1.5)
                r.ipc('set_property', 'geometry', size)
                shots = []
                for mode in ('linear', 'hybrid', 'linear'):
                    r.ipc('script-message', 'glasir-chroma', mode)
                    if not wait_for(r, 'chroma', mode):
                        return False
                    time.sleep(1)
                    shot = take_screenshot(r)
                    if shot is None or shot.shape != reference.shape:
                        return False
                    shots.append(shot)
                baseline, enhanced, restored = shots
                region = np.s_[380:-12, 12:-12]
                before = np.abs(baseline[region] - reference[region]).mean()
                after = np.abs(enhanced[region] - reference[region]).mean()
                neutral = np.array_equal(baseline[:340], enhanced[:340])
                reset = np.array_equal(baseline, restored)
                errors = r.ipc.user('d3d12-errors')
            finally:
                code = r.finish()
            good = after < before and neutral and reset and errors == 0 and clean_exit(code)
            print(f'  {fmt}: RGB MAE {before:.3f} -> {after:.3f}, neutral {neutral}, '
                  f'linear restored {reset}, D3D12 errors {errors}: {"ok" if good else "FAIL"}')
            ok = ok and good
    return check_chroma_strokes() and ok


def check_overlay(_):
    r = Run('nv12', sets=['video.mode=sdr'], source='smptehdbars=size=1280x720:rate=30')
    time.sleep(2)
    hwnd = int(r.ipc.get('window-id'))
    plain = print_window(hwnd)
    w = plain.shape[1]
    results = []

    r.ipc('keypress', 'TAB')
    time.sleep(1.0)
    menu_state, menu_frames = r.ipc.user('menu'), r.ipc.user('menu-frames')
    with_menu = print_window(hwnd)
    right = slice(int(w * 0.75), w)
    menu_change = np.abs(with_menu[:, right].astype(int) - plain[:, right].astype(int)).mean()
    left_change = np.abs(with_menu[:, :int(w * 0.6)].astype(int) - plain[:, :int(w * 0.6)].astype(int)).mean()
    r.ipc('keypress', 'TAB')
    time.sleep(0.5)
    results.append(('menu (Tab)', menu_state == 'open' and (menu_frames or 0) > 10 and menu_change > 10 and
                    left_change < 3 and r.ipc.user('menu') == 'closed',
                    f'{menu_state}, drawn on {menu_frames} frames, right quarter changed by {menu_change:.1f}, '
                    f'the rest {left_change:.1f}'))

    time.sleep(2.0)  # the menu's closing toast-free
    r.ipc('keypress', 'F7')
    time.sleep(2.0)  # past the "HUD on" toast
    hud_frames = r.ipc.user('hud-frames')
    with_hud = print_window(hwnd)
    corner = (slice(0, 60), slice(0, int(w * 0.35)))
    hud_change = np.abs(with_hud[corner].astype(int) - plain[corner].astype(int)).mean()
    r.ipc('keypress', 'F7')
    time.sleep(0.3)
    results.append(('HUD (F7)', (hud_frames or 0) >= 2 and hud_change > 5 and r.ipc.user('hud') == '0',
                    f'drawn on {hud_frames} frames, corner changed by {hud_change:.1f}'))

    r.ipc('script-message', 'glasir-toast', 'Native smoke test', '3000')
    time.sleep(0.4)
    with_toast = print_window(hwnd)
    top = (slice(0, int(plain.shape[0] * 0.12)), slice(int(w * 0.4), int(w * 0.6)))
    toast_change = np.abs(with_toast[top].astype(int) - plain[top].astype(int)).mean()
    results.append(('toast', r.ipc.user('toast') == 'Native smoke test' and toast_change > 5,
                    f'top centre changed by {toast_change:.1f}'))
    time.sleep(3)

    before = r.ipc.user('screenshots') or 0
    r.ipc('keypress', 's')
    deadline = time.time() + 10
    while (r.ipc.user('screenshots') or 0) == before and time.time() < deadline:
        time.sleep(0.2)
    files = r.ipc.user('screenshot') or []
    shot_ok, detail = False, 'none saved'
    for f in files:
        if f.lower().endswith('.png') and os.path.exists(f):
            im = Image.open(f)
            arr = np.asarray(im.convert('RGB'))
            shot_ok = im.size == (r.width, r.height) and arr.std() > 20
            detail = f'{os.path.basename(f)} {im.size[0]}x{im.size[1]}, std {arr.std():.0f}'
    for f in files:
        if os.path.exists(f):
            os.remove(f)
    results.append(('screenshot (s)', shot_ok, detail + f'; {len(files)} file(s) written and removed'))

    code = r.finish()
    results.append(('exit', clean_exit(code), f'code {code}'))
    for name, good, detail in results:
        print(f'  {name}: {detail}: {"ok" if good else "FAIL"}')
    return all(good for _, good, _ in results)


def take_screenshot(r):
    """Asks for a screenshot (s) and returns its PNG as an RGB array (None if none); removes its files."""
    before = r.ipc.user('screenshots') or 0
    r.ipc('keypress', 's')
    deadline = time.time() + 10
    while (r.ipc.user('screenshots') or 0) == before and time.time() < deadline:
        time.sleep(0.1)
    if (r.ipc.user('screenshots') or 0) == before:
        return None
    files = r.ipc.user('screenshot') or []
    arr = None
    for f in files:
        if f.lower().endswith('.png') and os.path.exists(f):
            arr = np.asarray(Image.open(f).convert('RGB'), np.float64)
    for f in files:
        if os.path.exists(f):
            os.remove(f)
    return arr


def wait_for(r, key, want, timeout=5):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if r.ipc.user(key) == want:
            return True
        time.sleep(0.1)
    return False


def sharpness(img):
    """Mean |Laplacian| of the luma: larger is sharper (detail and edges)."""
    y = img @ np.array([0.2126, 0.7152, 0.0722])
    lap = 4 * y[1:-1, 1:-1] - y[:-2, 1:-1] - y[2:, 1:-1] - y[1:-1, :-2] - y[1:-1, 2:]
    return float(np.abs(lap).mean())


STILL = 'testsrc2=size={size}:rate=30,loop=loop=-1:size=1:start=0'  # its first frame, for ever


def check_seam(_):
    r = Run('nv12', sets=['video.mode=sdr', 'frames.dedup=1'], source='smptehdbars=size=1280x720:rate=30',
            env={'GLASIR_NATIVE_TEST_STAGE': '1'})
    time.sleep(2.5)
    runs0, test0, shown0 = r.ipc.user('stage-runs'), r.ipc.user('test-runs'), r.ipc.user('presented')
    keep0 = r.ipc.user('keepalives')
    r.ipc('keypress', 'TAB')
    time.sleep(2.0)
    runs1, test1, shown1 = r.ipc.user('stage-runs'), r.ipc.user('test-runs'), r.ipc.user('presented')
    keep1, menu_frames = r.ipc.user('keepalives'), r.ipc.user('menu-frames')
    r.ipc('keypress', 'TAB')
    time.sleep(0.5)
    shot = take_screenshot(r)
    test_input = r.ipc.user('test-input')
    code = r.finish()
    mark = shot is not None and shot[4:80, 4:80].mean(axis=(0, 1)).tolist()
    green = bool(mark) and mark[1] > 200 and mark[0] < 60 and mark[2] < 60
    redraws = (shown1 or 0) - (shown0 or 0)
    good = ((test0 or 0) >= 1 and runs1 == runs0 and test1 == test0 and redraws > 40 and (menu_frames or 0) > 40 and
            (keep1 or 0) > (keep0 or 0) and green and test_input == '1280x720' and clean_exit(code))
    print(f'  test stage ran {test0} time(s) on the still picture; menu open 2 s: {redraws} presents, {menu_frames} menu '
          f'frames, {(keep1 or 0) - (keep0 or 0)} keepalives, stage runs {runs0} -> {runs1}; mark in the screenshot '
          f'{"green" if green else mark}; enhancer input {test_input}; exit {code}: {"ok" if good else "FAIL"}')
    return good


def check_order(_):
    r = Run('nv12', size='640x360', sets=['video.mode=sdr'], source='smptehdbars=size=640x360:rate=30',
            env={'GLASIR_NATIVE_TEST_STAGE': '1'})
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1280x720')
    time.sleep(1.5)
    order0, input0 = r.ipc.user('order'), r.ipc.user('test-input')
    shot0 = take_screenshot(r)
    r.ipc('script-message', 'glasir-order', 'enhance-first')
    time.sleep(1.0)
    order1, input1 = r.ipc.user('order'), r.ipc.user('test-input')
    shot1 = take_screenshot(r)
    r.ipc('script-message', 'glasir-order', 'upscale-first')
    time.sleep(1.0)
    order2, input2 = r.ipc.user('order'), r.ipc.user('test-input')
    code = r.finish()

    def mark(shot):  # the green corner's side in the screenshot (pixels)
        if shot is None:
            return 0
        g = (shot[:, :, 1] > 200) & (shot[:, :, 0] < 60) & (shot[:, :, 2] < 60)
        return int(g[:, :200].any(axis=0).sum()) if g.any() else 0

    m0, m1 = mark(shot0), mark(shot1)
    good = (order0 == 'upscale,enhance,framegen' and input0 == '1280x720' and
            order1 == 'enhance,upscale,framegen' and input1 == '640x360' and
            order2 == 'upscale,enhance,framegen' and input2 == '1280x720' and
            abs(m0 - 90) <= 3 and abs(m1 - 90) <= 4 and clean_exit(code))
    print(f'  {order0}: enhancer input {input0}, mark {m0} px; {order1}: input {input1}, mark {m1} px '
          f'(45 scaled up); back: {order2}, {input2}; exit {code}: {"ok" if good else "FAIL"}')
    return good


def check_scaling(_):
    ok = True
    size = '640x360'
    with tempfile.TemporaryDirectory() as tmp:
        ref_png = os.path.join(tmp, 'still.png')
        subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i',
                        STILL.format(size=size), '-frames:v', '1', '-vf',
                        'scale=out_color_matrix=bt709:out_range=tv,format=nv12,'
                        'scale=in_color_matrix=bt709:in_range=tv:flags=bilinear+accurate_rnd+full_chroma_int,'
                        'format=rgb24', ref_png], check=True)
        src = Image.open(ref_png).convert('RGB')
        bilinear = np.asarray(src.resize((1280, 720), Image.BILINEAR), np.float64)
        pil_lanczos = np.asarray(src.resize((1280, 720), Image.LANCZOS), np.float64)
        for kind in ('sdr', 'hdr'):
            fmt = 'nv12' if kind == 'sdr' else 'p010'
            sets = ['video.mode=' + kind, 'video.rtx_hdr=0', 'video.scaling=mpv', 'video.sharpen=off',
                    'video.scale_to=screen']
            r = Run(fmt, size=size, sets=sets, source=STILL.format(size=size),
                    vf='scale=out_color_matrix=bt709:out_range=tv')
            time.sleep(1.5)
            r.ipc('set_property', 'geometry', '1280x720')
            time.sleep(1.5)
            steps = [('Lanczos', [('glasir-scaling', 'mpv')], 'Lanczos'),
                     ('FSR 1', [('glasir-scaling', 'fsr')], 'FSR 1'),
                     ('FSR 1 + Sharpen high', [('glasir-sharpen', '3')], 'FSR 1'),
                     ('FSR 1 + Supersample 4K', [('glasir-sharpen', '0'), ('glasir-target', '2160')], 'FSR 1 to 2560x1440'),
                     ('Lanczos + Sharpen medium', [('glasir-target', 'screen'), ('glasir-scaling', 'mpv'),
                                                   ('glasir-sharpen', '2')], 'Lanczos')]
            shots = {}
            for name, messages, way in steps:
                for m, v in messages:
                    r.ipc('script-message', m, v)
                time.sleep(0.8)
                got_way = r.ipc.user('scaling-way') or ''
                shot = take_screenshot(r)
                valid = shot is not None and shot.shape == (720, 1280, 3) and shot.mean() > 20 and shot.std() > 20
                shots[name] = shot
                sharp = sharpness(shot) if valid else 0
                line = f'  {kind} {name}: way "{got_way}", sharpness {sharp:.2f} (bilinear {sharpness(bilinear):.2f})'
                good = valid and got_way.startswith(way)
                if kind == 'sdr' and name == 'Lanczos' and valid:
                    d = np.abs(shot - pil_lanczos)[8:-8, 8:-8]
                    line += f', vs PIL Lanczos mean |diff| {d.mean():.2f}'
                    good = good and d.mean() < 2.0
                print(line + (': ok' if good else ': FAIL'))
                ok = ok and good
            code = r.finish()
            s = {k: sharpness(v) if v is not None else 0 for k, v in shots.items()}
            order_ok = (s['Lanczos'] > (sharpness(bilinear) if kind == 'sdr' else 0) and
                        # FSR 1 against Lanczos: a little sharper on SDR, a little softer on
                        # PQ values once tone-mapped (EASU is tuned for gamma)
                        s['FSR 1'] > s['Lanczos'] * 0.9 and s['FSR 1 + Sharpen high'] > s['FSR 1'] * 1.05 and
                        # Sharpen shows less once PQ is tone-mapped for the screenshot
                        s['Lanczos + Sharpen medium'] > s['Lanczos'] * (1.03 if kind == 'sdr' else 1.01) and
                        s['FSR 1 + Supersample 4K'] > 0)
            good = order_ok and clean_exit(code)
            print(f'  {kind}: sharper in order (bilinear < Lanczos ~ FSR 1 < FSR 1 + Sharpen; Lanczos < Lanczos + '
                  f'Sharpen); exit {code}: {"ok" if good else "FAIL"}')
            ok = ok and good
    return ok


SHARPENERS = ('rcas', 'nis', 'adaptive', 'luma', 'finesharp')


def check_smaa_pq():
    # A moderate-contrast diagonal mastered to PQ. High's SDR threshold
    # misses this edge. The flat bands must remain unchanged.
    size = '1280x720'
    pattern = ("nullsrc=size=1280x720:rate=30,geq=lum='if(gt(Y,H/4+X*H/(2*W)),128,93)':"
               "cb=128:cr=128,loop=loop=-1:size=1:start=0")
    r = Run('p010', size=size, sets=['video.mode=hdr', 'framegen.enabled=0'],
            source=pattern, vf=HDR10_MASTER, env={'GLASIR_D3D12_DEBUG': '1'})
    try:
        time.sleep(1.5)
        r.ipc('set_property', 'geometry', size)
        time.sleep(1.5)
        base = take_screenshot(r)
        r.ipc('script-message', 'glasir-antialiasing', 'smaa')
        changed = wait_for(r, 'antialiasing', 'smaa')
        time.sleep(0.6)
        shot = take_screenshot(r)
        good = changed and base is not None and shot is not None and base.shape == shot.shape == (720, 1280, 3)
        if good:
            margin = 144
            before = sharpness(base[margin:-margin])
            after = sharpness(shot[margin:-margin])
            delta = np.abs(shot - base)
            flat = max(delta[:margin].max(), delta[-margin:].max())
            good = 0 < after < before and flat == 0
            print(f'  hdr medium contrast SMAA: diagonal {before:.4f} -> {after:.4f}, flat max {flat:.1f}')
        errors = r.ipc.user('d3d12-errors')
    finally:
        code = r.finish()
    print(f'  hdr medium contrast: D3D12 errors {errors}, exit {code}')
    return good and errors == 0 and clean_exit(code)


def check_dlaa(_):
    return all(check_dlaa_mode(kind) for kind in ('sdr', 'hdr'))


def check_dlaa_mode(kind):
    # The runtime is optional. Test the fallback too, with a still frame so
    # that a mode change has to redraw the picture even with deduplication.
    size = '1280x720'
    hdr = kind == 'hdr'
    r = Run('p010' if hdr else 'nv12', size=size,
            sets=['video.mode=' + kind, 'framegen.enabled=0', 'frames.dedup=1'],
            source=STILL.format(size=size), vf=HDR10_MASTER if hdr else '',
            env={'GLASIR_D3D12_DEBUG': '1'})
    try:
        time.sleep(1.5)
        r.ipc('set_property', 'geometry', size)
        time.sleep(1.5)
        shots = []
        for mode in ('off', 'dlaa', 'smaa', 'dlaa', 'off'):
            r.ipc('script-message', 'glasir-antialiasing', mode)
            if not wait_for(r, 'antialiasing', mode):
                return False
            time.sleep(1)
            shot = take_screenshot(r)
            if shot is None or shot.shape != (720, 1280, 3):
                return False
            shots.append((shot, r.ipc.user('antialiasing-failed')))
        errors = r.ipc.user('d3d12-errors')
    finally:
        code = r.finish()
    base = shots[0][0]
    good = np.array_equal(base, shots[-1][0]) and not shots[2][1] and not np.array_equal(base, shots[2][0])
    # A single deduplicated frame has no history. DLAA passes the first frame through.
    for shot, failed in (shots[1], shots[3]):
        if failed is None:
            return False
        if failed:
            good = good and np.array_equal(base, shot)
        else:
            expected = 'HDR10' if hdr else 'SDR'
            good = good and any('NVIDIA DLAA evaluated' in line and f'({expected},' in line
                                for line in log_lines())
    print(f'  {kind} DLAA unavailable {shots[1][1]}, restored Off {np.array_equal(base, shots[-1][0])}, '
          f'D3D12 errors {errors}, exit {code}')
    if not (good and shots[1][1] == shots[3][1] and errors == 0 and clean_exit(code)):
        return False
    return shots[1][1] or check_dlaa_motion(kind)


def check_dlaa_motion(kind):
    # The first frame bypasses the resolve. Move a shallow diagonal by whole
    # rows and align the screenshots before comparing, so translation alone
    # cannot pass the test. The outer bands should remain exactly flat.
    size = '1280x720'
    hdr = kind == 'hdr'
    pattern = ("nullsrc=size=1280x720:rate=30,geq=lum='if(gt(Y,H/4+X*H/(2*W)+mod(N,24)),220,24)':"
               "cb=128:cr=128")
    r = Run('p010' if hdr else 'nv12', size=size, fps=30, source=pattern,
            sets=['video.mode=' + kind, 'framegen.enabled=0', 'frames.dedup=0'],
            vf=HDR10_MASTER if hdr else 'scale=out_color_matrix=bt709:out_range=tv',
            env={'GLASIR_D3D12_DEBUG': '1'})
    try:
        time.sleep(1.5)
        r.ipc('set_property', 'geometry', size)
        time.sleep(1.5)
        base = take_screenshot(r)
        r.ipc('script-message', 'glasir-antialiasing', 'dlaa')
        if not wait_for(r, 'antialiasing', 'dlaa'):
            return False
        # Wait for NGX startup, then for later frames to exercise the resolve.
        deadline = time.monotonic() + 10
        while not any('NVIDIA DLAA evaluated' in line for line in log_lines()):
            if time.monotonic() >= deadline:
                return False
            time.sleep(0.1)
        time.sleep(0.5)
        failed = r.ipc.user('antialiasing-failed')
        shot = take_screenshot(r)
        errors = r.ipc.user('d3d12-errors')
    finally:
        code = r.finish()
    if base is None or shot is None or base.shape != (720, 1280, 3) or shot.shape != base.shape:
        return False

    # Estimate the vertical offset from the area above the diagonal.
    def offset(img):
        mid = (img[0, 0, 0] + img[-1, 0, 0]) / 2
        return round(np.mean(np.sum(img[:, :, 0] < mid, axis=0)))

    shift = offset(shot) - offset(base)
    edge = np.abs(np.roll(shot, -shift, axis=0) - base)[144:-144]
    flat = max(np.abs(shot[:144] - base[:144]).max(), np.abs(shot[-144:] - base[-144:]).max())
    changed = np.count_nonzero(edge > 1)
    print(f'  {kind} moving diagonal: offset {shift}, changed channels {changed}, flat max {flat}, '
          f'D3D12 errors {errors}, exit {code}')
    return (failed is False and abs(shift) <= 23 and changed > 0 and flat == 0 and
            errors == 0 and clean_exit(code))


def check_aa(_):
    # A shallow diagonal crosses the middle half. The outer fifths are flat
    # even after scaling, so a global brightness change must fail this test.
    pattern = ("nullsrc=size={size}:rate=30,geq=lum='if(gt(Y,H/4+X*H/(2*W)),220,24)':"
               "cb=128:cr=128,loop=loop=-1:size=1:start=0")
    ok = True
    for kind in ('sdr', 'hdr'):
        for size in ('1280x720', '640x360'):
            r = Run('nv12' if kind == 'sdr' else 'p010', size=size,
                    sets=['video.mode=' + kind, 'framegen.enabled=0'],
                    source=pattern.format(size=size),
                    vf='scale=out_color_matrix=bt709:out_range=tv' if kind == 'sdr' else HDR10_MASTER,
                    env={'GLASIR_D3D12_DEBUG': '1'})
            time.sleep(1.5)
            r.ipc('set_property', 'geometry', '1280x720')
            time.sleep(1.5)
            base = take_screenshot(r)
            good = base is not None and base.shape[:2] == (720, 1280) and r.ipc.user('antialiasing') == 'off'
            fxaa = None
            for mode in ('fxaa', 'smaa', 'off'):
                r.ipc('script-message', 'glasir-antialiasing', mode)
                changed = wait_for(r, 'antialiasing', mode)
                time.sleep(0.6)
                shot = take_screenshot(r)
                if not changed or shot is None or base is None or shot.shape != base.shape:
                    good = False
                    continue
                delta = np.abs(shot - base)
                if mode == 'off':
                    print(f'  {kind} {size} off: mean absolute change {delta.mean():.4f}')
                    good = good and delta.mean() < 0.05
                else:
                    margin = base.shape[0] // 5
                    before = sharpness(base[margin:-margin])
                    after = sharpness(shot[margin:-margin])
                    flat = max(delta[:margin].max(), delta[-margin:].max())
                    print(f'  {kind} {size} {mode.upper()}: diagonal {before:.4f} -> {after:.4f}, flat max {flat:.1f}')
                    good = good and 0 < after < before and flat == 0
                    if mode == 'fxaa':
                        fxaa = shot
                    else:
                        good = good and fxaa is not None and not np.array_equal(shot, fxaa)
            errors = r.ipc.user('d3d12-errors')
            code = r.finish()
            good = good and errors == 0 and clean_exit(code)
            print(f'  {kind} {size}: D3D12 errors {errors}, exit {code}: {"ok" if good else "FAIL"}')
            ok = ok and good
    return check_smaa_pq() and ok


def check_sharpen(_):
    ok = True
    size = '640x360'
    for kind in ('sdr', 'hdr'):
        r = Run('nv12' if kind == 'sdr' else 'p010', size=size,
                sets=['video.mode=' + kind, 'video.rtx_hdr=0', 'video.scaling=mpv', 'video.scale_to=screen',
                      'framegen.enabled=0'],
                source=TEXTURE.format(size=size),
                vf='scale=out_color_matrix=bt709:out_range=tv' if kind == 'sdr' else HDR10_MASTER,
                env={'GLASIR_D3D12_DEBUG': '1'})
        time.sleep(1.5)
        r.ipc('set_property', 'geometry', '1280x720')
        time.sleep(1.5)
        off = take_screenshot(r)
        base = sharpness(off) if off is not None else 0
        # Cb and Cr (BT.709) of the screenshot: the sharpeners other than RCAS change the luma only.
        cbcr = np.array([[-0.1146, -0.3854, 0.5], [0.5, -0.4542, -0.0458]])
        for method in SHARPENERS:
            r.ipc('script-message', 'glasir-sharpen-method', method)
            levels, colour = [], 0.0
            for level in (1, 2, 3):
                r.ipc('script-message', 'glasir-sharpen', str(level))
                time.sleep(0.6)
                shot = take_screenshot(r)
                levels.append(sharpness(shot) if shot is not None else 0)
                if shot is not None and off is not None:
                    colour = max(colour, float(np.abs((shot - off) @ cbcr.T).mean()))
            got = r.ipc.user('sharpen-method')
            good = (got == method and base > 0 and base < levels[0] < levels[1] < levels[2] and
                    (method == 'rcas' or colour < 0.5))
            print(f'  {kind} {method}: sharpness off {base:.2f}, low {levels[0]:.2f}, medium {levels[1]:.2f}, '
                  f'high {levels[2]:.2f}; colour change {colour:.3f}: {"ok" if good else "FAIL"}')
            ok = ok and good
        r.ipc('script-message', 'glasir-sharpen', '0')
        time.sleep(0.6)
        back = take_screenshot(r)
        same = back is not None and off is not None and float(np.abs(back - off).mean()) < 0.05
        errors = r.ipc.user('d3d12-errors')
        code = r.finish()
        debug_on = any('debug layer on' in line for line in log_lines())
        for line in [line for line in log_lines() if 'D3D12 ERROR' in line][:5]:
            print('   log: ' + line)
        ini = open(os.path.join(APP, 'glasir.ini'), encoding='utf-8-sig', errors='replace').read()
        kept = re.search(r'^\s*sharpen_method\s*=\s*finesharp\s*$', ini, re.M) is not None
        good = debug_on and errors == 0 and same and kept and clean_exit(code)
        print(f'  {kind}: off again as before {same}; glasir.ini sharpen_method = finesharp {kept}; debug layer '
              f'{"on" if debug_on else "NOT on"}, D3D12 errors {errors}; exit {code}: {"ok" if good else "FAIL"}')
        ok = ok and good
    return ok


def check_framegen(_):
    r = Run('nv12', fps=60, game_fps=30, sets=['video.mode=sdr', 'frames.dedup=1', 'framegen.enabled=1',
                                               'framegen.multiplier=2'])
    time.sleep(3)

    def measure(seconds):
        a = (r.ipc.user('presented') or 0, r.ipc.user('generated') or 0, r.ipc.get('estimated-frame-number') or 0,
             time.time())
        time.sleep(seconds)
        b = (r.ipc.user('presented') or 0, r.ipc.user('generated') or 0, r.ipc.get('estimated-frame-number') or 0,
             time.time())
        dt = b[3] - a[3]
        return (b[0] - a[0]) / dt, (b[1] - a[1]) / dt, (b[2] - a[2]) / dt, r.ipc.user('present-intervals') or {}

    hz, state, now = r.ipc.user('refresh-hz'), r.ipc.user('framegen'), r.ipc.user('framegen-now')
    on = measure(5)
    # Screenshots while it runs: any of them may be a frame made in between.
    shots = [take_screenshot(r) for _ in range(6)]
    shots_ok = all(x is not None and x.std() > 20 and x.mean() > 20 for x in shots)
    # A new window size mid-run: the stages start again at it, frame generation goes on.
    r.ipc('set_property', 'geometry', '960x540')
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1280x720')
    time.sleep(1.5)
    resized = measure(2)
    r.ipc('keypress', 'F8')
    off_state = wait_for(r, 'framegen', 'off')
    time.sleep(2.5)  # past the toast (its frames are presents too)
    off = measure(3)
    r.ipc('keypress', 'F8')
    time.sleep(2.5)
    again_state = r.ipc.user('framegen')
    again = measure(3)
    # 3x and 4x (opt-in, provided as is): as many as the display and the GPU hold.
    more = []
    for m in (3, 4):
        r.ipc('script-message', 'glasir-multiplier', str(m))
        time.sleep(2)
        more.append((f'{m}x ({r.ipc.user("framegen-now")}x shown)', measure(3)))
    r.ipc('script-message', 'glasir-multiplier', '2')
    tearing = r.ipc.user('tearing-now')
    code = r.finish()
    print(f'  6 screenshots while generating: {"valid" if shots_ok else "NOT all valid"}')
    for name, m in [('on', on), ('after two resizes', resized), ('F8 off', off), ('F8 on again', again)] + more:
        iv = m[3]
        print(f'  {name}: {m[0]:.1f} shown a second ({m[2]:.1f} new, {m[1]:.1f} made in between); between presents '
              f'{iv.get("mean", 0):.2f} ms mean, {iv.get("sd", 0):.2f} sd, {iv.get("max", 0):.2f} max')
    good = (state == 'on' and now == 2 and abs(on[0] - 60) < 6 and abs(on[1] - 30) < 4 and abs(on[2] - 30) < 3 and
            off_state and abs(off[0] - 30) < 4 and off[1] < 0.5 and again_state == 'on' and abs(again[0] - 60) < 6 and
            all(m[1][0] > 54 for m in more) and shots_ok and abs(resized[0] - 60) < 8 and clean_exit(code))
    print(f'  display {hz} Hz, tearing {tearing}; state {state} ({now}x), off after F8: {off_state}, on again: '
          f'{again_state}; exit {code}: {"ok" if good else "FAIL"}')
    return good


def check_fg_overlay(_):
    r = Run('nv12', fps=60, game_fps=30, sets=['video.mode=sdr', 'frames.dedup=1', 'framegen.enabled=1',
                                               'framegen.multiplier=2'])
    time.sleep(3)
    base = shown_per_second(r, 3)
    r.ipc('keypress', 'TAB')
    time.sleep(1.0)
    f0 = r.ipc.user('menu-frames') or 0
    menu = shown_per_second(r, 4)
    f1 = r.ipc.user('menu-frames') or 0
    r.ipc('keypress', 'TAB')
    time.sleep(2.5)  # past the menu
    r.ipc('keypress', 'F7')
    time.sleep(2.5)  # past the "HUD on" toast
    hud = shown_per_second(r, 4)
    hud_frames = r.ipc.user('hud-frames') or 0
    r.ipc('keypress', 'F7')
    time.sleep(2.5)
    r.ipc('keypress', 'F8')
    off_state = wait_for(r, 'framegen', 'off')
    time.sleep(2.5)  # past the toast
    r.ipc('keypress', 'TAB')
    time.sleep(1.0)
    off_menu = shown_per_second(r, 3)
    r.ipc('keypress', 'TAB')
    code = r.finish()
    menu_rate = (f1 - f0) / 4
    for name, m in (('2x', base), ('2x, menu open', menu), ('2x, HUD on', hud), ('frame generation off, menu open', off_menu)):
        print(f'  {name}: {m[0]:.1f} shown a second ({m[2]:.1f} new, {m[1]:.1f} made in between)')
    good = (all(55 <= m[0] <= 65 and abs(m[1] - 30) < 4 for m in (base, menu, hud)) and off_state and
            26 <= off_menu[0] <= 34 and off_menu[1] < 0.5 and menu_rate > 40 and hud_frames >= 2 and clean_exit(code))
    print(f'  menu built {menu_rate:.0f} times a second while open, HUD drawn on {hud_frames} frames; exit {code}: '
          f'{"ok" if good else "FAIL"}')
    return good


def check_heap(_):
    # A moving 640x360 picture that FSR 1 scales to 1280x720 (the scaler binds
    # its own heap in the list the overlay is then drawn into), frame
    # generation off (no submission in between), the menu open.
    r = Run('nv12', size='640x360', sets=['video.mode=sdr', 'video.scaling=fsr', 'framegen.enabled=0'],
            source='testsrc2=size=640x360:rate=30', env={'GLASIR_D3D12_DEBUG': '2'})
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1280x720')
    time.sleep(1.0)
    way = r.ipc.user('scaling-way') or ''
    runs0 = r.ipc.user('stage-runs') or 0
    r.ipc('keypress', 'TAB')
    time.sleep(3.0)
    menu_frames, runs1 = r.ipc.user('menu-frames') or 0, r.ipc.user('stage-runs') or 0
    hwnd = int(r.ipc.get('window-id'))
    shot = print_window(hwnd)
    r.ipc('keypress', 'TAB')
    time.sleep(0.5)
    errors = r.ipc.user('d3d12-errors')
    code = r.finish()
    debug_on = any('debug layer on' in line for line in log_lines())
    msgs = [line for line in log_lines() if 'D3D12 ERROR' in line]
    for line in msgs[:5]:
        print('   log: ' + line)
    menu_drawn = shot[:, int(shot.shape[1] * 0.75):].std() > 10
    good = (debug_on and errors == 0 and way.startswith('FSR 1') and menu_frames > 100 and runs1 - runs0 > 60 and
            menu_drawn and clean_exit(code))
    print(f'  debug layer {"on" if debug_on else "NOT on"}; {way}, menu open 3 s: {menu_frames} menu frames, '
          f'{runs1 - runs0} stage runs, menu {"drawn" if menu_drawn else "NOT drawn"}; D3D12 errors {errors}; '
          f'exit {code}: {"ok" if good else "FAIL"}')
    return good


# A still, textured picture (for the motion vectors: block matching needs texture).
TEXTURE = 'testsrc2=size={size}:rate=30,noise=alls=40,loop=loop=-1:size=1:start=0'


def luma_levels(img, hdr):
    y = img @ np.array([0.2627, 0.6780, 0.0593] if hdr else [0.2126, 0.7152, 0.0722])
    return [float(np.percentile(y, q)) for q in (1, 50, 99, 99.9)]


# The still for DLSS 5's levels: testsrc2 at a third of its saturation. The
# model remakes pure primaries (testsrc2's green comes out (84, 210, 49)),
# which a game never shows it; on this, as on game frames, it changes little.
SOFT_STILL = 'testsrc2=size={size}:rate=30,hue=s=0.35,loop=loop=-1:size=1:start=0'
# HDR: the same picture mastered as HDR10 (BT.2020, PQ) with its white at
# 1000 nits, past the proxy's shoulder. Played as HDR10 without that, BT.709
# numbers become BT.2020's widest primaries.
HDR10_MASTER = ('format=gbrpf32le,zscale=tin=iec61966-2-1:pin=bt709:min=gbr:rin=full:t=smpte2084:p=bt2020:'
                'm=bt2020nc:r=tv:npl=1000')


def dlss5_still(kind):
    """DLSS 5 against F6 off on a still picture: changed, its levels kept."""
    fmt = 'nv12' if kind == 'sdr' else 'p010'
    r = Run(fmt, size='1280x720', sets=['video.mode=' + kind, 'video.rtx_hdr=0', 'frames.dedup=0',
                                        'framegen.enabled=0', 'dlss5.enabled=on'],
            source=SOFT_STILL.format(size='1280x720'),
            vf='scale=out_color_matrix=bt709:out_range=tv' if kind == 'sdr' else HDR10_MASTER)
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1280x720')
    on_state = wait_for(r, 'dlss5', 'on', 10)
    time.sleep(2.0)  # the model's history settles
    way, size = r.ipc.user('dlss5-input'), r.ipc.user('dlss5-size')
    on = take_screenshot(r)
    r.ipc('keypress', 'F6')
    off_state = wait_for(r, 'dlss5', 'off')
    time.sleep(2.5)  # past the toast
    off = take_screenshot(r)
    r.ipc('keypress', 'F6')
    again = wait_for(r, 'dlss5', 'on')
    e0 = r.ipc.user('dlss5-evaluates') or 0
    time.sleep(1.5)
    e1 = r.ipc.user('dlss5-evaluates') or 0
    code = r.finish()
    if on is None or off is None:
        print(f'  {kind} still: no screenshot: FAIL')
        return False
    diff = np.abs(on - off).mean()
    lon, loff = luma_levels(on, kind == 'hdr'), luma_levels(off, kind == 'hdr')
    # The middle and the highlights where they were (HDR: not clipped or washed out by the proxy).
    kept = all(abs(a - b) <= max(6.0, 0.05 * b) for a, b in zip(lon[1:], loff[1:])) and abs(on.mean() - off.mean()) < 4
    good = (on_state and off_state and again and e1 - e0 > 20 and 0.5 < diff < 12 and on.std() > 20 and kept and
            way == ('PQ proxy' if kind == 'hdr' else 'R10G10B10A2') and size == '1280x720' and clean_exit(code))
    print(f'  {kind} still: input {way} at {size}; DLSS 5 vs F6 off: mean |diff| {diff:.2f} (8-bit, tone-mapped for '
          f'HDR); luma p1/p50/p99/p99.9 on {[round(v, 1) for v in lon]} off {[round(v, 1) for v in loff]}; '
          f'F6 off {off_state}, on again {again} ({e1 - e0} evaluates in 1.5 s); exit {code}: '
          f'{"ok" if good else "FAIL"}')
    return good


def dlss5_moving(kind, debug=False):
    """A pan, both orders, F6, with 2x frame generation; timings and the motion vectors.
    debug: the Direct3D 12 debug layer on (GLASIR_D3D12_DEBUG=1): no errors."""
    fmt = 'nv12' if kind == 'sdr' else 'p010'
    # 640x360 in a 1280x720 window: upscale first runs DLSS 5 at 1280x720, enhance first at 640x360.
    # 2 px a frame to the left at 30 fps.
    src = TEXTURE.format(size='640x360') + ',scroll=h=0.003125'
    r = Run(fmt, size='640x360', fps=60, game_fps=30,
            sets=['video.mode=' + kind, 'video.rtx_hdr=0', 'frames.dedup=1', 'framegen.enabled=1',
                  'framegen.multiplier=2', 'dlss5.enabled=on', 'video.scaling=fsr'],
            source=src, vf='scale=out_color_matrix=bt709:out_range=tv' if kind == 'sdr' else HDR10_MASTER,
            env=dict({'GLASIR_DLSS5_MV_LOG': '1'}, **({'GLASIR_D3D12_DEBUG': '1'} if debug else {})))
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1280x720')
    wait_for(r, 'dlss5', 'on', 10)
    time.sleep(3.0)

    def measure(seconds):
        keys = ('presented', 'generated', 'dlss5-evaluates')
        a = [r.ipc.user(k) or 0 for k in keys] + [r.ipc.get('estimated-frame-number') or 0, time.time()]
        time.sleep(seconds)
        b = [r.ipc.user(k) or 0 for k in keys] + [r.ipc.get('estimated-frame-number') or 0, time.time()]
        dt = b[4] - a[4]
        return {'shown': (b[0] - a[0]) / dt, 'between': (b[1] - a[1]) / dt, 'dlss5': (b[2] - a[2]) / dt,
                'new': (b[3] - a[3]) / dt, 'iv': r.ipc.user('present-intervals') or {},
                'ms': r.ipc.user('dlss5-ms') or 0, 'mv': r.ipc.user('dlss5-motion-ms') or 0,
                'stages': r.ipc.user('stages-ms') or 0, 'size': r.ipc.user('dlss5-size'),
                'fg': r.ipc.user('framegen'), 'now': r.ipc.user('framegen-now')}

    up = measure(4)
    r.ipc('script-message', 'glasir-order', 'enhance-first')
    time.sleep(2.0)
    first = measure(3)
    r.ipc('script-message', 'glasir-order', 'upscale-first')
    time.sleep(2.0)
    back = measure(2)
    r.ipc('keypress', 'F6')
    wait_for(r, 'dlss5', 'off')
    time.sleep(2.0)
    off = measure(2)
    r.ipc('keypress', 'F6')
    wait_for(r, 'dlss5', 'on')
    time.sleep(2.0)
    again = measure(2)
    resets = r.ipc.user('dlss5-resets')
    errors = r.ipc.user('d3d12-errors')
    code = r.finish()
    debug_ok = True
    if debug:
        debug_on = any('debug layer on' in line for line in log_lines())
        for line in [line for line in log_lines() if 'D3D12 ERROR' in line][:5]:
            print('   log: ' + line)
        debug_ok = debug_on and errors == 0
        print(f'  {kind} debug layer {"on" if debug_on else "NOT on"}: D3D12 errors {errors}')
    mv = []
    for line in log_lines():
        if 'DLSS 5 motion vectors: median (' in line:
            x, y = line.split('median (')[1].split(')')[0].split(',')
            mv.append((float(x), float(y)))
    for name, m in (('upscale first', up), ('enhance first', first), ('back', back), ('F6 off', off),
                    ('F6 on again', again)):
        iv = m['iv']
        print(f'  {kind} {name}: DLSS 5 {m["dlss5"]:.1f}/s at {m["size"]}, GPU {m["ms"]:.2f} ms (motion vectors '
              f'{m["mv"]:.2f}), stages {m["stages"]:.2f} ms; shown {m["shown"]:.1f}/s ({m["new"]:.1f} new, '
              f'{m["between"]:.1f} in between, frame generation {m["fg"]} {m["now"]}x); between presents '
              f'{iv.get("mean", 0):.2f} ms mean, {iv.get("sd", 0):.2f} sd, {iv.get("max", 0):.2f} max')
    # The pan is 2 px a frame of the 640x360 capture: 4 px at 1280x720 (upscale first), 2 at 640x360.
    mv_ok = len(mv) >= 3 and any(abs(x - 4) < 0.6 and abs(y) < 0.3 for x, y in mv) and \
        any(abs(x - 2) < 0.4 and abs(y) < 0.3 for x, y in mv)
    print(f'  {kind} motion vectors (median, every 2 s): {mv}; history resets {resets}')

    # Steps about as even with DLSS 5 as without it. A window at a fixed
    # refresh rate puts presents on its vblanks (60 a second on 165 Hz cannot
    # be even): the spread is mostly the display's, 3.7-5 ms sd either way.
    def fg_ok(m):
        return (abs(m['shown'] - 60) < 7 and abs(m['between'] - 30) < 5 and
                m['iv'].get('sd', 99) <= off['iv'].get('sd', 0) * 1.25 + 1.0)

    good = (up['size'] == '1280x720' and first['size'] == '640x360' and back['size'] == '1280x720' and
            abs(up['dlss5'] - 30) < 4 and abs(first['dlss5'] - 30) < 4 and off['dlss5'] < 0.5 and
            abs(again['dlss5'] - 30) < 4 and up['ms'] > 0 and up['mv'] > 0 and up['stages'] >= up['ms'] * 0.9 and
            fg_ok(up) and fg_ok(first) and fg_ok(off) and fg_ok(again) and mv_ok and debug_ok and clean_exit(code))
    print(f'  {kind} moving: exit {code}: {"ok" if good else "FAIL"}')
    return good


def check_dlss5(_):
    results = [dlss5_still('sdr'), dlss5_still('hdr'), dlss5_moving('sdr', debug=True), dlss5_moving('hdr')]
    return all(results)


def ini_dlss5():
    """glasir.ini's [dlss5] keys, as written."""
    out, section = {}, ''
    path = os.path.join(APP, 'glasir.ini')
    if not os.path.exists(path):
        return out
    with open(path, encoding='utf-8-sig', errors='replace') as f:
        for line in f:
            line = line.strip()
            if line.startswith('['):
                section = line.strip('[]').lower()
            elif section == 'dlss5' and '=' in line and not line.startswith(';'):
                k, v = line.split('=', 1)
                out[k.strip()] = v.strip()
    return out


def dlss5_tune_sdr():
    r = Run('nv12', size='1280x720', sets=['video.mode=sdr', 'frames.dedup=1', 'framegen.enabled=0',
                                           'dlss5.enabled=on'],
            source=SOFT_STILL.format(size='1280x720'), vf='scale=out_color_matrix=bt709:out_range=tv')
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1280x720')
    on_state = wait_for(r, 'dlss5', 'on', 10)
    time.sleep(2.0)
    full = take_screenshot(r)
    shots, runs = {}, {}
    for v in (0, 50):
        before = r.ipc.user('stage-runs') or 0
        r.ipc('script-message', 'glasir-dlss5-intensity', str(v))
        time.sleep(1.0)
        runs[v] = (r.ipc.user('stage-runs') or 0) - before
        shots[v] = take_screenshot(r)
    intensity = r.ipc.user('dlss5-intensity')
    r.ipc('script-message', 'glasir-dlss5-intensity', '100')
    time.sleep(0.5)
    r.ipc('keypress', 'F6')
    wait_for(r, 'dlss5', 'off')
    time.sleep(2.5)  # past the toast
    off = take_screenshot(r)
    r.ipc('keypress', 'F6')
    wait_for(r, 'dlss5', 'on')
    time.sleep(1.5)
    # Preset 1: the feature made again (a second or so the first time), and back.
    r0 = r.ipc.user('dlss5-resets') or 0
    r.ipc('script-message', 'glasir-dlss5-preset', '1')
    p1 = wait_for(r, 'dlss5-preset-now', 1, 15)
    time.sleep(1.0)
    alt = take_screenshot(r)
    ini_after_preset = ini_dlss5()
    r1 = r.ipc.user('dlss5-resets') or 0
    r.ipc('script-message', 'glasir-dlss5-preset', 'default')
    p0 = wait_for(r, 'dlss5-preset-now', 0, 15)
    time.sleep(1.0)
    back = take_screenshot(r)
    state = r.ipc.user('dlss5')
    r.ipc('script-message', 'glasir-dlss5-intensity', '70')  # kept in glasir.ini at the end
    time.sleep(0.3)
    code = r.finish()
    ini_end = ini_dlss5()
    if any(x is None for x in (full, off, alt, back, shots[0], shots[50])):
        print('  sdr: a screenshot is missing: FAIL')
        return False
    d100, d0, d50 = (float(np.abs(x - off).mean()) for x in (full, shots[0], shots[50]))
    d_alt, d_back = float(np.abs(alt - full).mean()), float(np.abs(back - full).mean())
    good = on_state and intensity == 50 and d100 > 0.5 and d0 < 0.15 and \
        0.3 * d100 < d50 < 0.75 * d100 and all(runs[v] >= 1 for v in runs) and p1 and p0 and r1 > r0 and \
        d_alt > 0.05 and d_back < 0.15 and state == 'on' and ini_after_preset.get('preset') == '1' and \
        ini_end.get('preset') == 'default' and ini_end.get('intensity') == '70' and clean_exit(code)
    print(f'  sdr still, against F6 off (mean |diff|): intensity 100 {d100:.2f}, 50 {d50:.2f}, 0 {d0:.3f}; the still '
          f'made again for each change ({runs} stage runs); preset 1 made {"" if p1 else "NOT "}(history resets '
          f'{r0} -> {r1}), its picture vs preset 0 {d_alt:.2f}, back to default {"" if p0 else "NOT "}({d_back:.3f}); '
          f'glasir.ini [dlss5] after preset 1 {ini_after_preset}, at the end {ini_end}; exit {code}: '
          f'{"ok" if good else "FAIL"}')
    return good


def dlss5_tune_hdr():
    r = Run('p010', size='1280x720', sets=['video.mode=hdr', 'video.rtx_hdr=0', 'frames.dedup=1',
                                           'framegen.enabled=0', 'dlss5.enabled=on'],
            source=SOFT_STILL.format(size='1280x720'), vf=HDR10_MASTER)
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1280x720')
    on_state = wait_for(r, 'dlss5', 'on', 10)
    time.sleep(2.0)
    shots = {'auto': take_screenshot(r)}
    for nits in (300, 1000):
        r.ipc('script-message', 'glasir-dlss5-white', str(nits))
        time.sleep(1.0)
        shots[nits] = take_screenshot(r)
    white = r.ipc.user('dlss5-white-nits')
    r.ipc('keypress', 'F6')
    wait_for(r, 'dlss5', 'off')
    time.sleep(2.5)
    off = take_screenshot(r)
    code = r.finish()
    ini_end = ini_dlss5()
    if off is None or any(v is None for v in shots.values()):
        print('  hdr: a screenshot is missing: FAIL')
        return False
    d = {k: float(np.abs(v - off).mean()) for k, v in shots.items()}
    moved = float(np.abs(shots[300] - shots[1000]).mean())
    loff = luma_levels(off, True)
    kept = all(all(abs(a - b) <= max(6.0, 0.05 * b) for a, b in zip(luma_levels(v, True)[1:], loff[1:]))
               for v in shots.values())
    good = (on_state and white == 1000 and moved > 0.1 and all(0.2 < v < 12 for v in d.values()) and kept and
            ini_end.get('hdr_white_nits') == '1000' and clean_exit(code))
    print(f'  hdr still, against F6 off (mean |diff|, tone-mapped): white auto {d["auto"]:.2f}, 300 {d[300]:.2f}, 1000 '
          f'{d[1000]:.2f}; 300 vs 1000 {moved:.2f}; levels kept {kept}; glasir.ini [dlss5] at the end {ini_end}; '
          f'exit {code}: {"ok" if good else "FAIL"}')
    return good


def dlss5_tune_dlaa():
    # DLSS 5 can rewrite its output in place even when dedup holds the frame.
    size = '1280x720'
    r = Run(size=size, sets=['video.mode=sdr', 'frames.dedup=1', 'framegen.enabled=0',
                             'dlss5.enabled=on', 'video.enhance_before_upscale=1', 'video.antialiasing=dlaa'],
            source=SOFT_STILL.format(size=size), vf='scale=out_color_matrix=bt709:out_range=tv',
            env={'GLASIR_D3D12_DEBUG': '1'})
    try:
        r.ipc('set_property', 'geometry', size)
        if not wait_for(r, 'dlss5', 'on', 10):
            return False
        deadline = time.monotonic() + 10
        while not any('NVIDIA DLAA evaluated' in line for line in log_lines()):
            if time.monotonic() >= deadline:
                return False
            time.sleep(0.1)
        shots = [take_screenshot(r)]
        for value in (0, 100):
            before = r.ipc.user('stage-runs')
            r.ipc('script-message', 'glasir-dlss5-intensity', str(value))
            if not wait_for(r, 'dlss5-intensity', value):
                return False
            deadline = time.monotonic() + 5
            while r.ipc.user('stage-runs') == before:
                if time.monotonic() >= deadline:
                    return False
                time.sleep(0.1)
            shots.append(take_screenshot(r))
        errors = r.ipc.user('d3d12-errors')
        failed = r.ipc.user('antialiasing-failed')
    finally:
        code = r.finish()
    if any(x is None or x.shape != (720, 1280, 3) for x in shots):
        return False
    delta = np.abs(shots[0] - shots[1]).mean()
    restored = np.abs(shots[0] - shots[2]).mean()
    print(f'  DLSS 5 before DLAA, still 100 -> 0 -> 100: mean change {delta:.3f}, '
          f'restored error {restored:.3f}, D3D12 errors {errors}, exit {code}')
    return delta > 0.15 and restored < 0.15 and failed is False and errors == 0 and clean_exit(code)


def check_dlss5_tune(_):
    # The checks switch glasir.ini's [dlss5] keys: the file is put back as it was.
    path = os.path.join(APP, 'glasir.ini')
    saved = open(path, 'rb').read() if os.path.exists(path) else None
    try:
        return all([dlss5_tune_sdr(), dlss5_tune_hdr(), dlss5_tune_dlaa()])
    finally:
        if saved is not None:
            with open(path, 'wb') as f:
                f.write(saved)


def keep_ini(fn):
    """Runs fn with glasir.ini put back as it was after (the checks switch what is kept in it)."""
    path = os.path.join(APP, 'glasir.ini')
    saved = open(path, 'rb').read() if os.path.exists(path) else None
    try:
        return fn()
    finally:
        if saved is not None:
            with open(path, 'wb') as f:
                f.write(saved)


def median_ms(r, key, seconds):
    """The median of an IPC timing read a few times a second (the engine's are a second's medians)."""
    values, deadline = [], time.time() + seconds
    while time.time() < deadline:
        v = r.ipc.user(key)
        if v:
            values.append(float(v))
        time.sleep(0.25)
    return float(np.median(values)) if values else 0.0


def valid_picture(img):
    return img is not None and bool(np.isfinite(img).all()) and img.std() > 20 and 15 < img.mean() < 240


def dlss5_scale_speed():
    """100 % against 50 % on a moving 1920x1080 picture: the time falls, the picture holds."""
    src = TEXTURE.format(size='1920x1080') + ',scroll=h=0.002'
    r = Run('nv12', size='1920x1080', fps=60, game_fps=30,
            sets=['video.mode=sdr', 'frames.dedup=1', 'framegen.enabled=0', 'dlss5.enabled=on'], source=src,
            vf='scale=out_color_matrix=bt709:out_range=tv')
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1920x1080')
    on = wait_for(r, 'dlss5', 'on', 15)
    time.sleep(3.0)
    full_size = r.ipc.user('dlss5-size')
    full_ms = median_ms(r, 'dlss5-ms', 4)
    full_eval = median_ms(r, 'dlss5-evaluate-ms', 2)
    full = take_screenshot(r)
    r.ipc('script-message', 'glasir-dlss5-scale', '50', 'now')
    half_made = wait_for(r, 'dlss5-size', '960x540', 15)
    time.sleep(3.0)
    picture_size = r.ipc.user('dlss5-picture-size')
    half_ms = median_ms(r, 'dlss5-ms', 4)
    half_eval = median_ms(r, 'dlss5-evaluate-ms', 2)
    half = take_screenshot(r)
    r.ipc('script-message', 'glasir-dlss5-scale', 'quality', 'now')
    quality = wait_for(r, 'dlss5-size', '1286x724', 15)
    # The menu's slider: a new size only once it has held 0.3 s (not at every step).
    r.ipc('script-message', 'glasir-dlss5-scale', '60')
    time.sleep(0.1)
    still_quality = r.ipc.user('dlss5-size') == '1286x724'
    debounced = wait_for(r, 'dlss5-size', '1152x648', 5)
    code = r.finish()
    # The pictures of a pan are each another frame: valid here; their levels are dlss5_look's (a still).
    pictures = all(valid_picture(x) for x in (full, half))
    faster = 0 < half_ms < full_ms * 0.8
    good = (on and full_size == '1920x1080' and half_made and picture_size == '1920x1080' and quality and
            still_quality and debounced and faster and pictures and clean_exit(code))
    print(f'  1920x1080 pan: 100 % at {full_size}: DLSS 5 {full_ms:.2f} ms a frame (evaluate {full_eval:.2f}); 50 % at '
          f'960x540 for {picture_size}: {half_ms:.2f} ms (evaluate {half_eval:.2f}), '
          f'{half_ms / max(full_ms, 1e-6) * 100:.0f} % of the time; pictures {"valid" if pictures else "NOT valid"}; '
          f'quality 1286x724 {quality}; slider held 0.3 s first {still_quality and debounced}; exit {code}: '
          f'{"ok" if good else "FAIL"}')
    return good


def dlss5_scale_debug(kind):
    """50 %, the look, 2 passes, UI correction, under the Direct3D 12 debug layer: no errors."""
    fmt = 'nv12' if kind == 'sdr' else 'p010'
    src = TEXTURE.format(size='1280x720') + ',scroll=h=0.003125'
    r = Run(fmt, size='1280x720', fps=60, game_fps=30,
            sets=['video.mode=' + kind, 'video.rtx_hdr=0', 'frames.dedup=1', 'framegen.enabled=1',
                  'framegen.multiplier=2', 'dlss5.enabled=on', 'dlss5.resolution_scale=50', 'dlss5.local_tone=0.3',
                  'dlss5.structure=0.7', 'dlss5.color=0.5', 'dlss5.character_mask=1', 'dlss5.skin=0.2',
                  'dlss5.ui_correction=1', 'dlss5.passes=2', 'dlss5.style=natural'],
            source=src, vf='scale=out_color_matrix=bt709:out_range=tv' if kind == 'sdr' else HDR10_MASTER,
            env={'GLASIR_D3D12_DEBUG': '1'})
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1280x720')
    on = wait_for(r, 'dlss5', 'on', 20)
    time.sleep(4.0)
    size, passes = r.ipc.user('dlss5-size'), r.ipc.user('dlss5-passes-now')
    e0 = r.ipc.user('dlss5-evaluates') or 0
    time.sleep(2.0)
    e1 = r.ipc.user('dlss5-evaluates') or 0
    shot = take_screenshot(r)
    r.ipc('script-message', 'glasir-dlss5-scale', '100', 'now')  # back to full size, live
    full = wait_for(r, 'dlss5-size', '1280x720', 15)
    r.ipc('script-message', 'glasir-dlss5-passes', '1')
    one = wait_for(r, 'dlss5-passes-now', 1, 10)
    time.sleep(1.0)
    errors = r.ipc.user('d3d12-errors')
    code = r.finish()
    debug_on = any('debug layer on' in line for line in log_lines())
    for line in [line for line in log_lines() if 'D3D12 ERROR' in line][:5]:
        print('   log: ' + line)
    good = (on and debug_on and errors == 0 and size == '640x360' and passes == 2 and e1 - e0 > 40 and
            valid_picture(shot) and full and one and clean_exit(code))
    print(f'  {kind} debug layer {"on" if debug_on else "NOT on"}: 50 % at {size}, {passes} passes, look and UI '
          f'correction on, 2x frame generation: {(e1 - e0) / 2:.0f} frames a second through DLSS 5, picture '
          f'{"valid" if valid_picture(shot) else "NOT valid"}; back to 100 % {full}, to 1 pass {one}; D3D12 errors '
          f'{errors}; exit {code}: {"ok" if good else "FAIL"}')
    return good


def check_dlss5_scale(_):
    return keep_ini(lambda: all([dlss5_scale_speed(), dlss5_scale_debug('sdr'), dlss5_scale_debug('hdr')]))


def dlss5_look(kind):
    fmt = 'nv12' if kind == 'sdr' else 'p010'
    # Every frame new (dedup off): the model and UI correction's stillness run on each.
    r = Run(fmt, size='1280x720', sets=['video.mode=' + kind, 'video.rtx_hdr=0', 'frames.dedup=0',
                                        'framegen.enabled=0', 'dlss5.enabled=on'],
            source=SOFT_STILL.format(size='1280x720'),
            vf='scale=out_color_matrix=bt709:out_range=tv' if kind == 'sdr' else HDR10_MASTER)
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1280x720')
    on = wait_for(r, 'dlss5', 'on', 15)
    time.sleep(2.5)
    shots = {'default': take_screenshot(r)}

    def look(name, settle, *messages):
        for m in messages:
            r.ipc('script-message', *m)
        time.sleep(settle)
        shots[name] = take_screenshot(r)

    def back():
        for m in (('glasir-dlss5-tone', '100'), ('glasir-dlss5-structure', '100'), ('glasir-dlss5-color', '100'),
                  ('glasir-dlss5-style', 'default'), ('glasir-dlss5-mask', 'off'), ('glasir-dlss5-skin', '45'),
                  ('glasir-dlss5-ui', 'off'), ('glasir-dlss5-passes', '1')):
            r.ipc('script-message', *m)
        time.sleep(1.0)

    look('tone 0', 1.5, ('glasir-dlss5-tone', '0'))
    back()
    look('structure 0', 1.5, ('glasir-dlss5-structure', '0'))
    back()
    look('colour 0', 1.0, ('glasir-dlss5-color', '0'))
    back()
    look('natural', 1.5, ('glasir-dlss5-style', 'natural'))
    look('cinematic', 1.5, ('glasir-dlss5-style', 'cinematic'))
    back()
    look('mask, skin 0', 1.5, ('glasir-dlss5-mask', 'on'), ('glasir-dlss5-skin', '0'))
    back()
    look('UI correction', 2.5, ('glasir-dlss5-ui', 'on'))  # still for over a second: the edges keep the original
    back()
    r.ipc('script-message', 'glasir-dlss5-scale', '50', 'now')
    half = wait_for(r, 'dlss5-size', '640x360', 15)
    look('scale 50 %', 2.0)
    r.ipc('script-message', 'glasir-dlss5-scale', '100', 'now')
    wait_for(r, 'dlss5-size', '1280x720', 15)
    time.sleep(1.0)
    r.ipc('script-message', 'glasir-dlss5-passes', '2')
    two = wait_for(r, 'dlss5-passes-now', 2, 15)
    look('2 passes', 1.5)
    tune = {k: r.ipc.user('dlss5-' + k) for k in ('tone', 'structure', 'color', 'style', 'passes', 'ui')}
    # Kept in glasir.ini: switches at once, sliders at the end.
    r.ipc('script-message', 'glasir-dlss5-tone', '30')
    r.ipc('script-message', 'glasir-dlss5-style', 'cinematic')
    time.sleep(0.5)
    r.ipc('keypress', 'F6')
    wait_for(r, 'dlss5', 'off')
    time.sleep(2.5)
    off = take_screenshot(r)
    code = r.finish()
    ini = ini_dlss5()
    if off is None or any(v is None for v in shots.values()):
        print(f'  {kind}: a screenshot is missing: FAIL')
        return False
    hdr = kind == 'hdr'
    loff = luma_levels(off, hdr)
    d_off = {k: float(np.abs(v - off).mean()) for k, v in shots.items()}
    d_def = {k: float(np.abs(v - shots['default']).mean()) for k, v in shots.items()}
    # A style and stacked passes are another look (Natural is brighter, two passes twice the change): a
    # valid picture; the rest keep the picture's levels.
    looks = ('natural', 'cinematic', '2 passes')
    valid = {k: valid_picture(v) and (k in looks or all(abs(a - b) <= max(6.0, 0.05 * b) for a, b in
                                                        zip(luma_levels(v, hdr)[1:], loff[1:])))
             for k, v in shots.items()}
    nearer = {k: d_off[k] < d_off['default'] * 0.95 for k in ('tone 0', 'structure 0', 'colour 0')}
    # UI correction acts on sharp edges that stay still: measured there (the strongest tenth of the edges).
    y = off @ np.array([0.2126, 0.7152, 0.0722])
    grad = np.zeros_like(y)
    grad[1:-1, 1:-1] = np.maximum(np.abs(y[2:, 1:-1] - y[:-2, 1:-1]), np.abs(y[1:-1, 2:] - y[1:-1, :-2]))
    edges = grad >= np.percentile(grad, 90)
    ui_edges = {k: float(np.abs(shots[k] - off)[edges].mean()) for k in ('default', 'UI correction')}
    nearer['UI correction (on edges)'] = ui_edges['UI correction'] < ui_edges['default'] * 0.8
    print(f'  {kind} on the edges, vs F6 off: default look {ui_edges["default"]:.2f}, UI correction '
          f'{ui_edges["UI correction"]:.2f}')
    changed = {k: d_def[k] > 0.05 for k in ('natural', 'cinematic', '2 passes')}
    # At 50 %: still DLSS 5's change (not the picture back), about as large as at 100 %.
    changed['scale 50 % (a change like 100 %\'s)'] = half and 0.4 * d_off['default'] < d_off['scale 50 %'] < 2.0 * d_off['default']
    for k in shots:
        print(f'  {kind} {k}: vs F6 off {d_off[k]:.2f}, vs the default look {d_def[k]:.2f}, '
              f'luma p1/p50/p99/p99.9 {[round(x, 1) for x in luma_levels(shots[k], hdr)]}, '
              f'{"valid" if valid[k] else "NOT valid"}')
    good = (on and two and all(valid.values()) and all(nearer.values()) and all(changed.values()) and
            ini.get('style') == 'cinematic' and ini.get('local_tone') == '0.30' and clean_exit(code))
    print(f'  {kind}: nearer the original {nearer}; changed {changed}; 2 passes ran {two}; IPC {tune}; glasir.ini '
          f'[dlss5] at the end {ini}; exit {code}: {"ok" if good else "FAIL"}')
    return good


# A dark HDR10 scene: SOFT_STILL with noise, a fifth of its level (sRGB),
# a true black band (x 0-255) and one at 0.15 nits (x 256-511), mastered
# with its white at 100 nits; the capture's noise (2 steps of 10 bits) new
# each frame. Its key (log-average of the lit part) is about half a nit.
DARK_SOURCE = 'testsrc2=size={size}:rate=30,hue=s=0.35,noise=alls=20,loop=loop=-1:size=1:start=0'
DARK_HDR10 = ('format=gbrp16le,lutrgb=r=val*0.22:g=val*0.22:b=val*0.22,'
              'drawbox=x=0:y=0:w=256:h=ih:color=black:t=fill,drawbox=x=256:y=0:w=256:h=ih:color=0x050505:t=fill,'
              'format=gbrpf32le,zscale=tin=iec61966-2-1:pin=bt709:min=gbr:rin=full:t=smpte2084:p=bt2020:'
              'm=bt2020nc:r=tv:npl=100,format=yuv420p10le,noise=alls=2:allf=t')
DARK_REGIONS = {'black': np.s_[16:704, 16:240], 'near-black': np.s_[16:704, 272:496], 'texture': np.s_[16:704, 528:1264]}


def screenshot_nits(img):
    """An HDR screenshot's PNG (tone-mapped, 203-nit white) back to nits (luma; exact below the knee)."""
    v = img / 255.0
    lin = np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)
    return (lin @ np.array([0.2126, 0.7152, 0.0722])) * 203.0


def dlss5_dark_run(sets=(), env=None, shots=5):
    """The dark scene with DLSS 5 on (shots screenshots) and off (as many); the governor's white over 2 s."""
    r = Run('p010', size='1280x720', fps=60, game_fps=30,
            sets=['video.mode=hdr', 'video.rtx_hdr=0', 'frames.dedup=0', 'framegen.enabled=0', 'dlss5.enabled=on'] +
            list(sets), source=DARK_SOURCE.format(size='1280x720'), vf=DARK_HDR10, env=env)
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1280x720')
    on_state = wait_for(r, 'dlss5', 'on', 10)
    time.sleep(3.0)  # the governor (about 1.2 stops a second) and the model's history settle
    whites, keys = [], []
    for _ in range(9):
        whites.append(r.ipc.user('dlss5-white-now') or 0)
        keys.append(r.ipc.user('dlss5-key-nits') or 0)
        time.sleep(0.25)
    on = [take_screenshot(r) for _ in range(shots)]
    r.ipc('keypress', 'F6')
    off_state = wait_for(r, 'dlss5', 'off')
    time.sleep(2.5)  # past the toast
    off = [take_screenshot(r) for _ in range(shots)]
    errors = r.ipc.user('d3d12-errors')
    resets = r.ipc.user('dlss5-resets')
    code = r.finish()
    return {'on_state': on_state, 'off_state': off_state, 'whites': whites, 'keys': keys, 'on': on, 'off': off,
            'errors': errors, 'resets': resets, 'code': code, 'exit_ok': clean_exit(code),
            'debug_on': any('debug layer on' in line for line in log_lines()),
            'd3d12_lines': [line for line in log_lines() if 'D3D12 ERROR' in line][:5]}


def dark_stats(run):
    """Per region: on and off mean / p10 / p90 (nits), mean |diff| (8-bit), temporal sd (8-bit) on and off."""
    out = {}
    on, off = run['on'], run['off']
    if any(x is None for x in on + off):
        return None
    on_n, off_n = [screenshot_nits(x) for x in on], [screenshot_nits(x) for x in off]
    on_mean, off_mean = np.mean(on, axis=0), np.mean(off, axis=0)
    for name, sl in DARK_REGIONS.items():
        a, b = np.concatenate([x[sl].ravel() for x in on_n]), np.concatenate([x[sl].ravel() for x in off_n])
        out[name] = {
            'on': (float(a.mean()), float(np.percentile(a, 10)), float(np.percentile(a, 90))),
            'off': (float(b.mean()), float(np.percentile(b, 10)), float(np.percentile(b, 90))),
            'diff': float(np.abs(on_mean[sl] - off_mean[sl]).mean()),
            'level': (float(on_mean[sl].mean()), float(off_mean[sl].mean())),  # 8-bit, tone-mapped
            'sd_on': float(np.std(np.stack([x[sl] for x in on]), axis=0).mean()),
            'sd_off': float(np.std(np.stack([x[sl] for x in off]), axis=0).mean()),
        }
    return out


def print_dark(label, run, st):
    w = run['whites']
    print(f'  {label}: HDR white now {[round(v) for v in w]} nits (key {round(float(np.median(run["keys"])), 2)} '
          f'nits), history resets {run["resets"]}')
    for name, v in st.items():
        print(f'    {name:10s} nits mean/p10/p90 on {[round(x, 3) for x in v["on"]]} off {[round(x, 3) for x in v["off"]]}; '
              f'8-bit mean on {v["level"][0]:.2f} off {v["level"][1]:.2f}, mean |diff| {v["diff"]:.2f}; flicker '
              f'(temporal sd, 8-bit) on {v["sd_on"]:.2f} off {v["sd_off"]:.2f}')


def dlss5_dark():
    run = dlss5_dark_run(env={'GLASIR_D3D12_DEBUG': '1'})
    st = dark_stats(run)
    if st is None:
        print('  dark hdr: a screenshot is missing: FAIL')
        return False
    print_dark('dark hdr (white auto, black guard on)', run, st)
    for line in run['d3d12_lines']:
        print('   log: ' + line)
    w = run['whites']
    governed = all(64 <= v <= 110 for v in w) and max(w) - min(w) <= 3
    black, near, tex = st['black'], st['near-black'], st['texture']
    # No grey floor: the black band within 0.02 nits of F6 off (mean and p90),
    # the 0.15-nit band within a fifth of its level.
    black_ok = black['on'][0] - black['off'][0] <= 0.02 and black['on'][2] - black['off'][2] <= 0.03
    near_ok = abs(near['on'][0] - near['off'][0]) <= 0.2 * near['off'][0] and \
        abs(near['on'][1] - near['off'][1]) <= 0.25 * max(near['off'][1], 0.02)
    # The dark texture changed by the model, its level kept as the other DLSS 5
    # checks keep it (tone-mapped 8-bit: within 2 steps or 8 %; in linear
    # light the model's grain removal lowers the mean of a noisy texture),
    # and no more flicker than the source has.
    tex_ok = tex['diff'] > 0.3 and abs(tex['level'][0] - tex['level'][1]) <= max(2.0, 0.08 * tex['level'][1])
    steady = all(v['sd_on'] <= v['sd_off'] * 1.25 + 0.3 for v in st.values())
    good = (run['on_state'] and run['off_state'] and governed and black_ok and near_ok and tex_ok and steady and
            run['debug_on'] and run['errors'] == 0 and run['exit_ok'])
    print(f'  dark hdr: governed {governed}, black kept {black_ok}, near-black kept {near_ok}, texture enhanced and '
          f'kept {tex_ok}, steady {steady}; debug layer {"on" if run["debug_on"] else "NOT on"}, D3D12 errors '
          f'{run["errors"]}; exit {run["code"]}: {"ok" if good else "FAIL"}')
    # To compare (not checked): each of the two alone, then neither (as before: a fixed 515-nit white).
    for label, sets, env in (('black guard off', (), {'GLASIR_DLSS5_BLACK_GUARD': '0'}),
                             ('white 515, black guard on', ('dlss5.hdr_white_nits=515',), None),
                             ('white 515, black guard off: as before', ('dlss5.hdr_white_nits=515',),
                              {'GLASIR_DLSS5_BLACK_GUARD': '0'})):
        other = dlss5_dark_run(sets=sets, env=env, shots=3)
        ost = dark_stats(other)
        if ost is None:
            print(f'  dark hdr ({label}): a screenshot is missing (not checked)')
        else:
            print_dark(f'dark hdr ({label}; not checked)', other, ost)
    return good


def check_dlss5_dark(_):
    return keep_ini(dlss5_dark)


def check_dlss5_look(_):
    return keep_ini(lambda: all([dlss5_look('sdr'), dlss5_look('hdr')]))


# ------------------------------------------------------------------ dlss5_stable

# Dark HDR10 sources at 60 new frames a second (each frame new: dedup off).
# The texture is still unless panned; NOISE adds the capture's noise, new each frame.
STABLE_TEXTURE = 'testsrc2=size=1280x720:rate=60,hue=s=0.35,noise=alls=20,loop=loop=-1:size=1:start=0'
STABLE_FLAT = 'color=c=0x808080:s=1280x720:r=60,noise=alls=30,loop=loop=-1:size=1:start=0'
STABLE_DARK = 'format=gbrp16le,lutrgb=r=val*0.22:g=val*0.22:b=val*0.22'
STABLE_PQ = ('format=gbrpf32le,zscale=tin=iec61966-2-1:pin=bt709:min=gbr:rin=full:t=smpte2084:p=bt2020:'
             'm=bt2020nc:r=tv:npl=100,format=yuv420p10le')
STABLE_NOISE = ',noise=alls=2:allf=t'
# A 96 x 96 box at 100 nits moving 8 px a frame to the right (60 fps) over the flat background.
STABLE_BOX = "drawbox=x='mod(t*480\\,1100)':y=312:w=96:h=96:color=white:t=fill"
OWNER_DARK = os.path.join(APP, 'Captures', '20261213-221345-659', 'f01.png')
CAPTURE_STAMP = re.compile(r'\d{8}-\d{6}-\d{3}(-\d{1,2})?')


def png_size(path):
    with open(path, 'rb') as f:
        head = f.read(24)
    return int.from_bytes(head[16:20], 'big'), int.from_bytes(head[20:24], 'big')


def png_nits(path):
    """A 16-bit PQ (BT.2020) capture as luminance in nits, read with ffmpeg (PIL reads only its high bytes)."""
    w, h = png_size(path)
    raw = subprocess.run(['ffmpeg', '-v', 'error', '-i', path, '-f', 'rawvideo', '-pix_fmt', 'rgb48le', '-'],
                         capture_output=True, check=True).stdout
    pq = np.frombuffer(raw, np.uint16).reshape(h, w, 3).astype(np.float64) / 65535.0
    m1, m2, c1, c2, c3 = 0.1593017578125, 78.84375, 0.8359375, 18.8515625, 18.6875
    p = pq ** (1 / m2)
    lin = (np.maximum(p - c1, 0) / (c2 - c3 * p)) ** (1 / m1) * 10000.0
    return lin @ np.array([0.2627, 0.6780, 0.0593])


def stable_run(label, sets, source=None, vf='', inputs=None, env=None, timings=True):
    """Five frames in a row (nits) with DLSS 5 on and sets, and the resolve's GPU time; the folder is removed."""
    captures = os.path.join(APP, 'Captures')
    before = set(os.listdir(captures)) if os.path.isdir(captures) else set()
    r = Run('p010', size='1280x720', fps=60, game_fps=60, source=source, vf=vf, inputs=inputs,
            sets=['video.mode=hdr', 'video.rtx_hdr=0', 'frames.dedup=0', 'framegen.enabled=0',
                  'dlss5.enabled=on'] + list(sets),
            env=dict({'GLASIR_FRAMEGEN_CAPTURE_AFTER': '6'}, **(env or {})))
    frames, folder, ms = None, '', {}
    try:
        time.sleep(1.5)
        r.ipc('set_property', 'geometry', '1280x720')
        if 'dlss5.enabled=off' not in sets:
            wait_for(r, 'dlss5', 'on', 10)
        if timings:
            time.sleep(1.0)
            total, resolve = (median_ms(r, k, 2.0) for k in ('dlss5-ms', 'dlss5-resolve-ms'))
            ms = {'total': total, 'resolve': resolve}
        deadline = time.time() + 20
        while (r.ipc.user('captures') or 0) == 0 and time.time() < deadline:
            time.sleep(0.25)
        folder = r.ipc.user('capture') or ''
        errors = r.ipc.user('d3d12-errors')
        stability = r.ipc.user('dlss5-stability')
    finally:
        code = r.finish()
    try:
        if os.path.isdir(folder):
            frames = [png_nits(os.path.join(folder, f'f{i:02}.png')) for i in range(1, 6)
                      if os.path.exists(os.path.join(folder, f'f{i:02}.png'))]
    finally:
        # Only the folder this run made: the owner's captures stay.
        name = os.path.basename(folder)
        if folder and name not in before and CAPTURE_STAMP.fullmatch(name):
            shutil.rmtree(folder, ignore_errors=True)
    return {'label': label, 'frames': frames if frames and len(frames) == 5 else None, 'ms': ms, 'code': code,
            'exit_ok': clean_exit(code), 'errors': errors, 'stability': stability}


def flicker(frames, shift=0, region=np.s_[16:704, 16:1264]):
    """Shadows (1/20 to 5 nits): mean |frame-to-frame diff| over their mean, the temporal sd over their
    mean, the share of sign flips (consecutive diffs of opposite signs, both over 2 % of the level), the
    mean level (nits).
    shift: the pan in px a frame (each frame compared with the one before moved by it)."""
    ys = [f[region] for f in frames]
    if shift:
        k = abs(shift)
        ys = [np.roll(y, -shift * i, axis=1)[:, k * 5:-k * 5] for i, y in enumerate(ys)]
    stack = np.stack(ys)
    level = stack.mean(axis=0)
    mask = (level > 0.05) & (level < 5.0)
    d = np.diff(stack, axis=0)
    rel = float(np.abs(d)[:, mask].mean() / level[mask].mean())
    big = np.abs(d) > 0.02 * level
    flips = (np.sign(d[1:]) != np.sign(d[:-1])) & big[1:] & big[:-1]
    flip = float(flips[:, mask].mean())
    sd = float(np.sqrt(stack.var(axis=0)[mask].mean()) / level[mask].mean())
    return {'rel': rel, 'sd': sd, 'flip': flip, 'level': float(level[mask].mean()), 'share': float(mask.mean())}


def pan_shift(frames):
    """The pan in whole px a frame (f01 to f02 of the texture's middle)."""
    a, b = frames[0][200:520, 200:1080], frames[1][200:520, 200:1080]
    best = min(range(-12, 13), key=lambda s: np.abs(np.roll(b, -s, axis=1)[:, 16:-16] - a[:, 16:-16]).mean())
    return best


def box_trail(frames):
    """Over the box's rows: mean nits in the 40 px behind the box (where it was) less the 40 px ahead."""
    out = []
    for y in frames:
        rows = y[320:400]
        cols = np.where(np.median(rows, axis=0) > 30.0)[0]
        if len(cols) < 60:
            continue
        left, right = cols.min(), cols.max()
        if left < 60 or right > 1280 - 60:
            continue
        behind, ahead = rows[:, left - 48:left - 8], rows[:, right + 8:right + 48]
        out.append(float(behind.mean() - ahead.mean()))
    return float(np.mean(out)) if out else None


def dlss5_stable():
    ok = True
    levels = (('0.00', 'dlss5.stability=0'), ('0.70', 'dlss5.stability=0.7'), ('1.00', 'dlss5.stability=1'))
    # The last: whether DLSS 5's own flicker must fall. On the synthetic texture with noise it is the
    # model's answer to each frame's new noise (about 2 % more than the source's, whatever the trust
    # thresholds: tried at 4 times them, 2026-12-13), which a history cannot take out without holding
    # the noise back too: there it must only not grow.
    scenes = [('dark still', STABLE_TEXTURE, STABLE_DARK + ',' + STABLE_PQ, None, True),
              ('dark still + noise', STABLE_TEXTURE, STABLE_DARK + ',' + STABLE_PQ + STABLE_NOISE, None, False)]
    if os.path.exists(OWNER_DARK):
        # The owner's dark frame (16-bit PQ, BT.2020) held still, with the capture's noise.
        scenes.append(('owner dark frame + noise', None,
                       'scale=1280:720:flags=area,scale=out_color_matrix=bt2020nc:out_range=tv,format=yuv420p10le' +
                       STABLE_NOISE, ['-loop', '1', '-framerate', '60', '-i', OWNER_DARK], True))
    else:
        print(f'  {OWNER_DARK} is not there: the owner\'s dark frame is skipped')
    for name, source, vf, inputs, must_fall in scenes:
        res = {}
        for tag, setting in levels:
            res[tag] = stable_run(f'{name} {tag}', [setting], source=source, vf=vf, inputs=inputs)
        off = stable_run(f'{name} DLSS 5 off', ['dlss5.enabled=off'], source=source, vf=vf, inputs=inputs,
                         timings=False)
        if any(v['frames'] is None for v in list(res.values()) + [off]):
            print(f'  {name}: frames missing: FAIL')
            ok = False
            continue
        st = {k: flicker(v['frames']) for k, v in res.items()}
        so = flicker(off['frames'])
        # What DLSS 5 adds to the source's own flicker (its noise is the game's and stays): temporal sd
        # over the source's, in quadrature (the noise of different runs is not the same noise).
        # Without noise (the source does not flicker) it is all DLSS 5's: frame-to-frame |diff| (its sd
        # also has the model settling over the five frames, which is not flicker).
        clean = so['sd'] < 0.001
        excess = {t: v['rel'] if clean else float(np.sqrt(max(v['sd'] ** 2 - so['sd'] ** 2, 0.0)))
                  for t, v in st.items()}
        for tag in st:
            m = res[tag]['ms']
            print(f'  {name} stability {tag}: shadows {st[tag]["share"] * 100:.0f} % of the picture, level '
                  f'{st[tag]["level"]:.3f} nits; flicker |diff|/level {st[tag]["rel"] * 100:.2f} %, temporal sd '
                  f'{st[tag]["sd"] * 100:.2f} % (DLSS 5\'s own {excess[tag] * 100:.2f} %), sign flips '
                  f'{st[tag]["flip"] * 100:.1f} %; GPU resolve {m.get("resolve", 0):.3f} ms (DLSS 5 in all '
                  f'{m.get("total", 0):.2f}); exit {res[tag]["code"]}')
        print(f'  {name} DLSS 5 off (the source): level {so["level"]:.3f} nits; flicker {so["rel"] * 100:.2f} %, '
              f'temporal sd {so["sd"] * 100:.2f} %, sign flips {so["flip"] * 100:.1f} %')
        # DLSS 5's own flicker down by a quarter at 0.70 and no more at 1.00 (else: not up), the total
        # never up; the level within 3 %.
        if must_fall:
            less = excess['0.70'] <= 0.75 * excess['0.00'] and excess['1.00'] <= excess['0.70'] * 1.05
        else:
            less = all(excess[t] <= excess['0.00'] * 1.05 + 0.001 for t in excess)
        good = (less and all(st[t]['sd'] <= st['0.00']['sd'] * 1.03 for t in st) and
                all(abs(st[t]['level'] - st['0.00']['level']) <= 0.03 * st['0.00']['level'] for t in st) and
                all(v['exit_ok'] and v['stability'] == float(t) * 100 for t, v in res.items()) and off['exit_ok'])
        print(f'  {name}: {"ok" if good else "FAIL"}')
        ok = ok and good

    # The pan: the history followed along the motion vectors (a wrong sign finds another pixel: no gain).
    pan = {tag: stable_run(f'dark pan {tag}', [setting], source=STABLE_TEXTURE + ',scroll=h=0.003125',
                           vf=STABLE_DARK + ',' + STABLE_PQ) for tag, setting in levels}
    if any(v['frames'] is None for v in pan.values()):
        print('  dark pan: frames missing: FAIL')
        ok = False
    else:
        shifts = {t: pan_shift(v['frames']) for t, v in pan.items()}
        st = {t: flicker(v['frames'], shifts[t], region=np.s_[16:704, 16:1264]) for t, v in pan.items()}
        for t in st:
            print(f'  dark pan stability {t}: {shifts[t]} px a frame; motion-compensated flicker '
                  f'{st[t]["rel"] * 100:.2f} %, temporal sd {st[t]["sd"] * 100:.2f} %, sign flips {st[t]["flip"] * 100:.1f} %, level {st[t]["level"]:.3f} '
                  f'nits; exit {pan[t]["code"]}')
        good = (all(abs(s) == 4 for s in shifts.values()) and st['0.70']['rel'] < st['0.00']['rel'] * 0.9 and
                all(abs(st[t]['level'] - st['0.00']['level']) <= 0.04 * st['0.00']['level'] for t in st) and
                all(v['exit_ok'] for v in pan.values()))
        print(f'  dark pan: {"ok" if good else "FAIL"}')
        ok = ok and good

    # The moving box: nothing left behind it.
    box = {tag: stable_run(f'box {tag}', [setting], source=STABLE_FLAT,
                           vf=STABLE_DARK + ',' + STABLE_BOX + ',' + STABLE_PQ, timings=False)
           for tag, setting in levels}
    if any(v['frames'] is None for v in box.values()):
        print('  moving box: frames missing: FAIL')
        ok = False
    else:
        trail = {t: box_trail(v['frames']) for t, v in box.items()}
        print(f'  moving box (100 nits, 8 px a frame, over ~1.4 nits): behind less ahead (nits) '
              f'{ {t: (round(v, 4) if v is not None else None) for t, v in trail.items()} }')
        good = (all(v is not None for v in trail.values()) and
                all(trail[t] <= trail['0.00'] + 0.05 for t in trail) and all(v['exit_ok'] for v in box.values()))
        print(f'  moving box: {"ok" if good else "FAIL"}')
        ok = ok and good

    # The debug layer with stability on: SDR, HDR10, 50 %, 2 stack passes.
    for label, kind, sets in (('sdr', 'sdr', []), ('hdr', 'hdr', []),
                              ('hdr 50 % 2 passes', 'hdr', ['dlss5.resolution_scale=50', 'dlss5.passes=2']),
                              ('sdr 50 % 2 passes', 'sdr', ['dlss5.resolution_scale=50', 'dlss5.passes=2'])):
        r = Run('nv12' if kind == 'sdr' else 'p010', size='1280x720', fps=60, game_fps=30,
                sets=['video.mode=' + kind, 'video.rtx_hdr=0', 'frames.dedup=0', 'framegen.enabled=0',
                      'dlss5.enabled=on', 'dlss5.stability=0.7'] + sets,
                source=TEXTURE.format(size='1280x720') + ',scroll=h=0.003125',
                vf='scale=out_color_matrix=bt709:out_range=tv' if kind == 'sdr' else HDR10_MASTER,
                env={'GLASIR_D3D12_DEBUG': '1'})
        try:
            time.sleep(1.5)
            r.ipc('set_property', 'geometry', '1280x720')
            on = wait_for(r, 'dlss5', 'on', 15)
            time.sleep(3.0)
            r.ipc('script-message', 'glasir-dlss5-stability', '100')  # a setting's frame: no history read, its change kept
            time.sleep(0.5)
            r.ipc('script-message', 'glasir-dlss5-stability', '70')
            time.sleep(1.0)
            e0 = r.ipc.user('dlss5-evaluates') or 0
            time.sleep(1.0)
            e1 = r.ipc.user('dlss5-evaluates') or 0
            passes, size = r.ipc.user('dlss5-passes-now'), r.ipc.user('dlss5-size')
            errors = r.ipc.user('d3d12-errors')
        finally:
            code = r.finish()
        debug_on = any('debug layer on' in line for line in log_lines())
        for line in [line for line in log_lines() if 'D3D12 ERROR' in line][:5]:
            print('   log: ' + line)
        want_passes = 2 if 'passes' in label else 1
        good = on and debug_on and errors == 0 and e1 - e0 > 20 and passes == want_passes and clean_exit(code)
        print(f'  debug layer, {label}, stability 0.70: {"on" if debug_on else "NOT on"}, D3D12 errors {errors}, '
              f'{e1 - e0} evaluates a second, {passes} pass(es), model at {size}; exit {code}: '
              f'{"ok" if good else "FAIL"}')
        ok = ok and good
    return ok


def check_dlss5_stable(_):
    return keep_ini(dlss5_stable)


def check_menu_look(a):
    src = 'smptehdbars=size=1920x1080:rate=30'
    r = Run('nv12', size='1920x1080', sets=['video.mode=sdr', 'dlss5.enabled=on', 'framegen.enabled=1',
                                            'frames.dedup=1'], source=src)
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1920x1080')
    wait_for(r, 'dlss5', 'on', 15)
    time.sleep(3.0)
    hwnd = int(r.ipc.get('window-id'))
    r.ipc('script-message', 'glasir-menu-tab', 'quick')
    r.ipc('keypress', 'TAB')
    time.sleep(1.0)
    saved, ok = [], True
    tabs = ['quick', 'dlss5', 'frames', 'display']
    for tab in tabs:
        r.ipc('script-message', 'glasir-menu-tab', tab)
        time.sleep(1.2)
        shot = print_window(hwnd)
        drawn = shot[:, int(shot.shape[1] * 0.72):].std() > 10 and r.ipc.user('menu-tab') == tabs.index(tab)
        ok = ok and drawn
        path = os.path.join(tempfile.gettempdir(), f'glasir_menu_{tab}.png')
        Image.fromarray(shot).save(path)
        saved.append(path)
        print(f'  {tab}: {"drawn" if drawn else "NOT drawn"}{", " + path if getattr(a, "keep", False) else ""}')
    r.ipc('keypress', 'TAB')
    code = r.finish()
    if not getattr(a, 'keep', False):
        for p in saved:
            os.remove(p)
    good = ok and clean_exit(code)
    print(f'  menu at 1920x1080: exit {code}: {"ok" if good else "FAIL"}')
    return good


def shown_per_second(r, seconds):
    a = (r.ipc.user('presented') or 0, r.ipc.user('generated') or 0, r.ipc.get('estimated-frame-number') or 0,
         time.time())
    time.sleep(seconds)
    b = (r.ipc.user('presented') or 0, r.ipc.user('generated') or 0, r.ipc.get('estimated-frame-number') or 0,
         time.time())
    dt = b[3] - a[3]
    return (b[0] - a[0]) / dt, (b[1] - a[1]) / dt, (b[2] - a[2]) / dt


def nvidia_gpu():
    try:
        out = subprocess.run(['nvidia-smi', '-L'], capture_output=True, text=True, timeout=10).stdout
        return 'GPU' in out
    except (OSError, subprocess.SubprocessError):
        return False


def vfg_downloaded():
    return os.path.exists(os.path.join(APP, 'engine', 'nvidia-vfg', 'NVVideoEffects.dll'))


def check_reflex(_):
    if not nvidia_gpu():
        print('  no NVIDIA GPU: skipped')
        return True
    r = Run('nv12', fps=60, game_fps=30, sets=['video.mode=sdr', 'frames.dedup=1', 'framegen.enabled=1',
                                               'framegen.multiplier=2', 'video.low_latency=boost'])
    time.sleep(2.5)
    steps = [('boost (from the start)', None)]
    seen = []
    ok = True
    for name, mode in steps + [('off', 'off'), ('on', 'on'), ('boost', 'boost'), ('off again', 'off')]:
        if mode:
            r.ipc('script-message', 'glasir-low-latency', mode)
            time.sleep(1.5)  # the driver's word is read every half second
        want = (mode or 'boost')
        got, driver, offered = r.ipc.user('low-latency'), r.ipc.user('low-latency-driver'), r.ipc.user('reflex')
        shown = shown_per_second(r, 2)
        good = offered is True and got == want and driver == ('off' if want == 'off' else 'on') and abs(shown[0] - 60) < 7
        seen.append(good)
        print(f'  {name}: asked {got}, the driver says {driver}; {shown[0]:.1f} shown a second ({shown[2]:.1f} new): '
              f'{"ok" if good else "FAIL"}')
        ok = ok and good
    code = r.finish()
    taken = sum(1 for line in log_lines() if 'NVIDIA Reflex: low latency mode' in line)
    good = ok and taken >= 5 and clean_exit(code)
    print(f'  {taken} modes taken by the driver (glasir.log); exit {code}: {"ok" if good else "FAIL"}')
    return good


def block_means(img, n=16):
    """The picture's colours without its detail: the means of n x n blocks."""
    h, w = img.shape[0] // n * n, img.shape[1] // n * n
    return img[:h, :w].reshape(h // n, n, w // n, n, 3).mean(axis=(1, 3))


def same_colours(a, b):
    """Mean |difference| of the block means (8-bit): a scaling must not move colours."""
    return float(np.abs(block_means(a) - block_means(b)).mean()) if a is not None and b is not None else 99.0


def scaled_still(kind, sets, steps, env=None):
    """A still 640x360 picture in a 1280x720 window: each step's IPC messages, then its way, a screenshot and
    what IPC says. Returns (results, exit code, swap chains)."""
    size = '640x360'
    fmt = 'nv12' if kind == 'sdr' else 'p010'
    r = Run(fmt, size=size, sets=['video.mode=' + kind, 'video.rtx_hdr=0', 'video.sharpen=off',
                                  'video.scale_to=screen', 'framegen.enabled=0'] + sets,
            source=STILL.format(size=size),
            vf='scale=out_color_matrix=bt709:out_range=tv' if kind == 'sdr' else HDR10_MASTER, env=env)
    time.sleep(1.5)
    r.ipc('set_property', 'geometry', '1280x720')
    time.sleep(2.5)
    results = []
    for name, messages, keys in steps:
        for m, v in messages:
            r.ipc('script-message', m, v)
        time.sleep(1.5)
        shot = take_screenshot(r)
        info = {k: r.ipc.user(k) for k in ('scaling-way',) + tuple(keys)}
        results.append((name, shot, info))
    chains = r.ipc.user('swapchains')
    code = r.finish()
    return results, code, chains


def check_vsr(_):
    if not nvidia_gpu():
        print('  no NVIDIA GPU: skipped')
        return True
    ok = True
    for kind in ('sdr', 'hdr'):
        steps = [('VSR', [], ('vsr', 'upscale-ms')),
                 ('VSR + Supersample 4K', [('glasir-target', '2160')], ('vsr',)),
                 ('FSR 1', [('glasir-target', 'screen'), ('glasir-scaling', 'fsr')], ('vsr',)),
                 ('VSR again', [('glasir-scaling', 'vsr')], ('vsr',))]
        results, code, chains = scaled_still(kind, ['video.scaling=vsr'], steps)
        wants = {'VSR': 'RTX VSR to 1280x720', 'VSR + Supersample 4K': 'RTX VSR to 2560x1440, Lanczos (down)',
                 'FSR 1': 'FSR 1', 'VSR again': 'RTX VSR to 1280x720'}
        sharp = {}
        shots = {name: shot for name, shot, _ in results}
        colours = same_colours(shots['VSR'], shots['FSR 1'])
        print(f'  {kind} VSR against FSR 1, block means: mean |diff| {colours:.2f}')
        ok = ok and colours < 4
        for name, shot, info in results:
            valid = shot is not None and shot.shape == (720, 1280, 3) and shot.mean() > 20 and shot.std() > 20
            sharp[name] = sharpness(shot) if valid else 0
            way = info.get('scaling-way') or ''
            good = valid and way.startswith(wants[name]) and (info.get('vsr') == 'on') == name.startswith('VSR')
            if name == 'VSR':
                good = good and info.get('upscale-ms') == -1  # NVIDIA's timings stay out of IPC
            print(f'  {kind} {name}: way "{way}", vsr {info.get("vsr")}, sharpness {sharp[name]:.2f}: '
                  f'{"ok" if good else "FAIL"}')
            ok = ok and good
        good = chains == 1 and sharp['VSR'] > 0 and clean_exit(code)
        print(f'  {kind}: one swap chain ({chains}); exit {code}: {"ok" if good else "FAIL"}')
        ok = ok and good
    return ok


def check_rtx(a):
    if not nvidia_gpu():
        print('  no NVIDIA GPU: skipped')
        return True
    each = a.each
    pale = ("lutyuv=y='val*0.65+64':u='(val-512)*0.3+512':v='(val-512)*0.3+512'"
            f":enable='between(mod(t,{2 * each:g}),{each:g},{2 * each:g})'")
    r = Run('p010', sets=['video.mode=hdr', 'video.rtx_hdr=1', 'video.auto_found=sdr'],
            vf='format=yuv420p10le,' + pale, env={'GLASIR_SIGNAL_LOG': '1'})
    windows_hdr = r.ipc.user('windows-hdr')
    changes = []
    start = time.time()
    # Off and on again over IPC while the signal is SDR (the third part).
    menu = [(each * 2.3, 'off'), (each * 2.3 + 1.5, 'on')]
    shots = []
    while time.time() - start < each * 3 + 1:
        t = time.time() - start
        while menu and t >= menu[0][0]:
            print(f'  {t:5.1f} s  RTX HDR for SDR {menu[0][1]}')
            r.ipc('script-message', 'glasir-rtx-hdr', menu.pop(0)[1])
        now = (r.ipc.user('signal'), r.ipc.user('rtx-hdr'), r.ipc.user('output'))
        if not changes or changes[-1][1] != now:
            changes.append((t, now))
            print(f'  {t:5.1f} s  frames {now[0]}, RTX Video HDR {now[1]}, swap chain {now[2]}, '
                  f'way "{r.ipc.user("scaling-way")}"')
        if now[1] == 'on' and len(shots) < 1 and t > 2:
            shots.append(take_screenshot(r))
        time.sleep(0.2)
    if windows_hdr != 'on':
        # An SDR swap chain: RTX Video HDR is skipped (its HDR would only be tone-mapped back down).
        code = r.finish()
        skipped = all(c[1][1] == 'unavailable' and c[1][2] == 'sdr' for c in changes)
        good = skipped and clean_exit(code)
        print(f'  Windows HDR off: RTX Video HDR skipped throughout: {skipped}; exit {code}: {"ok" if good else "FAIL"}')
        return good
    # RTX Video HDR and VSR in one pass: the 1280x720 capture in a 1920x1080 window, at the next SDR part.
    r.ipc('script-message', 'glasir-scaling', 'vsr')
    r.ipc('set_property', 'geometry', '1920x1080')
    wait_for(r, 'rtx-hdr', 'on', each * 2 + 3)
    time.sleep(1.5)
    both = r.ipc.user('scaling-way') or ''
    chains = r.ipc.user('swapchains')
    code = r.finish()
    ends = [c[0] for c in changes[1:]] + [time.time() - start]
    changes = [c for c, end in zip(changes, ends) if end - c[0] >= 0.3]
    kinds = [('rtx' if c[1][1] == 'on' else c[1][0]) for c in changes]
    collapsed = [k for i, k in enumerate(kinds) if i == 0 or kinds[i - 1] != k]
    want_out = 'hdr10' if windows_hdr == 'on' else 'sdr'
    outs_ok = all(c[1][2] == want_out for c in changes)  # the screen stays in HDR throughout
    shot = shots[0] if shots else None
    shot_ok = shot is not None and shot.std() > 15 and shot.mean() > 15
    # SDR through RTX Video HDR, HDR (the signal), RTX again (the signal), HDR (switched off), RTX (on again);
    # before the first measurement the frames may start as HDR (Picture = HDR).
    if collapsed and collapsed[0] == 'hdr':
        collapsed = collapsed[1:]
    good = (collapsed[:5] == ['rtx', 'hdr', 'rtx', 'hdr', 'rtx'] and outs_ok and shot_ok and
            'RTX Video HDR, RTX VSR' in both and chains == 1 and clean_exit(code))
    print(f'  in order: {" -> ".join(collapsed)}; swap chain {want_out} throughout: {outs_ok}; screenshot with RTX '
          f'Video HDR {"valid" if shot_ok else "NOT valid"}; with VSR: "{both}"; swap chains {chains}; exit {code}: '
          f'{"ok" if good else "FAIL"}')
    return good


def check_nvsr(_):
    if not nvidia_gpu() or not vfg_downloaded():
        print('  no NVIDIA GPU or engine\\nvidia-vfg: skipped')
        return True
    ok = True
    for kind in ('sdr', 'hdr'):
        steps = [('NVIDIA SR', [], ('sr', 'upscale-ms', 'stages-ms')),
                 ('NVIDIA SR high', [('glasir-sr', 'high')], ('sr', 'scaling-quality')),
                 ('NVIDIA SR + Supersample 4K', [('glasir-target', '2160')], ('sr',)),
                 ('FSR 1', [('glasir-target', 'screen'), ('glasir-scaling', 'fsr')], ('sr',)),
                 ('NVIDIA SR again', [('glasir-scaling', 'nvidia'), ('glasir-sr', 'medium')], ('sr',))]
        results, code, chains = scaled_still(kind, ['video.scaling=nvidia', 'video.scaling_quality=medium'], steps)
        wants = {'NVIDIA SR': 'NVIDIA SR medium to 1280x720', 'NVIDIA SR high': 'NVIDIA SR high to 1280x720',
                 'NVIDIA SR + Supersample 4K': 'NVIDIA SR high to 2560x1440, Catmull-Rom to its place',
                 'FSR 1': 'FSR 1', 'NVIDIA SR again': 'NVIDIA SR medium to 1280x720'}
        shots = {name: shot for name, shot, _ in results}
        colours = same_colours(shots['NVIDIA SR'], shots['FSR 1'])
        print(f'  {kind} NVIDIA SR against FSR 1, block means: mean |diff| {colours:.2f}')
        ok = ok and colours < 4
        for name, shot, info in results:
            valid = shot is not None and shot.shape == (720, 1280, 3) and shot.mean() > 20 and shot.std() > 20
            way = info.get('scaling-way') or ''
            good = valid and way.startswith(wants[name]) and (info.get('sr') == 'on') == name.startswith('NVIDIA')
            if name == 'NVIDIA SR':
                good = good and info.get('upscale-ms') == -1 and info.get('stages-ms') == -1
            print(f'  {kind} {name}: way "{way}", sr {info.get("sr")}, screenshot {"valid" if valid else "NOT valid"}: '
                  f'{"ok" if good else "FAIL"}')
            ok = ok and good
        held = any('device is held to the end' in line for line in log_lines())
        timings = [line for line in log_lines() if ' ms' in line and 'NVIDIA' in line]
        good = chains == 1 and held and not timings and clean_exit(code)
        print(f'  {kind}: one swap chain ({chains}), the device held: {held}, NVIDIA timings in the log: '
              f'{len(timings)}; exit {code}: {"ok" if good else "FAIL"}')
        ok = ok and good
    return ok


def check_vfg(_):
    if not nvidia_gpu() or not vfg_downloaded():
        print('  no NVIDIA GPU or engine\\nvidia-vfg: skipped')
        return True
    r = Run('nv12', fps=60, game_fps=30, sets=['video.mode=sdr', 'frames.dedup=1', 'framegen.enabled=1',
                                               'framegen.multiplier=2', 'framegen.method=nvidia',
                                               'framegen.nvidia_quality=auto'])
    time.sleep(2)
    started = wait_for(r, 'vfg', 'on', 15)
    time.sleep(2)
    ok = True
    rows = []
    for name, messages in [('auto', []), ('low', [('glasir-nvidia-quality', 'low')]),
                           ('glasir', [('glasir-framegen-method', 'glasir')]),
                           ('nvidia again (low)', [('glasir-framegen-method', 'nvidia')]),
                           ('auto again', [('glasir-nvidia-quality', 'auto')])]:
        for m, v in messages:
            r.ipc('script-message', m, v)
        time.sleep(3)
        vfg, mode, method = r.ipc.user('vfg'), r.ipc.user('vfg-mode'), r.ipc.user('framegen-method')
        shown = shown_per_second(r, 3)
        want_vfg = 'off' if name == 'glasir' else 'on'
        good = vfg == want_vfg and abs(shown[0] - 60) < 8 and (name != 'low' or mode == 'low')
        rows.append(f'  {name}: method {method}, vfg {vfg} ({mode}); {shown[0]:.1f} shown a second, {shown[1]:.1f} '
                    f'in between: {"ok" if good else "FAIL"}')
        ok = ok and good
    shot = take_screenshot(r)
    code = r.finish()
    for row in rows:
        print(row)
    timings = [line for line in log_lines() if ' ms' in line and 'NVIDIA' in line]
    good = started and ok and shot is not None and shot.std() > 20 and not timings and clean_exit(code)
    print(f'  started: {started}; NVIDIA timings in the log: {len(timings)}; exit {code}: {"ok" if good else "FAIL"}')
    return good


def check_nvidia_dlss5(_):
    if not nvidia_gpu() or not vfg_downloaded():
        print('  no NVIDIA GPU or engine\\nvidia-vfg: skipped')
        return True
    ok = True
    crash_log = os.path.join(APP, 'engine', 'RenoDX-DLSS5-crash.log')
    for name, size, sets, key in [
            ('DLSS 5 + NVIDIA Video Frame Generation', '1280x720',
             ['framegen.enabled=1', 'framegen.method=nvidia', 'framegen.nvidia_quality=medium'], 'vfg'),
            ('DLSS 5 + NVIDIA SR', '640x360', ['framegen.enabled=0', 'video.scaling=nvidia'], 'sr')]:
        crashes = os.path.getsize(crash_log) if os.path.exists(crash_log) else 0
        src = TEXTURE.format(size=size) + ',scroll=h=0.003125'
        r = Run('nv12', size=size, fps=60, game_fps=30,
                sets=['video.mode=sdr', 'frames.dedup=1', 'dlss5.enabled=on'] + sets, source=src)
        time.sleep(1.5)
        r.ipc('set_property', 'geometry', '1280x720')
        d5 = wait_for(r, 'dlss5', 'on', 15)
        nv = wait_for(r, key, 'on', 15)
        e0 = r.ipc.user('dlss5-evaluates') or 0
        time.sleep(4)
        e1 = r.ipc.user('dlss5-evaluates') or 0
        way = r.ipc.user('scaling-way')
        code = r.finish()
        crashed = (os.path.getsize(crash_log) if os.path.exists(crash_log) else 0) != crashes
        good = d5 and nv and e1 - e0 > 60 and code == 0 and not crashed and clean_exit(code)
        print(f'  {name}: DLSS 5 {"on" if d5 else "NOT on"} ({e1 - e0} evaluates in 4 s), {key} '
              f'{"on" if nv else "NOT on"}, way "{way}"; exit {code}{", a new crash logged" if crashed else ""}: '
              f'{"ok" if good else "FAIL"}')
        ok = ok and good
    return ok


def png_depth(path):
    """A PNG's bits per channel (IHDR), 0 if it is not one."""
    with open(path, 'rb') as f:
        head = f.read(26)
    return head[24] if head[:8] == b'\x89PNG\r\n\x1a\n' and head[12:16] == b'IHDR' else 0


def png_rgb(path):
    """A PNG as an RGB array in 0-255 (PIL reads a 16-bit RGBA one by its high bytes)."""
    return np.asarray(Image.open(path).convert('RGB'), np.float64)


def bug_report_run(kind):
    """F9 and the IPC message on 2x frame generation, then the timed capture: (ok, lines)."""
    captures, reports = os.path.join(APP, 'Captures'), os.path.join(APP, 'Bug reports')

    def listing(folder):
        return set(os.listdir(folder)) if os.path.isdir(folder) else set()

    hdr = kind == 'hdr'
    sets = ['frames.dedup=1', 'framegen.enabled=1', 'framegen.multiplier=2']
    sets += ['video.mode=hdr', 'video.rtx_hdr=0'] if hdr else ['video.mode=sdr']
    caps_before, zips_before = listing(captures), listing(reports)
    made_caps, made_zips, lines, ok = set(), set(), [], True
    try:
        r = Run('p010' if hdr else 'nv12', fps=60, game_fps=30, sets=sets)
        try:
            time.sleep(3)
            output = r.ipc.user('output')
            want_depth = 16 if output == 'hdr10' else 8
            for trigger in ('keypress F9', 'script-message glasir-bug-report'):
                n0, c0 = r.ipc.user('bug-reports') or 0, r.ipc.user('captures') or 0
                r.ipc(*trigger.split())
                deadline = time.time() + 30
                while (r.ipc.user('bug-reports') or 0) == n0 and time.time() < deadline:
                    time.sleep(0.25)
                folder = r.ipc.user('capture') or ''
                saved = (r.ipc.user('captures') or 0) > c0 and os.path.isdir(folder)
                new_caps, new_zips = listing(captures) - caps_before - made_caps, listing(reports) - zips_before - made_zips
                made_caps |= new_caps
                made_zips |= new_zips
                names = sorted(os.listdir(folder)) if saved else []
                reals = [f'f{i:02}.png' for i in range(1, 6)]
                betweens = [f'between_f{i:02}_f{i + 1:02}.png' for i in range(1, 5)]
                files_ok = all(n in names for n in reals + betweens)
                depths = {png_depth(os.path.join(folder, n)) for n in names} if files_ok else set()
                moving = valid = False
                if files_ok:
                    first = png_rgb(os.path.join(folder, reals[0]))
                    last = png_rgb(os.path.join(folder, reals[-1]))
                    mid = png_rgb(os.path.join(folder, betweens[1]))
                    size_ok = first.shape[:2] == (r.height, r.width)
                    moving = np.abs(first - last).mean() > 2
                    valid = size_ok and all(x.std() > 15 for x in (first, last, mid))
                zip_ok, zip_detail = False, 'no new zip'
                if len(new_zips) == 1:
                    with zipfile.ZipFile(os.path.join(reports, next(iter(new_zips)))) as z:
                        inside = set(z.namelist())
                    base = os.path.basename(folder)
                    jpgs = [f'{base}/{n[:-4]}.jpg' for n in reals + betweens]
                    zip_ok = all(j in inside for j in jpgs) and {'glasir.ini', 'logs/glasir.log'} <= inside
                    zip_detail = (f'{next(iter(new_zips))}: {sum(j in inside for j in jpgs)}/9 JPEGs, glasir.ini '
                                  f'{"in" if "glasir.ini" in inside else "MISSING"}, logs/glasir.log '
                                  f'{"in" if "logs/glasir.log" in inside else "MISSING"}')
                good = saved and files_ok and depths == {want_depth} and moving and valid and zip_ok
                lines.append(f'{kind} {trigger}: {len(names)} files in {os.path.basename(folder) or "(none)"} '
                             f'({", ".join(str(d) for d in sorted(depths)) or "?"}-bit, swap chain {output}), real '
                             f'frames {"move" if moving else "DO NOT move"}, pictures {"valid" if valid else "NOT valid"}'
                             f'; {zip_detail}: {"ok" if good else "FAIL"}')
                ok = ok and good
            code = r.finish()
        except BaseException:
            r.finish()
            raise
        good = clean_exit(code)
        lines.append(f'{kind} exit {code}: {"ok" if good else "FAIL"}')
        ok = ok and good

        # The timed capture: frames, no report.
        z0 = listing(reports) - zips_before - made_zips
        r = Run('p010' if hdr else 'nv12', fps=60, game_fps=30, sets=sets, env={'GLASIR_FRAMEGEN_CAPTURE_AFTER': '2'})
        try:
            deadline = time.time() + 20
            while (r.ipc.user('captures') or 0) == 0 and time.time() < deadline:
                time.sleep(0.25)
            folder, reports_made = r.ipc.user('capture') or '', r.ipc.user('bug-reports') or 0
        finally:
            code = r.finish()
        new_caps = listing(captures) - caps_before - made_caps
        made_caps |= new_caps
        new_zips = listing(reports) - zips_before - made_zips - z0
        made_zips |= new_zips
        count = len(os.listdir(folder)) if os.path.isdir(folder) else 0
        good = count == 9 and reports_made == 0 and not new_zips and clean_exit(code)
        lines.append(f'{kind} GLASIR_FRAMEGEN_CAPTURE_AFTER=2: {count} files, {reports_made} reports, exit {code}: '
                     f'{"ok" if good else "FAIL"}')
        ok = ok and good
    finally:
        # Only what this check made: the owner's own captures and reports stay.
        stamp = re.compile(r'\d{8}-\d{6}-\d{3}(-\d{1,2})?')
        for name in made_caps:
            if stamp.fullmatch(name):
                shutil.rmtree(os.path.join(captures, name), ignore_errors=True)
        for name in made_zips:
            if name.startswith('Glasir-bug-report-') and name.endswith('.zip'):
                os.remove(os.path.join(reports, name))
        if os.path.isdir(captures) and not os.listdir(captures) and not caps_before:
            os.rmdir(captures)
        lines.append(f'{kind}: removed {len(made_caps)} capture folder(s) and {len(made_zips)} zip(s) it made')
    return ok, lines


def check_bug_report(_):
    ok = True
    for kind in ('sdr', 'hdr'):
        good, lines = bug_report_run(kind)
        for line in lines:
            print('  ' + line)
        ok = ok and good
    return ok


CHECKS = {'play': check_play, 'hdr': check_hdr, 'switch': check_switch, 'colours': check_colours, 'chroma': check_chroma,
          'overlay': check_overlay, 'seam': check_seam, 'order': check_order, 'scaling': check_scaling,
          'sharpen': check_sharpen, 'aa': check_aa, 'dlaa': check_dlaa,
          'framegen': check_framegen, 'fg_overlay': check_fg_overlay, 'heap': check_heap, 'dlss5': check_dlss5,
          'dlss5_tune': check_dlss5_tune, 'dlss5_scale': check_dlss5_scale, 'dlss5_look': check_dlss5_look,
          'dlss5_dark': check_dlss5_dark, 'dlss5_stable': check_dlss5_stable, 'menu_look': check_menu_look, 'reflex': check_reflex,
          'vsr': check_vsr, 'rtx': check_rtx, 'nvsr': check_nvsr, 'vfg': check_vfg, 'nvidia_dlss5': check_nvidia_dlss5,
          'bug_report': check_bug_report}


def main():
    p = argparse.ArgumentParser()
    p.add_argument('checks', nargs='*', choices=[[]] + sorted(CHECKS), default=[])
    p.add_argument('--each', type=float, default=6, help='switch: seconds of each kind of signal')
    p.add_argument('--keep', action='store_true', help='menu_look: keep the captures in %%TEMP%%')
    a = p.parse_args()
    names = a.checks or list(CHECKS)
    failed = []

    def run_all():
        for name in names:
            print(f'{name}:', flush=True)
            try:
                if not CHECKS[name](a):
                    failed.append(name)
            except Exception as e:  # noqa: BLE001 - a broken check is a failed one
                print(f'  {type(e).__name__}: {e}')
                failed.append(name)

    # glasir.ini is the owner's: what the checks' --set values leave in it at
    # exit goes back to how it was.
    keep_ini(run_all)
    print('FAIL: ' + ', '.join(failed) if failed else 'PASS')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
