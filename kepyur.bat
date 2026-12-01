@echo off
rem kepyur: watch the drone's video. Gain "auto": 15 dB at range, 0 dB while the stream clips at close range
rem (the chip's own AGC keeps the gain too high there: white sparkles on edges).
rem Usage: kepyur.bat [MHz] [gain|auto]     e.g.  kepyur.bat 5658      kepyur.bat 5658 10     Close the window to stop.
rem The picture goes to kp_view in quarter fields as they are decoded (--slices), presented at once: ~3 ms from the
rem decoder to the screen (its latency each second in build\windows\kp_view.log). It opens fullscreen: in a window,
rem Windows may composite it (~14 ms more). f toggles fullscreen, Esc closes.
rem KP_VIEWER=ffplay asks for ffplay instead (whole frames; it queues ~250 ms).
set MHZ=%1
if "%MHZ%"=="" set MHZ=5658
set GAIN=%2
if "%GAIN%"=="" set GAIN=auto
cd /d "%~dp0build\windows"
echo kepyur: %MHZ% MHz, gain %GAIN%  (status in build\windows\kp_live.log, latency in kp_view.log)
if "%KP_VIEWER%"=="ffplay" goto ffplay
if not exist kp_view.exe goto ffplay
.\kp_live.exe --frames --slices 4 --watch %MHZ% --comb --gain %GAIN% 2> kp_live.log | .\kp_view.exe --slices --stats --fullscreen --title "kepyur %MHZ% MHz" 2> kp_view.log
goto :eof
:ffplay
.\kp_live.exe --frames --watch %MHZ% --comb --gain %GAIN% 2> kp_live.log | ffplay -hide_banner -loglevel error -window_title "kepyur %MHZ% MHz" -f rawvideo -pixel_format rgb0 -video_size 720x480 -framerate 60 -fflags nobuffer -flags low_delay -i -
