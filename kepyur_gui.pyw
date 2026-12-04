"""kepyur launcher: pick a channel (or scan), toggle options, watch live status. Video opens in an ffplay window.
Run: pythonw kepyur_gui.pyw (needs build/windows/kp_live.exe), or the packaged kepyur.exe (scripts/package-windows.ps1)
The Desktop / Start Menu shortcut comes from scripts/make-shortcut.ps1; the icon from scripts/make-icon.py."""
import json, os, queue, subprocess, threading, time, tkinter as tk
from tkinter import ttk

import sys

# From the clone (pythonw kepyur_gui.pyw): the tools in build/windows. As the packaged kepyur.exe (PyInstaller,
# scripts/package-windows.ps1): the folder of the exe, with the tools in bin/.
HERE = os.path.dirname(os.path.abspath(sys.executable if getattr(sys, "frozen", False) else __file__))
BIN = os.path.join(HERE, "bin") if os.path.isdir(os.path.join(HERE, "bin")) else os.path.join(HERE, "build", "windows")
EXE = os.path.join(BIN, "kp_live.exe")
LOG = os.path.join(BIN, "kp_live.log")
ICON = os.path.join(HERE, "kepyur.ico")  # scripts/make-icon.py; the shortcut sets it too
VIEWER = os.path.join(BIN, "kp_view.exe")  # the low-latency window (native/tools/kp_view.cpp)
FIX_DRIVER = next((p for p in (os.path.join(BIN, "fix-driver.ps1"), os.path.join(HERE, "scripts", "fix-driver.ps1"))
                   if os.path.exists(p)), os.path.join(HERE, "scripts", "fix-driver.ps1"))


def use_kp_view():
    return os.path.exists(VIEWER) and os.environ.get("KP_VIEWER", "kp_view") != "ffplay"


def viewer_cmd(w, h, title):
    """Where kp_live's frames are shown. kp_view takes each field in quarters as it is decoded (kp_live --slices 4)
    and presents them at once (Direct3D flip model): ~3 ms from the decoder to the screen, against ~250 ms for
    ffplay at 720x480 (ffplay queues up to 15 MB of packets and 15 MB of frames and no flag takes that away).
    KP_VIEWER=ffplay asks for ffplay, for its keys and codecs."""
    if use_kp_view():
        # fullscreen: in a window Windows may composite it (~14 ms more); f toggles it back to a window
        return [VIEWER, "--slices", "--fullscreen", "--title", title]
    return ["ffplay", "-hide_banner", "-loglevel", "error", "-window_title", title, "-f", "rawvideo",
            "-pixel_format", "rgb0", "-video_size", f"{w}x{h}", "-framerate", "60", "-fflags", "nobuffer",
            "-flags", "low_delay", "-i", "-"]
SLAM_DIR = os.path.join(os.path.dirname(HERE), "slam")  # DPVO + Rerun live view (slam/live_slam.py)
SLAM_PY = os.path.join(SLAM_DIR, ".venv", "Scripts", "python.exe")
BANDS = {
    "A": [5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725],
    "B": [5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866],
    "E": [5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945],
    "F": [5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880],
    "R": [5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917],
    "L": [5362, 5399, 5436, 5473, 5510, 5547, 5584, 5621],
}
def run_as_admin(exe, params):
    """Run exe elevated (Windows shows its admin prompt), wait for it; False if the prompt was declined."""
    import ctypes
    from ctypes import wintypes

    class SEI(ctypes.Structure):
        _fields_ = [("cbSize", wintypes.DWORD), ("fMask", wintypes.ULONG), ("hwnd", wintypes.HWND),
                    ("lpVerb", wintypes.LPCWSTR), ("lpFile", wintypes.LPCWSTR), ("lpParameters", wintypes.LPCWSTR),
                    ("lpDirectory", wintypes.LPCWSTR), ("nShow", ctypes.c_int), ("hInstApp", wintypes.HINSTANCE),
                    ("lpIDList", ctypes.c_void_p), ("lpClass", wintypes.LPCWSTR), ("hkeyClass", wintypes.HKEY),
                    ("dwHotKey", wintypes.DWORD), ("hIcon", wintypes.HANDLE), ("hProcess", wintypes.HANDLE)]
    sei = SEI(cbSize=ctypes.sizeof(SEI), fMask=0x40, lpVerb="runas", lpFile=exe, lpParameters=params, nShow=0)
    if not ctypes.windll.shell32.ShellExecuteExW(ctypes.byref(sei)):
        return False
    ctypes.windll.kernel32.WaitForSingleObject(sei.hProcess, 60000)
    ctypes.windll.kernel32.CloseHandle(sei.hProcess)
    return True


BG, PANEL, FG, DIM, ACC, OK, BAD = "#16181d", "#20232a", "#e6e6e6", "#8a8f98", "#7aa2f7", "#9ece6a", "#f7768e"


class App:
    def __init__(self, root):
        self.root, self.kp, self.ff, self.q = root, None, None, queue.Queue()
        self.kp_ready = False      # the radio said open:true (the adapter is up)
        self.driver_cache = None   # the PowerShell probe's answer, asked only by Fix driver (it can take seconds)
        self.last_error = None     # the last error line kp_live printed, for the message when it stops
        self.active = False        # a watch or scan is on (a late "Adapter ready" must not overwrite its message)
        root.title("kepyur")
        root.configure(bg=BG)
        root.resizable(False, False)
        if os.path.exists(ICON):  # the taskbar and Alt-Tab show kepyur, not the Tk feather
            try:
                root.iconbitmap(default=ICON)
            except tk.TclError:
                pass
        s = ttk.Style(root)
        s.theme_use("clam")
        s.configure(".", background=BG, foreground=FG, fieldbackground=PANEL, font=("Segoe UI", 10))
        s.configure("TButton", background=PANEL, foreground=FG, borderwidth=0, padding=(10, 6))
        s.map("TButton", background=[("active", "#2c313c"), ("disabled", BG)], foreground=[("disabled", DIM)])
        s.configure("Ch.TButton", padding=(4, 8), font=("Segoe UI", 9))
        s.configure("Sel.TButton", background=ACC, foreground=BG, padding=(4, 8), font=("Segoe UI", 9, "bold"))
        s.map("Sel.TButton", background=[("active", ACC)])
        s.configure("Go.TButton", background=ACC, foreground=BG, font=("Segoe UI", 10, "bold"))
        s.map("Go.TButton", background=[("active", "#9ab8ff")])
        s.configure("TCheckbutton", background=BG, foreground=FG)
        s.map("TCheckbutton", background=[("active", BG)])
        s.configure("TRadiobutton", background=BG, foreground=FG)
        s.map("TRadiobutton", background=[("active", BG)])

        f = tk.Frame(root, bg=BG, padx=16, pady=14)
        f.pack()
        tk.Label(f, text="kepyur", bg=BG, fg=FG, font=("Segoe UI", 16, "bold")).grid(row=0, column=0, sticky="w")
        self.light = tk.Label(f, text="● idle", bg=BG, fg=DIM, font=("Segoe UI", 10, "bold"))
        self.light.grid(row=0, column=1, sticky="e")

        # band tabs + channel grid
        self.band = tk.StringVar(value="R")
        self.mhz = tk.IntVar(value=5769)
        bands = tk.Frame(f, bg=BG)
        bands.grid(row=1, column=0, columnspan=2, sticky="w", pady=(10, 4))
        for b in BANDS:
            ttk.Radiobutton(bands, text=b, value=b, variable=self.band, command=self.draw_channels).pack(side="left", padx=(0, 8))
        self.grid = tk.Frame(f, bg=BG)
        self.grid.grid(row=2, column=0, columnspan=2, sticky="we")
        self.draw_channels()

        # options
        opt = tk.Frame(f, bg=BG)
        opt.grid(row=3, column=0, columnspan=2, sticky="w", pady=(10, 0))
        self.comb = tk.BooleanVar(value=True)
        self.rate = tk.IntVar(value=1)
        # what Watch decodes on the chosen channel; Scan looks for both and watches whichever is strongest
        self.system = tk.StringVar(value="analog")
        ttk.Radiobutton(opt, text="Analog", value="analog", variable=self.system).pack(side="left", padx=(0, 4))
        ttk.Radiobutton(opt, text="HDZero", value="hdz", variable=self.system).pack(side="left", padx=(0, 14))
        ttk.Checkbutton(opt, text="Colour comb (NTSC)", variable=self.comb).pack(side="left")
        ttk.Radiobutton(opt, text="40 MS/s", value=1, variable=self.rate).pack(side="left", padx=(14, 4))
        ttk.Radiobutton(opt, text="20 MS/s", value=2, variable=self.rate).pack(side="left")

        # gain: auto (15 dB, and 0 dB while the stream clips: close range overloads the chip) or one fixed value
        gn = tk.Frame(f, bg=BG)
        gn.grid(row=4, column=0, columnspan=2, sticky="w", pady=(8, 0))
        tk.Label(gn, text="Gain", bg=BG, fg=DIM).pack(side="left")
        self.gain_auto = tk.BooleanVar(value=True)
        self.gain_db = tk.IntVar(value=15)
        ttk.Checkbutton(gn, text="Auto", variable=self.gain_auto, command=self.sync_gain).pack(side="left", padx=(6, 6))
        self.gain_box = tk.Spinbox(gn, from_=0, to=45, width=3, textvariable=self.gain_db, justify="center",
                                   bg=PANEL, fg=FG, buttonbackground=PANEL, insertbackground=FG, relief="flat",
                                   disabledbackground=PANEL, disabledforeground=DIM, highlightthickness=0,
                                   font=("Consolas", 10), state="disabled")
        self.gain_box.pack(side="left")
        tk.Label(gn, text="dB (fixed)", bg=BG, fg=DIM).pack(side="left", padx=(6, 0))
        # luma filter (kp_live --luma): standard is the sharpest but rings beside OSD text; switches while watching
        tk.Label(gn, text="Picture", bg=BG, fg=DIM).pack(side="left", padx=(24, 6))
        self.luma = tk.StringVar(value="standard")
        for v in ("standard", "soft", "smooth"):
            ttk.Radiobutton(gn, text=v.capitalize(), value=v, variable=self.luma,
                            command=lambda: self.send("luma " + self.luma.get())).pack(side="left", padx=(0, 4))

        # actions
        act = tk.Frame(f, bg=BG)
        act.grid(row=5, column=0, columnspan=2, sticky="we", pady=(12, 0))
        self.b_watch = ttk.Button(act, text="▶ Watch", style="Go.TButton", command=lambda: self.start("watch"))
        self.b_scan = ttk.Button(act, text="Scan", command=lambda: self.start("scan"))
        self.b_stop = ttk.Button(act, text="■ Stop", command=self.stop, state="disabled")
        self.b_fix = ttk.Button(act, text="Fix driver", command=self.fix_driver)
        self.b_slam = ttk.Button(act, text="3D SLAM", command=self.start_slam)
        self.slam = None
        for b in (self.b_watch, self.b_scan, self.b_stop, self.b_slam, self.b_fix):
            if b is self.b_slam and not os.path.exists(SLAM_PY):
                continue  # no SLAM set up beside this kepyur (the packaged one): no button
            b.pack(side="left", padx=(0, 6))

        # status
        st = tk.Frame(f, bg=PANEL, padx=12, pady=10)
        st.grid(row=6, column=0, columnspan=2, sticky="we", pady=(12, 0))
        self.vals = {}
        for i, (k, label) in enumerate([("freq", "Frequency"), ("video", "Video"), ("snr", "SNR"), ("gain", "Gain"),
                                        ("age", "Picture age"), ("fps", "FPS"), ("load", "CPU (dsp / decode)"),
                                        ("usb", "USB / restarts")]):
            tk.Label(st, text=label, bg=PANEL, fg=DIM, anchor="w", width=17).grid(row=i, column=0, sticky="w")
            v = tk.Label(st, text="–", bg=PANEL, fg=FG, anchor="w", width=24, font=("Consolas", 10))
            v.grid(row=i, column=1, sticky="w")
            self.vals[k] = v
        self.msg = tk.Label(f, text="Plug in the adapter (WinUSB driver), pick a channel, press Watch.", bg=BG, fg=DIM,
                            wraplength=380, justify="left", font=("Segoe UI", 9))
        self.msg.grid(row=7, column=0, columnspan=2, sticky="w", pady=(8, 0))
        root.protocol("WM_DELETE_WINDOW", self.quit)
        self.poll()
        # open the adapter now, in the background: by the time a channel is picked, Watch is only a tune
        # (the arguments are read here, on the main thread: Tk variables are not thread-safe)
        threading.Thread(target=self.boot, args=(self.radio_args(),), daemon=True).start()

    def sync_gain(self):
        """The fixed gain is editable only when Auto is off."""
        self.gain_box.config(state="disabled" if self.gain_auto.get() else "normal")

    def gain_args(self):
        """kp_live --gain: auto (the radio's pick) or the fixed value."""
        return ["--gain", "auto" if self.gain_auto.get() else str(self.gain_db.get())]

    def draw_channels(self):
        for w in self.grid.winfo_children():
            w.destroy()
        for i, m in enumerate(BANDS[self.band.get()]):
            ttk.Button(self.grid, text=f"{self.band.get()}{i + 1}\n{m}", width=6,
                       style="Sel.TButton" if m == self.mhz.get() else "Ch.TButton",
                       command=lambda m=m: (self.mhz.set(m), self.draw_channels())).grid(row=0, column=i, padx=1)

    def driver(self, refresh=False):
        """'WinUSB', another service name (Wi-Fi driver), or None when no adapter is plugged in. Cached: the probe
        is a PowerShell start (~1 s), so it is asked once at launch and again on Fix driver, not on every Watch."""
        if self.driver_cache is not None and not refresh:
            return self.driver_cache
        ps = ("$d = Get-PnpDevice -PresentOnly | ? { $_.InstanceId -match '^USB\\\\VID_2357&PID_(0115|012D|0138)\\\\' } "
              "| select -First 1; if ($d) { (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName DEVPKEY_Device_Service).Data }")
        r = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True,
                           creationflags=subprocess.CREATE_NO_WINDOW)
        self.driver_cache = r.stdout.strip() or None
        return self.driver_cache

    def fix_driver(self):
        self.msg.config(text="Switching the adapter to WinUSB… approve the Windows prompt.", fg=ACC)
        script = FIX_DRIVER

        def run():
            ok = run_as_admin("powershell.exe", f'-NoProfile -ExecutionPolicy Bypass -File "{script}"')
            d = self.driver(refresh=True)
            if not ok and d != "WinUSB":
                return self.root.after(0, lambda: self.msg.config(text="The admin prompt was cancelled.", fg=BAD))
            self.root.after(0, lambda: self.msg.config(
                text="Adapter is on WinUSB. Press Watch." if d == "WinUSB" else
                ("No adapter plugged in." if d is None else f"Still on {d}: the prompt was declined or the switch failed."),
                fg=OK if d == "WinUSB" else BAD))
        threading.Thread(target=run, daemon=True).start()

    def start_slam(self):
        """Watch the selected channel through DPVO with a live Rerun 3D view (its own console shows progress)."""
        self.stop()
        self.quit_radio()  # SLAM opens the adapter itself: one program at a time may own it
        if not os.path.exists(SLAM_PY):
            return self.msg.config(text=f"SLAM environment not found: {SLAM_PY}", fg=BAD)
        d = self.driver()  # SLAM has its own console: it reports a bad adapter itself, so only a cached hint here
        if d not in (None, "WinUSB"):
            return self.msg.config(text=f"Adapter is on the Wi-Fi driver ({d}), not WinUSB. Press Fix driver.", fg=BAD)
        args = [SLAM_PY, "live_slam.py", "--mhz", str(self.mhz.get()), "--rate", str(self.rate.get())]
        args += self.gain_args()
        if self.comb.get():
            args.append("--comb")
        self.slam = subprocess.Popen(args, cwd=SLAM_DIR, creationflags=subprocess.CREATE_NEW_CONSOLE)
        self.b_stop.config(state="normal")
        self.light.config(text="● 3D SLAM", fg=ACC)
        self.msg.config(text=f"3D SLAM on {self.mhz.get()} MHz: the Rerun window opens in a few seconds. "
                             "Lens not calibrated yet, so the shape is approximate.", fg=DIM)

    # ---- the one radio process: opened when the launcher starts, so Watch is a tune and not a 5 s bring-up ----
    def radio_args(self):
        """kp_live's arguments from the current settings. Main thread only: Tk variables are not thread-safe."""
        args = [EXE, "--frames", "--ctl", "--watch-rate", str(self.rate.get()), "--gain",
                "auto" if self.gain_auto.get() else str(self.gain_db.get())]
        if self.comb.get():
            args.append("--comb")
        args += ["--luma", self.luma.get()]
        if use_kp_view():
            args += ["--slices", "4"]  # parts with headers: kp_view --slices only (viewer_cmd)
        return args

    def ensure_radio(self, args):
        """True when a live kp_live --ctl is there (started, or already running)."""
        if self.kp and self.kp.poll() is None:
            return True
        if not os.path.exists(EXE):
            self.msg.config(text=f"Not built yet: {EXE}", fg=BAD)
            return False
        try:
            self.kp = subprocess.Popen(args, cwd=os.path.dirname(EXE), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                       stderr=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW)
        except OSError as e:
            self.kp = None
            self.msg.config(text=f"kp_live did not start: {e}", fg=BAD)
            return False
        threading.Thread(target=self.read_status, args=(self.kp,), daemon=True).start()
        self.kp_ready = False
        return True

    def send(self, cmd):
        """A command to the radio (see kp_live --ctl): watch <mhz>, scan, stop, gain, comb, rate, quit."""
        if self.kp and self.kp.poll() is None:
            try:
                self.kp.stdin.write((cmd + "\n").encode())
                self.kp.stdin.flush()
            except OSError:
                pass

    def ensure_viewer(self):
        """The window the frames go to. It has to be spawned with the radio's stdout, and the pipe cannot be
        re-attached once its window is gone: one viewer per radio process."""
        if self.ff and self.ff.poll() is None:
            return True
        if not self.kp or self.kp.poll() is not None or self.kp.stdout is None:
            return False
        try:
            self.ff = subprocess.Popen(viewer_cmd(720, 480, "kepyur"), stdin=self.kp.stdout,
                                       creationflags=subprocess.CREATE_NO_WINDOW)
        except (FileNotFoundError, OSError) as e:
            self.msg.config(text=f"{getattr(e, 'filename', e)} would not start: build the tools, or install "
                                 f"FFmpeg for the fallback viewer (KP_VIEWER=ffplay).", fg=BAD)
            return False
        self.kp.stdout.close()  # the window owns the read end now (we could not re-attach it anyway)
        self.kp.stdout = None
        return True

    def start(self, mode):
        radio_alive = self.kp is not None and self.kp.poll() is None
        viewer_alive = self.ff is not None and self.ff.poll() is None
        if radio_alive and not viewer_alive and self.kp.stdout is None:
            self.quit_radio()  # the window's end of the pipe is closed: only a new radio can have a new window
            radio_alive = False
        if not radio_alive:
            self.last_error = None
            if not self.ensure_radio(self.radio_args()):
                return self.msg.config(text=f"kp_live did not start: see {LOG}", fg=BAD)
        if not self.ensure_viewer():
            return
        self.send("comb " + ("1" if self.comb.get() else "0"))
        self.send("rate " + str(self.rate.get()))
        self.send("luma " + self.luma.get())
        self.send("gain " + ("auto" if self.gain_auto.get() else str(self.gain_db.get())))
        hdz = self.system.get() == "hdz"
        self.send("scan both" if mode == "scan" else f"watch {self.mhz.get()}" + (" hdz" if hdz else ""))
        self.active = True
        self.b_stop.config(state="normal")
        self.msg.config(text=("Scanning HDZero and analog… then watching the strongest signal." if mode == "scan"
                              else f"Watching {self.mhz.get()} MHz ({'HDZero' if hdz else 'analog'})."), fg=DIM)
        self.light.config(text="● starting", fg=ACC)

    def say(self, text, fg=DIM):
        """A message from a thread: Tk lives on the main thread, so it goes through the queue to poll()."""
        self.q.put(("msg", text, fg))

    def boot(self, radio_argv):
        """What the launcher does while you pick a channel: open the adapter, so Watch is a tune rather than a
        five-second bring-up. A thread: it touches no Tk object, only say().

        No driver probe here. Asking Windows for the adapter's service means starting PowerShell and Get-PnpDevice,
        which costs anything from a second to twenty (WMI cold start) - and if the adapter cannot be opened,
        kp_live says so and the log line is shown instead. Press Fix driver if it is on the Wi-Fi driver.
        """
        if not os.path.exists(EXE):
            return self.say(f"Not built yet: {EXE}", BAD)
        if not self.ensure_radio(radio_argv):
            return self.say(f"kp_live did not start: see {LOG}", BAD)
        self.say("Opening the adapter…")
        # the bring-up is ~5.7 s on this PC; the status lines say when it is done (open:true)
        for _ in range(240):
            time.sleep(0.25)
            if self.kp is None or self.kp.poll() is not None:
                return self.say(f"{self.last_error or 'kp_live stopped.'} Details: {LOG}", BAD)
            if self.kp_ready:
                return self.say("Adapter ready: pick a channel or press Scan, then Watch.", OK)
        self.say("The adapter is taking long; details in the log.", BAD)

    def read_status(self, kp):
        """Every line to the UI; the status line to the log only once a second (the radio prints it 4x a second for
        a responsive window, which would be megabytes an hour in the file)."""
        last_log = 0.0
        with open(LOG, "w", encoding="utf-8", errors="replace") as log:
            for raw in kp.stderr:
                line = raw.decode("utf-8", "replace").rstrip()
                now = time.perf_counter()
                if not line.startswith("{") or now - last_log >= 1.0:
                    log.write(line + "\n")
                    log.flush()
                    last_log = now
                if not line.startswith("{") and ("failed" in line.lower() or "error" in line.lower()):
                    self.last_error = line[-160:]
                self.q.put(line)
        self.q.put(None)

    def poll(self):
        try:
            while True:
                line = self.q.get_nowait()
                if line is None:
                    self.ended()
                elif isinstance(line, tuple):  # ("msg", text, colour) from a thread
                    if not (self.active and line[1].startswith("Adapter ready")):
                        self.msg.config(text=line[1], fg=line[2])
                elif line.startswith("{"):
                    try:
                        self.show(json.loads(line))
                    except ValueError:
                        pass
                elif "failed" in line or "error" in line.lower():
                    self.msg.config(text=line[-160:], fg=BAD)
        except queue.Empty:
            pass
        self.root.after(200, self.poll)

    def show(self, s):
        v = s.get("video", {})
        hz = s.get("watch_hz") or s.get("freq_hz") or 0
        mode = s.get("mode", "")
        if s.get("open"):
            self.kp_ready = True
        reconnecting = s.get("rx_running") is False
        if mode == "scan":
            self.vals["freq"].config(text=f"scanning {s.get('scan_step', 0)}/{s.get('scan_steps', '?')}")
        else:
            self.vals["freq"].config(text=f"{hz / 1e6:.0f} MHz @ {s.get('fs', 0) / 1e6:.0f} MS/s" if hz else "–")
        locked = v.get("locked")
        self.vals["video"].config(text=f"{'locked' if locked else 'searching'} {v.get('std', '')} {v.get('lock', 0) * 100:.0f}%",
                                  fg=OK if locked else FG)
        self.vals["snr"].config(text=f"{s['snr_db']:.1f} dB" if "snr_db" in s else "–")
        g = s.get("gain_db")
        if isinstance(g, (int, float)):
            size = s.get("stream_size")
            self.vals["gain"].config(text=f"{'auto' if s.get('gain_auto') else 'fixed'} {g:.0f} dB" +
                                          (f"  stream {size:.0f}" if isinstance(size, (int, float)) else ""))
        # what the radio and the decoder add to the picture's age (the window adds ~11 ms on top; the field 16.7)
        age = s.get("frame_age_ms")
        if isinstance(age, (int, float)):
            q = s.get("usb_queue", 0) + s.get("decode_queue", 0)
            self.vals["age"].config(text=f"{age} ms" + (f"  queued {q}" if q else ""), fg=FG if age <= 5 else BAD)
        self.vals["fps"].config(text=f"{v.get('fps', s.get('fps', 0)):.1f}" if isinstance(v.get('fps', s.get('fps')), (int, float)) else "–")
        self.vals["load"].config(text=f"{s.get('dsp_load', 0) * 100:.0f}% / {s.get('decode_load', 0) * 100:.0f}%")
        self.vals["usb"].config(text=f"USB {'3' if s.get('usb3') else '2'} / {s.get('restarts', 0)}" +
                                     (f" / {s['reconnects']} back" if s.get("reconnects") else ""),
                                fg=BAD if reconnecting or not s.get("usb3", True) else FG)
        if reconnecting:
            self.msg.config(text="Signal lost: restarting the stream…", fg=BAD)
            self.light.config(text="● reconnecting", fg=BAD)
        else:
            self.light.config(text="● locked" if locked else f"● {mode or 'running'}", fg=OK if locked else ACC)

    def ended(self):
        code = self.kp.poll() if self.kp else None
        self.stop()
        if code not in (None, 0):
            self.msg.config(text=f"kp_live stopped (code {code}). Adapter on WinUSB? Details: {LOG}", fg=BAD)

    def quit_radio(self):
        """Let go of the adapter: the bring-up was ~5 s, so this is kept for SLAM and for quitting."""
        if self.kp and self.kp.poll() is None:
            self.send("quit")
            try:
                self.kp.wait(3)  # it closes the adapter itself
            except subprocess.TimeoutExpired:
                self.kp.kill()
        self.kp = None
        self.kp_ready = False

    def stop(self):
        # the adapter stays open (the next Watch is a tune); the window goes, and with it the frame pipe, so the
        # radio process has to go too - a new one is opened on the next Watch
        if self.slam and self.slam.poll() is None:
            self.slam.terminate()  # its kp_live child exits when its frame pipe closes
            try:
                self.slam.wait(5)
            except subprocess.TimeoutExpired:
                self.slam.kill()
        self.slam = None
        if self.ff and self.ff.poll() is None:
            self.ff.kill()
        self.ff = None
        self.quit_radio()
        self.active = False
        self.b_stop.config(state="disabled")
        self.light.config(text="● idle", fg=DIM)

    def quit(self):
        self.stop()
        self.root.destroy()


def own_taskbar_entry():
    """Windows: its own taskbar button and icon (a program ID), instead of riding along as pythonw.exe."""
    try:
        import ctypes
        ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID("kepyur.launcher")
    except (AttributeError, OSError):
        pass


if __name__ == "__main__":
    own_taskbar_entry()  # before the window exists
    root = tk.Tk()
    App(root)
    root.mainloop()
