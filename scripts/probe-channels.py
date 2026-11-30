#!/usr/bin/env python3
"""Which channel is quietest here? Tunes each one with kepyur's own radio and reports what it hears.

The VTX can stay off: this measures the *receiver site*, i.e. the noise floor plus every Wi-Fi AP and radar in the
40 MHz window of each channel, which is what a channel choice should be based on. stream_size is the stream's rms
in counts at the auto gain (15 dB unless it clips) - lower is quieter; snr_db is the strongest carrier against
that floor, so a high one means a strong transmitter sits in the window even if the total is low.

  python scripts/probe-channels.py                    # the eight Raceband channels
  python scripts/probe-channels.py --all              # every channel kepyur's launcher lists
  python scripts/probe-channels.py --mhz 5658,5769 --seconds 2
  python scripts/probe-channels.py --json        # one JSON object for a script

Needs the adapter (WinUSB) and kp_live.exe built; nothing else may be holding the adapter.
"""
import argparse
import json
import os
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
EXE = os.path.join(ROOT, "build", "windows", "kp_live.exe")

BANDS = {
    "A": [5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725],
    "B": [5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866],
    "E": [5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945],
    "F": [5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880],
    "R": [5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917],
    "L": [5362, 5399, 5436, 5473, 5510, 5547, 5584, 5621],
}


def name_of(mhz):
    """Every band name this frequency has (5880 is Raceband R7 and Fatshark F8, for instance)."""
    names = [f"{band}{i + 1}" for band, freqs in BANDS.items() for i, f in enumerate(freqs) if f == mhz]
    return "/".join(names) if names else str(mhz)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--mhz", help="comma-separated frequencies (default: the Raceband channels)")
    ap.add_argument("--all", action="store_true", help="every channel in the launcher's band list")
    ap.add_argument("--seconds", type=float, default=1.5, help="how long to listen on each channel")
    ap.add_argument("--json", action="store_true", help="print the result as JSON")
    args = ap.parse_args()

    if args.all:
        chans = [f for band in BANDS.values() for f in band]
    elif args.mhz:
        chans = [float(x) for x in args.mhz.split(",") if x.strip()]
    else:
        chans = BANDS["R"]
    if not os.path.exists(EXE):
        raise SystemExit(f"kp_live not built: {EXE} (scripts/build-windows.sh)")

    p = subprocess.Popen([EXE, "--ctl"], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                         creationflags=subprocess.CREATE_NO_WINDOW)
    last = {}
    up = [False]

    def reader():
        for raw in p.stderr:
            line = raw.decode("utf-8", "replace").rstrip()
            if line.startswith("{"):
                try:
                    last.update(json.loads(line))
                except ValueError:
                    pass
            elif "startup: adapter up" in line:
                up[0] = True

    threading.Thread(target=reader, daemon=True).start()
    t0 = time.perf_counter()
    while not up[0] and time.perf_counter() - t0 < 30:
        time.sleep(0.05)
    if not up[0]:
        p.kill()
        raise SystemExit("the adapter never came up (plugged in? WinUSB? not held by another program?)")

    rows = []
    for mhz in chans:
        p.stdin.write(f"watch {int(mhz)}\n".encode())
        p.stdin.flush()
        time.sleep(0.4)  # the retune itself
        last.clear()
        time.sleep(args.seconds)
        rows.append({"mhz": int(mhz), "name": name_of(int(mhz)), "stream_size": last.get("stream_size"),
                     "snr_db": last.get("snr_db"), "gain_db": last.get("gain_db"), "state": last.get("rx_state")})
    p.stdin.write(b"quit\n")
    p.stdin.flush()
    try:
        p.wait(5)
    except subprocess.TimeoutExpired:
        p.kill()

    rows.sort(key=lambda r: (r["stream_size"] is None, r["stream_size"]))
    if args.json:
        print(json.dumps(rows))
        return
    print(f"quietest first ({args.seconds:g} s each, VTX off: noise floor and the site's own transmitters)\n")
    print(f"  {'chan':5s} {'MHz':>5s}  {'stream rms':>10s}  {'snr dB':>6s}")
    for r in rows:
        size = "?" if r["stream_size"] is None else f"{r['stream_size']:.1f}"
        snr = "?" if r["snr_db"] is None else f"{r['snr_db']:.1f}"
        print(f"  {r['name']:5s} {r['mhz']:5d}  {size:>10s}  {snr:>6s}")
    print("\nA high snr with a low stream rms is one distant transmitter; a high stream rms is a busy channel.")


if __name__ == "__main__":
    main()
