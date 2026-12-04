# kepyur on Windows: building the tools and the zip

The native Windows receiver: `kp_live` (the radio), `kp_view` (the low-latency picture window), the launcher
window (`kepyur_gui.pyw`, packaged as `kepyur.exe`) and `kepyur.bat`. `scripts/package-windows.ps1` turns them
into `kepyur-windows.zip`, a folder someone can unzip and run with no build tools installed (its own README is
`packaging/windows/README.txt`).

Works with the TP-Link Archer T3U Plus, T3U and T4U v3 (Realtek RTL8812BU), analog (NTSC/PAL) and HDZero.

## 1. Tools (once)

**MSYS2** (`winget install MSYS2.MSYS2`), then in an *MSYS2 UCRT64* shell:

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,libusb,pkgconf} vim make texinfo bison flex
```

**mipsel binutils.** wifi-sdr assembles the adapter's on-chip streamer with them and MSYS2 has no package, so
build them into `C:\msys64\opt\mipsel` (same UCRT64 shell, a few minutes):

```sh
curl -LO https://ftp.gnu.org/gnu/binutils/binutils-2.44.tar.xz && tar xf binutils-2.44.tar.xz
mkdir b && cd b && ../binutils-2.44/configure --target=mipsel-linux-gnu --prefix=/opt/mipsel \
  --disable-nls --disable-werror --disable-gdb --disable-gprof --disable-gprofng --disable-sim
make -j8 && make install
```

`scripts/build-windows.sh` looks for MSYS2 in `C:\msys64`; set `MSYS2_ROOT` (e.g. `/d/msys64`) if it is
elsewhere.

**Python 3 with tkinter** (the python.org installer has it) for the launcher, and **PyInstaller** for the zip:

```powershell
py -m venv C:\venvs\kepyur-pack
C:\venvs\kepyur-pack\Scripts\pip install pyinstaller
```

**Git for Windows** (Git Bash runs the build script).

## 2. Get the source

```sh
git clone -b windows-desktop https://github.com/abhay-ram/kepyur.git
cd kepyur
git submodule update --init
git -C third_party/wifi-sdr submodule update --init
```

Not `--recurse-submodules`: that would also fetch the ten reference Wi-Fi drivers inside devourer, which the
build does not use. `third_party/wifi-sdr` comes from `abhay-ram/wifi-sdr` (branch `windows-desktop`): the
Windows USB stream (soft deadline, trailer resync, a deeper transfer queue) is not upstream yet.

## 3. Build

In Git Bash (or the MSYS2 shell), from the clone:

```sh
scripts/build-windows.sh
```

→ `build\windows\kp_live.exe`, `kp_view.exe`, `kp_replay.exe`, `kp_sim.exe` and the MinGW DLLs they need
(`libgcc_s_seh-1`, `libstdc++-6`, `libwinpthread-1`). Close the launcher first: Windows will not replace an
exe that is running. HDZero is built in (`KEPYUR_HDZ_DEFAULT`).

Run it from the clone without packaging: `py kepyur_gui.pyw` (or `scripts\make-shortcut.ps1` for a Desktop /
Start Menu shortcut), or `kepyur.bat`.

## 4. The zip

```powershell
powershell -ExecutionPolicy Bypass -File scripts\package-windows.ps1 -Python C:\venvs\kepyur-pack\Scripts\python.exe
```

→ `..\kepyur-windows.zip` (beside the clone, ~12 MB; `-Out <path>` to put it elsewhere). Inside, in a
`kepyur\` folder:

| file | what it is |
|---|---|
| `kepyur.exe` | the launcher window (PyInstaller one-file, no console) |
| `kepyur.bat` | the same without the window: asks for a channel (`R4`, `5769`, `HD R1`, Enter to scan) |
| `Fix driver.bat` | puts WinUSB back when Windows has reinstalled its own Wi-Fi driver (asks for admin) |
| `bin\` | `kp_live.exe`, `kp_view.exe`, the DLLs, `fix-driver.ps1`; their logs land here |
| `README.txt` | for the person you give it to: Zadig, use, troubleshooting |
| `LICENSE.txt` | GPL-2.0: whoever you give the zip to may ask you for this source |

`kepyur.exe` is not signed, so Windows SmartScreen warns once ("More info" → "Run anyway").

## 5. The adapter

Bind **WinUSB** to it once with [Zadig](https://zadig.akeo.ie) (Options → List All Devices → the adapter, USB ID
`2357 0138` / `2357 012D` / `2357 0115` → WinUSB → Replace Driver). It then no longer works as a Wi-Fi card on
that PC. Windows sometimes puts its own driver back (updates, replugging): the launcher's **Fix driver** or
`Fix driver.bat`. Use a USB 3 port directly on the PC, not a hub.

## kp_live options worth knowing

| option | |
|---|---|
| `--scan` / `--watch MHZ` | scan the band and watch the strongest signal, or one frequency |
| `--hdz`, `--system analog\|hdz\|both` | HDZero; what a scan looks for |
| `--frames --slices 4` | frames to stdout in 4 parts per field, for `kp_view --slices` (~2 ms instead of ~8 ms field wait) |
| `--gain auto\|DB\|chip` | auto (default): 15 dB, 0 dB while the stream clips |
| `--comb` | NTSC adaptive chroma comb (fewer rainbows on fine detail) |
| `--luma standard\|soft\|smooth` | luma filter: standard is the sharpest but rings beside OSD text; soft/smooth ~3 % overshoot |
| `--watch-rate 2` | 20 MS/s instead of 40 (USB 2, or a busy controller) |
| `--record S PREFIX` | save S seconds of IQ for `kp_replay` |
| `--ctl` | take commands on stdin (what the launcher uses; see the header of `native/tools/kp_live.cpp`) |

`kp_view --slices --fullscreen` is the picture window: D3D11 flip model with tearing, fullscreen once the first
picture arrives (lowest latency: direct flip, no compositor); `f` toggles fullscreen, Esc closes, `--stats`
logs the latency. `kp_replay REC.cs16 --frames --luma soft …` decodes a recording the same way as live.

Windows' USB stack stalls now and then: the stream keeps banks that ship late or come back short
(`late_banks` / `damaged_banks` in the status) instead of restarting, with 2048 transfers queued.
