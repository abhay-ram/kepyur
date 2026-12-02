kepyur for Windows
==================

FPV video on your PC, analog or HDZero, with a TP-Link Wi-Fi adapter used as the receiver: no
goggles or video receiver needed. Analog has low latency (about 3 ms from the radio to the screen,
plus your monitor).

Works with: TP-Link Archer T3U Plus, T3U, T4U v3 (Realtek RTL8812BU).
Needs:      Windows 10 or 11 (64-bit), a USB 3 port (usually blue), the WinUSB driver (step 2).


1. Plug in the adapter
   Use a USB 3 port directly on the PC, not a hub or a USB 2 port.

2. Install the WinUSB driver (once)
   kepyur talks to the adapter directly, so Windows' own Wi-Fi driver has to step aside.
   a. Download Zadig from https://zadig.akeo.ie and run it.
   b. Options -> List All Devices.
   c. Pick the adapter in the list: "802.11ac NIC" (or similar), USB ID 2357 0138 (T3U Plus),
      2357 012D (T3U) or 2357 0115 (T4U v3). Check the USB ID before you continue.
   d. Choose WinUSB as the driver on the right, then "Replace Driver" (or "Install Driver").
   The adapter no longer works as normal Wi-Fi while it has this driver.
   To undo: Device Manager -> the adapter -> Uninstall device (tick "delete the driver"), then replug.

3. Watch
   Double-click kepyur.exe. Pick the band (A B E F R L) and the channel your drone's video
   transmitter is on, Analog or HDZero, then Watch. Or press Scan: it searches HDZero and all
   analog bands and watches the strongest signal. The window shows the signal, the video lock and
   the gain while you fly; "Fix driver" puts the WinUSB driver back (see below).

   kepyur opens the adapter when it starts, which takes up to 30 seconds; the picture window
   goes fullscreen as soon as video arrives.
   Esc closes the picture. f switches between fullscreen and a window
   (fullscreen has the lowest latency).

   Without the window: kepyur.bat asks for the channel in a console (R4, 5769, HD R1, or Enter
   to scan), or start it on one directly: kepyur.bat R4   or   kepyur.bat hd R1

   Windows may warn that kepyur.exe is from an unknown publisher (it is not signed):
   "More info" -> "Run anyway".

   HDZero support is new on Windows: it has not been tried with a real HDZero drone on Windows
   yet. It needs more CPU than analog.

If it stops working
   - "adapter not found" or "could not be opened": check it is plugged in. If it is, Windows has
     probably put its own driver back (it does this after some updates or when you replug):
     press "Fix driver" in kepyur.exe or double-click "Fix driver.bat" (both ask for admin),
     or repeat step 2 in Zadig.
   - No picture: check the channel, that the drone's video transmitter is on, and that you chose
     the right system (Analog / HDZero in the window; HD in front of the channel in kepyur.bat).
   - White sparkles very close to the receiver are normal overload; they go away with a bit of distance.
   - bin\kp_live.log has the receiver's status and errors, bin\kp_view.log the picture's latency.

About
   kepyur by gilankpam (https://github.com/gilankpam/kepyur), with Windows additions: the WinUSB
   stall fix (BojanJ), automatic gain, NTSC comb filter and the low-latency viewer.
   Free software under the GNU GPL v2 (LICENSE.txt). The source of this build is available from the
   person who gave it to you.
