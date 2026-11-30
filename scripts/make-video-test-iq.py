#!/usr/bin/env python3
"""A synthetic NTSC composite-video IQ recording for kp_sim: the whole decoder chain, without an adapter or a VTX.

Writes 40 MS/s cs16 (I,Q interleaved, LA value << 4) of an FM carrier whose instantaneous frequency follows a
standard 525-line composite baseband: 4.7 us hsync, 9.4 us to the first active sample, 52.6 us of picture,
1.56 us front porch, 3 lines of broad pulses, 3 of equalising pulses, 12 blank lines, 240 active lines, 4 blank
lines - 263 lines a field, so every field is "odd" and no line doubling is needed (DecoderOpts::fields).

Picture: a ramp with a bright bar that moves 12 px a field, so frames visibly advance.

  python scripts/make-video-test-iq.py --fields 60 build/windows/video-test.cs16   # 1 s, 160 MB
  KP_SIM_FILE=build/windows/video-test.cs16 build/windows/kp_sim.exe --watch 5770 --gain 15

The recording plays back at kp_sim's 5770 MHz; the decoder should log "video: acquired ... NTSC" and the status
`video.locked` true at ~59.8 fps.
"""
import argparse
import os
import sys

import numpy as np

FS = 40e6
T_US = 63.5556  # NTSC line
WIDTH = 720
ACTIVE = 240
SYNC_US, A0_US, AW_US = 4.7, 9.4, 52.6
FSC = 3.579545  # colour subcarrier, MHz
BURST_US, BURST_LEN_US, BURST_A = 5.6, 2.5, 0.12
# video levels: sync, blank, white
SYNC, BLANK, WHITE = 0.0, 0.3, 1.0
BLANK_LINES_TOP, FIRST_ACTIVE, LINES_PER_FIELD = 12, 18, 263

def line_video(kind, content, field, n):
    """One line's baseband samples (n of them), kind: 'sync' (broad), 'eq' (equalising), 'blank', 'active'."""
    us = np.arange(n) / FS * 1e6
    v = np.full(n, BLANK, np.float32)
    if kind == "sync":  # 27.1 low, 4.7 high, 27.1 low, 4.7 high: two broad pulses, the line mostly low
        for a, b in ((0.0, 27.1), (31.8, 58.9)):
            v[(us >= a) & (us < b)] = SYNC
    elif kind == "eq":  # 2.3 low, 29.5 high, twice: equalising pulses
        for a, b in ((0.0, 2.3), (31.8, 34.1)):
            v[(us >= a) & (us < b)] = SYNC
    elif kind == "blank" or kind == "active":
        v[us < SYNC_US] = SYNC  # the hsync pulse
    if kind == "active":
        m = (us >= A0_US) & (us < A0_US + AW_US)
        if content is not None:
            # 720 picture columns across the 52.6 us active window, sample and hold
            col = np.clip(((us[m] - A0_US) / AW_US * WIDTH).astype(int), 0, WIDTH - 1)
            v[m] = content[field % content.shape[0]][col]
    if kind in ("blank", "active"):
        # the colour burst, 5.6-8.1 us: real NTSC has one, and it is what tells the aquisition which way up the
        # signal is (without it the blank run of the back porch mirrors the hsync and both polarities fit)
        b = (us >= BURST_US) & (us < BURST_US + BURST_LEN_US)
        v[b] += BURST_A * np.sin(2 * np.pi * FSC * us[b] * 1e-6)
    return v


def make_content(fields):
    """fields x WIDTH luma: a ramp plus a bar 12 px further along each field."""
    y, x = np.mgrid[0:fields, 0:WIDTH].astype(np.float32)
    bar = ((x - (y * 12) % WIDTH + WIDTH) % WIDTH) < 60
    luma = BLANK + (WHITE - BLANK) * (0.25 + 0.5 * x / WIDTH)
    return np.where(bar, WHITE, luma).astype(np.float32)


def field_lines(content, field):
    # broad pulses start at line 0, so the first active line is number 18: DecoderOpts' skip
    lines = ["sync"] * 3 + ["eq"] * 3 + ["blank"] * BLANK_LINES_TOP + ["active"] * ACTIVE + ["blank"] * 5
    assert len(lines) == LINES_PER_FIELD, len(lines)
    return lines


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", nargs="?", default="video-test.cs16")
    ap.add_argument("--fields", type=int, default=60, help="fields to write (263 lines each; 59.8 a second)")
    ap.add_argument("--amplitude", type=float, default=1200, help="carrier amplitude in LA counts (12-bit: 2047 max)")
    ap.add_argument("--deviation", type=float, default=4.4e6, help="peak-to-peak FM deviation in Hz")
    ap.add_argument("--invert", action="store_true", help="sync at the top of the band instead")
    args = ap.parse_args()

    content = make_content(args.fields)
    spb = args.deviation / (WHITE - SYNC)  # Hz per video unit
    centre = 0.55 * (WHITE - SYNC)  # so the band sits around 0 Hz
    sign = -1.0 if args.invert else 1.0
    phase = 0.0
    total = 0
    with open(args.out, "wb") as f:
        for field in range(args.fields):
            n_line = int(round(T_US * 1e-6 * FS))
            video = np.concatenate([line_video(k, content, field, n_line) for k in field_lines(content, field)])
            f_inst = sign * (video - centre) * spb  # Hz
            dphi = 2 * np.pi * f_inst / FS
            ph = phase + np.cumsum(dphi)
            phase = float(ph[-1] % (2 * np.pi))
            iq = np.empty(2 * video.size, np.int16)
            iq[0::2] = np.round(args.amplitude * np.cos(ph) * 16).astype(np.int16)
            iq[1::2] = np.round(args.amplitude * np.sin(ph) * 16).astype(np.int16)
            f.write(iq.tobytes())
            total += video.size
    fps = 1.0 / (LINES_PER_FIELD * T_US * 1e-6)
    print(f"{args.out}: {total} samples, {total / FS:.3f} s, {os.path.getsize(args.out) / 1e6:.0f} MB, "
          f"{args.fields} fields ({fps:.2f} fields a second)")


if __name__ == "__main__":
    main()
