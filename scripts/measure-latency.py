#!/usr/bin/env python3
"""How late is the picture? Measure the ffplay part of kepyur's live path, without the adapter.

Writes time-coded 720x480 rgb0 frames (a uniform grey that steps 0..255 every 8 ms, so its value says when the
frame was sent) into ffplay the way kp_live does, then samples the centre pixel of ffplay's window off the screen
and compares the two: that is the send-to-photons latency of the preview path (pipe, ffplay's buffers and clock,
and the desktop compositor). The adapter, the demod and the decoder are not in it.

  python scripts/measure-latency.py                    # the flag set kepyur uses now
  python scripts/measure-latency.py --args "-hide_banner -loglevel error -f rawvideo -pixel_format rgb0 \
      -video_size 720x480 -framerate 60 -flags low_delay -fflags nobuffer+flush_packets -probesize 32 \
      -analyzeduration 0 -i -"
  python scripts/measure-latency.py --seconds 8 --fps 60 --csv runs/latency.csv

Needs ffplay on PATH (or --ffplay PATH). Stdlib only: the sampling is GDI through ctypes.
"""
import argparse
import ctypes
import glob
import os
import shutil
import sys
import subprocess
import threading
import time

STEP_MS = 8  # one grey step; the latency is resolved to this
WHITE = 255  # never used by the ladder, so "no picture yet" is distinguishable

APP_ARGS = ("-hide_banner -loglevel error -f rawvideo -pixel_format rgb0 -video_size {size} -framerate {fps} "
            "-fflags nobuffer -flags low_delay -i -")

# Named flag sets to compare (--profile), so no shell quoting is needed to run the comparisons.
PROFILES = {
    "current": APP_ARGS,  # what kp_live's viewers pass today
    "sync": APP_ARGS.replace("-i -", "-sync video -i -"),
    "direct": APP_ARGS.replace("-i -", "-sync video -avioflags direct -probesize 32 -analyzeduration 0 -framedrop -i -"),
    "flush": APP_ARGS.replace("-fflags nobuffer", "-fflags nobuffer+flush_packets"),
}

T0 = time.perf_counter()
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))  # .../kepyur


def now_ms():
    return int((time.perf_counter() - T0) * 1000)


def grey_at(t_ms):
    return int((t_ms // STEP_MS) % 256)


# ---- the writer: 720x480 frames of one grey, at the frame rate the app uses ----
def write_frames(pipe, size, fps, stop, sends, burst=0, burst_at=0.0, steady=None):
    """One frame per period; `burst` frames with no pacing at burst_at s (a stalled USB pipe in the real thing).
    steady: send that grey every time instead of the ladder (for --steady)."""
    w, h = (int(v) for v in size.lower().split("x"))
    period = 1.0 / fps
    burst_left = max(burst, 0)
    n = 0
    t_start = time.perf_counter()
    try:
        while not stop.is_set():
            if burst_left and time.perf_counter() - t_start >= burst_at:
                for _ in range(burst_left):  # as fast as the pipe takes them, no pacing
                    g = steady if steady is not None else grey_at(now_ms())
                    pipe.write(bytes([g, g, g, 255]) * (w * h))
                    sends.append((now_ms(), g))
                burst_left = 0
                n = 0
                t_start = time.perf_counter()  # the pacing starts over after the burst
                continue
            g = steady if steady is not None else grey_at(now_ms())
            pipe.write(bytes([g, g, g, 255]) * (w * h))  # rgb0: every pixel the same grey
            pipe.flush()
            sends.append((now_ms(), g))
            n += 1
            delay = t_start + n * period - time.perf_counter()
            if delay > 0:
                time.sleep(delay)
    except (BrokenPipeError, OSError, ValueError):
        pass


# ---- the sampler: the centre of ffplay's window, through GDI ----
class RECT(ctypes.Structure):
    _fields_ = [("left", ctypes.c_long), ("top", ctypes.c_long), ("right", ctypes.c_long),
                ("bottom", ctypes.c_long)]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [("biSize", ctypes.c_uint32), ("biWidth", ctypes.c_int32), ("biHeight", ctypes.c_int32),
                ("biPlanes", ctypes.c_uint16), ("biBitCount", ctypes.c_uint16),
                ("biCompression", ctypes.c_uint32), ("biSizeImage", ctypes.c_uint32),
                ("biXPelsPerMeter", ctypes.c_int32), ("biYPelsPerMeter", ctypes.c_int32),
                ("biClrUsed", ctypes.c_uint32), ("biClrImportant", ctypes.c_uint32)]


class BITMAPINFO(ctypes.Structure):
    _fields_ = [("bmiHeader", BITMAPINFOHEADER), ("bmiColors", ctypes.c_uint32 * 3)]


class ScreenSampler:
    SRCCOPY = 0x00CC0020

    def __init__(self, title, box=8):
        self.box = box
        self.user32 = ctypes.WinDLL("user32")
        self.gdi32 = ctypes.WinDLL("gdi32")
        try:
            ctypes.WinDLL("shcore").SetProcessDpiAwareness(2)  # physical pixels, not scaled ones
        except (AttributeError, OSError):
            self.user32.SetProcessDPIAware()
        self.hwnd = None
        while True:
            self.hwnd = self.user32.FindWindowW(None, title)
            if self.hwnd:
                break
            if time.perf_counter() - T0 > 15:
                raise SystemExit("ffplay never opened a window")
            time.sleep(0.05)
        time.sleep(0.3)  # let it be mapped and drawn once
        # on top and in front: the read below is off the screen, so nothing may cover it
        self.user32.SetWindowPos.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int,
                                             ctypes.c_int, ctypes.c_int, ctypes.c_uint]
        self.user32.SetWindowPos(ctypes.c_void_p(self.hwnd), ctypes.c_void_p(-1), 0, 0, 0, 0, 0x0001 | 0x0002 | 0x0040)
        self.user32.SetForegroundWindow(ctypes.c_void_p(self.hwnd))
        time.sleep(0.2)
        self.dc = self.user32.GetDC(0)
        self.mem = self.gdi32.CreateCompatibleDC(self.dc)
        self.bmi = BITMAPINFO()
        h = self.bmi.bmiHeader
        h.biSize = ctypes.sizeof(BITMAPINFOHEADER)
        h.biWidth = box
        h.biHeight = -box  # top-down
        h.biPlanes = 1
        h.biBitCount = 32
        self.gdi32.CreateDIBSection.restype = ctypes.c_void_p
        self.bits = ctypes.c_void_p()
        dib = self.gdi32.CreateDIBSection(self.dc, ctypes.byref(self.bmi), 0, ctypes.byref(self.bits), None, 0)
        self.gdi32.SelectObject(self.mem, ctypes.c_void_p(dib))
        self._dib = dib

    def sample(self):
        """Grey of the centre pixel; None if the window is not there / not a pixel we can read."""
        rc = RECT()
        if not self.user32.GetClientRect(self.hwnd, ctypes.byref(rc)):
            return None
        pt = ctypes.c_long * 2
        origin = pt(0, 0)
        self.user32.ClientToScreen(self.hwnd, ctypes.byref(origin))
        x = origin[0] + (rc.right - rc.left) // 2 - self.box // 2
        y = origin[1] + (rc.bottom - rc.top) // 2 - self.box // 2
        if not self.gdi32.BitBlt(self.mem, 0, 0, self.box, self.box, self.dc, x, y, self.SRCCOPY):
            return None
        buf = (ctypes.c_ubyte * (self.box * self.box * 4)).from_address(self.bits.value)
        return buf[0]  # blue channel; a grey has all three equal

    def close(self):
        try:
            self.user32.SetWindowPos(ctypes.c_void_p(self.hwnd), ctypes.c_void_p(-2), 0, 0, 0, 0, 0x0001 | 0x0002)
            self.gdi32.DeleteDC(self.mem)
            self.user32.ReleaseDC(0, self.dc)
        except (AttributeError, OSError):
            pass


def find_ffplay(given=None):
    """The real ffplay, not a package manager's shim (killing a shim leaves its child running)."""
    if given:
        return given
    cands = [shutil.which("ffplay")]
    cands += glob.glob(r"C:\ProgramData\chocolatey\lib\ffmpeg*\tools\ffmpeg\bin\ffplay.exe")
    cands += glob.glob(os.path.join(os.environ.get("ProgramFiles", r"C:\Program Files"), "**", "ffplay.exe"),
                       recursive=False)
    for c in cands:
        if c and os.path.exists(c) and os.path.getsize(c) > 2_000_000:  # a shim is a few KB
            return c
    for c in cands:
        if c and os.path.exists(c):
            return c
    raise SystemExit("ffplay not found; pass --ffplay <path>")


def build_cmd(ffplay, ffargs, title):
    cmd = [ffplay] + ffargs.split()
    if cmd[-2:] == ["-i", "-"]:
        return cmd[:-2] + ["-window_title", title, "-i", "-"]
    return cmd + ["-window_title", title]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--viewer", default="ffplay", choices=["ffplay", "kp_view"], help="what shows the frames")
    ap.add_argument("--kp-view", default=None, help="kp_view.exe (default: this repo's build/windows)")
    ap.add_argument("--viewer-args", default="", help="extra arguments for kp_view, e.g. --no-vsync")
    ap.add_argument("--ffplay", default=None, help="ffplay to run (default: found, avoiding package-manager shims)")
    ap.add_argument("--size", default="720x480")
    ap.add_argument("--fps", type=int, default=60)
    ap.add_argument("--seconds", type=float, default=6.0, help="how long to measure, once the window is there")
    ap.add_argument("--warmup", type=float, default=1.5, help="seconds of frames to ignore first (a steady state)")
    ap.add_argument("--burst", type=int, default=0, help="frames written with no pacing (a stalled pipe)")
    ap.add_argument("--burst-at", type=float, default=2.0, help="when the burst happens, from the first frame")
    ap.add_argument("--args", default=None, help="ffplay arguments, one string (default: --profile)")
    ap.add_argument("--profile", default="current", choices=sorted(PROFILES), help="a named flag set to compare")
    ap.add_argument("--title", default="kepyur latency probe")
    ap.add_argument("--csv", help="write the samples (time_ms, grey, latency_ms) here")
    ap.add_argument("--steady", type=int, default=None, metavar="GREY",
                    help="send this grey constantly instead of the ladder, and report how often the window is NOT "
                         "showing it: a flicker test (black flashes, torn frames) that needs no eyes")
    args = ap.parse_args()

    if args.viewer == "kp_view":
        exe = args.kp_view or os.path.join(ROOT, "build", "windows", "kp_view.exe")
        if not os.path.exists(exe):
            raise SystemExit(f"kp_view not found: {exe} (build it: scripts/build-windows.sh)")
        cmd = [exe, "--size", args.size, "--title", args.title] + args.viewer_args.split()
        label = "kp_view " + args.viewer_args if args.viewer_args else "kp_view"
    else:
        ffargs = args.args if args.args is not None else PROFILES[args.profile].format(size=args.size, fps=args.fps)
        cmd = build_cmd(find_ffplay(args.ffplay), ffargs, args.title)
        label = f"ffplay {args.profile}"
    print(f"[{label}] " + " ".join(cmd), flush=True)

    sends = []
    stop = threading.Event()
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW)
    # frames first: ffplay opens its window when it has one (and in the app the adapter is still coming up)
    threading.Thread(target=write_frames,
                     args=(proc.stdin, args.size, args.fps, stop, sends, args.burst, args.burst_at, args.steady),
                     daemon=True).start()

    sampler = ScreenSampler(args.title)
    print(f"window {sampler.hwnd:#x}; measuring for {args.seconds:g} s after {args.warmup:g} s", flush=True)
    time.sleep(args.warmup)
    samples = []  # (time_ms, grey)
    t_end = time.perf_counter() + args.seconds
    while time.perf_counter() < t_end:
        g = sampler.sample()
        if g is not None:
            samples.append((now_ms(), g))
        time.sleep(0.002)
    stop.set()
    sampler.close()
    try:
        proc.stdin.close()
    except OSError:
        pass
    proc.kill()
    proc.wait()

    if args.steady is not None:
        # flicker test: one grey all the time, so anything that is not that grey is a flash, a black frame or a tear
        want = args.steady
        bad = [(t, g) for t, g in samples if abs(g - want) > 8]
        dark = [(t, g) for t, g in samples if g < 8]
        print(f"steady grey {want}: {len(samples)} samples in {args.seconds:g} s")
        print(f"  not showing it: {len(bad)} ({100.0 * len(bad) / max(1, len(samples)):.2f} %), "
              f"black-ish: {len(dark)} ({100.0 * len(dark) / max(1, len(samples)):.2f} %)")
        if bad:
            worst = sorted({g for _, g in bad} - {want})
            print(f"  greys seen instead: {worst[:12]}{' ...' if len(worst) > 12 else ''}")
            print(f"  first at {bad[0][0]} ms (grey {bad[0][1]}), last at {bad[-1][0]} ms")
        return

    # each sample -> the newest frame of that grey that was sent at or before it
    by_grey = {}
    for t_send, g in sends:
        by_grey.setdefault(g, []).append(t_send)
    lat, used = [], []
    for t_ms, g in samples:
        cand = [c for c in by_grey.get(g, ()) if c <= t_ms]
        if not cand:
            continue
        lat.append(t_ms - cand[-1])
        used.append((t_ms, g, t_ms - cand[-1]))
    if not lat:
        raise SystemExit(f"no usable samples ({len(samples)} read, {len(sends)} frames sent): "
                         "is ffplay's window on screen and uncovered?")
    lat.sort()

    def pct(p):
        return lat[min(len(lat) - 1, int(len(lat) * p))]

    print(f"frames sent {len(sends)}, samples {len(samples)}, matched {len(lat)}")
    distinct = len({g for _, g in samples})
    if distinct < 16:
        print(f"WARNING: only {distinct} distinct greys were read - the window was probably covered", flush=True)
    print(f"latency ms: min {lat[0]}  p50 {pct(0.5)}  p90 {pct(0.9)}  p95 {pct(0.95)}  max {lat[-1]}"
          f"  (grey step {STEP_MS} ms)")
    if args.csv:
        with open(args.csv, "w") as f:
            f.write("time_ms,grey,latency_ms\n")
            for t, g, l in used:
                f.write(f"{t},{g},{l}\n")
        print(f"wrote {args.csv}")


if __name__ == "__main__":
    main()
