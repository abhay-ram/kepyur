#!/usr/bin/env python3
"""A synthetic 2 s IQ recording for kp_sim that exercises the auto gain (native/radio/gain_control.h) without an
adapter or a VTX:

  s 0.0-1.0  a strong signal: 1500 counts, which at 15 dB is 8430 and is cut off at the LA's 12-bit limit. The
             shape measure (sum(I^4+Q^4)/sum((I^2+Q^2)^2)) then reads well under 3/4: 0.1 s of that and the
             radio's pick goes to 0 dB.
  s 1.0-2.0  a weak one: 100 counts, which at 0 dB has room to spare, so within kUpMs the pick goes back to 15 dB.

kp_sim loops the file, so both changes keep happening. It needs KP_SIM_GAIN_DB=0: the recording is what the
adapter gives at its least gain, and the sim scales it with the gain the radio asks for (tools/sim_receiver.cpp).

  python scripts/make-gain-test-iq.py build/windows/gain-test.cs16
  KP_SIM_FILE=build/windows/gain-test.cs16 KP_SIM_GAIN_DB=0 build/windows/kp_sim.exe --watch 5770
  (in cmd:  set KP_SIM_FILE=... & set KP_SIM_GAIN_DB=0 & build\\windows\\kp_sim.exe --watch 5770)

Expected in the log (: "sim: recording at 0 dB", then
  "radio: gain to 0 dB: the stream is clipped (shape ...)"  and
  "radio: gain to 15 dB: the stream has room again (...)", repeating with the file.

The recording is 40 MS/s (kp_sim's rate for rate_sel 1) and centred on 5770 MHz, kp_sim's own frequency.
"""
import os
import sys

import numpy as np

FS = 40e6
SEGMENTS = [(1.0, 1500.0), (1.0, 100.0)]  # seconds, amplitude in LA counts (12-bit; the file holds it << 4)
CHUNK = 1 << 20
F_CARRIER = 100e3


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "gain-test.cs16"
    with open(out, "wb") as f:
        phase = 0.0
        n = 0
        for secs, amp in SEGMENTS:
            total = int(round(secs * FS))
            done = 0
            while done < total:
                k = min(CHUNK, total - done)
                ph = phase + 2 * np.pi * np.arange(k) / FS * F_CARRIER
                iq = np.empty(2 * k, np.int16)
                iq[0::2] = np.round(amp * np.cos(ph) * 16).astype(np.int16)  # cs16: LA value << 4
                iq[1::2] = np.round(amp * np.sin(ph) * 16).astype(np.int16)
                f.write(iq.tobytes())
                phase = float(ph[-1] + 2 * np.pi / FS * F_CARRIER)
                done += k
                n += k
    print(f"{out}: {n} samples, {n / FS:.1f} s, {os.path.getsize(out) / 1e6:.0f} MB")


if __name__ == "__main__":
    main()
