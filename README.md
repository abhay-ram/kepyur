# kepyur

Android analog FPV receiver for spectating. A TP-Link Archer T4U v3 (RTL8812BU) plugged into the phone
streams 40 MS/s raw IQ through [wifi-sdr](https://github.com/snokvist/wifi-sdr) (fork:
`gilankpam/wifi-sdr`, branch `kepyur-android`) and [devourer](https://github.com/OpenIPC/devourer); kepyur
scans the 5.8 GHz bands for analog video, lists the pilots, and decodes the picked one in colour (NTSC and PAL; grey when the colour burst is too weak).

The TP-Link Archer T3U (`2357:012d`) and T3U Plus (`2357:0138`) carry the same chip and should work the same
way, but are untested so far: reports welcome.

The latest APK from `main` is the rolling **main** pre-release (tag `main-latest`), rebuilt by CI
(`.github/workflows/android.yml`) on every push to `main`. It is a debug build signed with CI's key: if a
locally built kepyur is installed, uninstall it first (`adb uninstall com.kepyur.app`).

## Web version

**https://gilankpam.github.io/kepyur/** — the same receiver in Chrome or Edge on a computer (Windows, macOS,
Linux): plug the adapter in, click Connect, fly with the monitor as the video receiver. It is the app's own decoder
compiled to WebAssembly, talking to the adapter over WebUSB, and it watches at 20 MS/s (what WebUSB can carry).
Rebuilt by CI (`.github/workflows/pages.yml`) on every push to `main`. Firefox and Safari have no WebUSB.

- **Windows:** swap the adapter's driver for WinUSB once with [Zadig](https://zadig.akeo.ie/) (Options → List All
  Devices → the adapter, e.g. "802.11ac NIC" with USB ID 2357 0115 → WinUSB → Replace Driver). The page has the same steps under
  "First time on Windows?". Untested so far: reports welcome (open the page with `?debug` and use Copy report).
- **Linux:** keep `rtw88_8822bu` off the card and give your user access (a udev rule for its USB ID).
- **macOS:** nothing to set up.

On screen: the OSD pill (channel, frequency, SNR, decode → screen latency) can be dragged, ✕ / **O** hides it;
⚙ (top right) has Channels and Scan; full screen bottom right or **F**.

## Layout

- `native/dsp/` — video decoder (FM discriminator, sync, fields), spectrum + pilot finding. No hardware.
- `native/radio/` — the adapter (wifi-sdr `Receiver`) + a DSP thread: scan, watch, stream test.
- `native/jni/` — the app's native side; frames go straight to the video Surface.
- `native/tools/` — desktop: `kp_replay` (recordings), `kp_live` (adapter on this PC), `kp_sim` (kp_live
  against a recording played back as a tunable adapter).
- `android/` — the app (Kotlin, plain Views). `web/` — the web version (`kepyur_web.cpp` + `site/`).
  `scripts/` — build and phone helpers.

## Build

Everything comes from `shell.nix`:

```sh
git clone https://github.com/gilankpam/kepyur && cd kepyur
git submodule update --init third_party/libusb third_party/wifi-sdr
git -C third_party/wifi-sdr submodule update --init external/devourer
nix-shell
scripts/build-desktop.sh      # build/desktop/kp_replay, kp_live, kp_sim
scripts/build-android.sh      # android/app/build/outputs/apk/debug/app-debug.apk
scripts/build-web.sh          # build/web/site; serve it with: node web/serve.mjs (http://localhost:8080)
```

### Windows (desktop tools)

`kp_replay`, `kp_live` and `kp_sim` also build natively on Windows with MSYS2:

1. Install MSYS2 (`winget install MSYS2.MSYS2`), then in an MSYS2 UCRT64 shell:
   ```sh
   pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,libusb,pkgconf} vim make texinfo bison flex
   ```
2. mipsel binutils (MSYS2 has no package; wifi-sdr assembles the adapter's on-chip streamer with it):
   ```sh
   curl -LO https://ftp.gnu.org/gnu/binutils/binutils-2.44.tar.xz && tar xf binutils-2.44.tar.xz
   mkdir b && cd b && ../binutils-2.44/configure --target=mipsel-linux-gnu --prefix=/opt/mipsel \
     --disable-nls --disable-werror --disable-gdb --disable-gprof --disable-gprofng --disable-sim
   make -j8 && make install
   ```
3. Bind **WinUSB** to the adapter with [Zadig](https://zadig.akeo.ie) (Options → List All Devices). It
   then no longer works as a Wi-Fi card on that PC.
4. `scripts/build-windows.sh` (Git Bash or MSYS2) → `build/windows/*.exe` with the DLLs they need.

`kp_live` switches a cold-plugged 8812BU to USB 3 itself (Windows has no rtw88 to do it); `--no-usb3`
skips that. Watching runs at 40 MS/s (`--watch-rate 2` for 20 MS/s). Windows' USB stack stalls now and
then, so there the stream keeps banks that ship late or come back short (`late_banks` / `damaged_banks` in
the status) instead of restarting, and posts 2048 transfers. Expect a restart every ~10 s. Use a USB 3 port, not a hub. Video (cmd, Git Bash or PowerShell 7.4+; Windows PowerShell 5.1
corrupts binary pipes):

```bat
scripts\kp-live.cmd --scan           :: scan, watch the strongest pilot (kp_view window; log: build\windows\kp_live.log)
scripts\kp-live.cmd --watch 5848     :: straight to one frequency (MHz)
build\windows\kp_live.exe --scan --frames | build\windows\kp_view.exe --size 720x480
```

**Latency.** The picture goes to `kp_view` (`native/tools/kp_view.cpp`, built with the other tools), not to
ffplay: it keeps one frame on screen and drops the rest, so what you see is the newest frame off the pipe.
`scripts/measure-latency.py` writes time-coded frames into a viewer and reads the window back off the screen,
which measures it: **~11 ms** behind the pipe for `kp_view` (p95 18 ms), against **~250 ms** for ffplay at
720x480. The same tool takes `--steady 128` for a flicker test that needs no eyes: it sends one grey and counts
the samples where the window shows anything else (0.00 % for `kp_view`, which composes each frame off screen and
copies it into the window in one BitBlt inside WM_PAINT, then waits for the compositor; drawing straight into the
window — a black fill and the picture sixty times a second — let the compositor catch it in between and flash). ffplay queues up to 15 MB of packets and 15 MB of decoded frames before it shows anything, and no flag
takes that away (`-fflags nobuffer`, `-sync video`, `-avioflags direct` and `-framedrop` all measured the same);
the delay follows the frame size (343 ms at 320x240, 102 ms at 1440x960), and a stalled pipe does not make
`kp_view` any later where it would leave ffplay behind for good. `KP_VIEWER=ffplay` asks for ffplay instead;
`kp_view` has no ffplay keys: Esc or q closes it, f toggles fullscreen, `--topmost` keeps it above other windows.
What remains in front of the decoder is not measured yet: the camera's own delay, the 16.7 ms of one NTSC field
held by the frame, and the demod/decode of the bank in hand (~1-3 ms).

The other half of that, inside the radio, is measured too: the status JSON has `frame_age_ms`, the time from the
arrival of the bank a picture was demodulated from to the frame leaving the sink, plus `usb_queue` / `decode_queue`
in banks. On the simulator it reads 0-1 ms (the decoder now emits a field at its own last active line instead of
waiting for the next field's vsync). So of what kepyur controls, ~11 ms of the picture's age is the window and
under 1 ms is the rest; the field and the camera are not kepyur's.

`scripts/make-video-test-iq.py` writes a synthetic NTSC composite-video IQ recording of any length, so all of this
can be measured, and the decoder and the gain exercised, without an adapter or a VTX:

```bat
python scripts\make-video-test-iq.py --fields 120 build\windows\video-test.cs16
set KP_SIM_FILE=build\windows\video-test.cs16
build\windows\kp_sim.exe --watch 5770 --frames | build\windows\kp_view.exe
```

**Launching.** `scripts\make-shortcut.ps1` puts a **kepyur** shortcut on the Desktop and in the Start Menu: the
launcher window (`kepyur_gui.pyw`) with its own icon and no console, opening idle — pick a channel or press Scan,
then Watch. It needs a Python 3 with tkinter (`pyw.exe`, or pass `-Python <pythonw.exe>`); `scripts\make-icon.py`
rebuilds `kepyur.ico` from the Android icon art. `kepyur.bat` (channel, gain) and `scripts\kp-live.cmd` still
start the video directly.

**Watch is a tune, not a bring-up.** The adapter costs ~5.7 s to open (firmware, calibrations, PHY tables), so the
launcher opens it once when it starts — while you pick a channel — and then sends `kp_live --ctl` commands: `watch
<mhz>`, `scan`, `stop`, `gain`, `comb`, `rate`. Measured here: adapter ready ~6 s after the launcher opens, and
**Watch → watching ~0.2 s** instead of ~6 s. No PowerShell driver probe is on that path either (asking Windows for
the adapter's service can cost a second to twenty); if the adapter cannot be opened, kp_live's own error is shown
and Fix driver is there for the driver case. `stop` lets go of the adapter; a dropout on a weak signal is recovered
by the radio itself (`recover()`: the stream is started again every ~0.7 s, the decoder re-acquires, the status has
`reconnects` and the launcher shows "reconnecting"). Idle with the adapter open costs 0.3 % of one core.

**Gain.** The chip's own gain control is made for Wi-Fi frames and steps thousands of times a second on an
FM video signal, which draws black streaks and noise in the picture; at close range it keeps the gain too
high and the clipped stream shows white sparkles on edges. So it is off, and `--gain` picks the gain
instead: `auto` (the default) is 15 dB, the gain the chip idles at, and 0 dB while the watched stream is
clipped, back up under half a second after there is room (`native/radio/gain_control.h`, ported from
Auburn/fpvDROID). `--gain 10` holds one fixed value. Either way a change is written to the chip while the
stream runs, so no picture is lost (wifi-sdr `StreamCfg::live_igi`); the status JSON has `gain_db` and
`gain_auto`, and the 5-second status line the gain and the stream's size in counts rms. `KP_APP_GAIN=0`
(debug) hands `auto` back to the chip's AGC for comparison.

## On the phone

The adapter takes the USB-C port, so adb runs over Wi-Fi (Developer options → Wireless debugging):

```sh
scripts/phone.sh pair 192.168.1.23:37000 123456   # once ("Pair device with pairing code")
scripts/phone.sh connect 192.168.1.23:41000       # the port on the Wireless debugging screen
scripts/phone.sh install
scripts/phone.sh usbtest    # 60 s at 40 MS/s + 60 s at 20 MS/s, then scan/watch; logs -> logs/
scripts/phone.sh run        # normal start
scripts/phone.sh logs NAME  # pull kepyur.log + logcat
```

## Desktop bench

```sh
build/desktop/kp_replay ../vtx-spike/rec/demo.cs16            # lock numbers
build/desktop/kp_replay ../vtx-spike/rec/r4.cs16 --cnr 8      # with noise added (CNR in an 18 MHz channel)
build/desktop/kp_replay ../vtx-spike/rec/r4.cs16 --frames | ffplay -f rawvideo -pixel_format rgb0 -video_size 720x480 -i -
KP_SIM_FILE=../vtx-spike/rec/r4.cs16 build/desktop/kp_sim --scan   # scan -> watch without hardware
build/desktop/kp_live --scan --frames | ffplay -f rawvideo -pixel_format rgb0 -video_size 720x480 -framerate 60 -fflags nobuffer -i -
```

Measured on the spike's recordings (R4 NTSC VTX on the bench): 96.5 % of lines locked, no lock losses
over 10 s; the picture holds to about 5 dB CNR (it gets snowy, it doesn't drop).

License: GPL-2.0 (wifi-sdr is GPL-2.0-only).
