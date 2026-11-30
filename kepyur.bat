@echo off
rem kepyur: watch the drone's video. Gain "auto": 15 dB at range, 0 dB while the stream clips at close range
rem (the chip's own AGC keeps the gain too high there: white sparkles on edges).
rem Usage: kepyur.bat [MHz] [gain|auto]     e.g.  kepyur.bat 5658      kepyur.bat 5658 10     Close the window to stop.
set MHZ=%1
if "%MHZ%"=="" set MHZ=5658
set GAIN=%2
if "%GAIN%"=="" set GAIN=auto
cd /d "%~dp0build\windows"
echo kepyur: %MHZ% MHz, gain %GAIN%  (status in build\windows\kp_live.log)
kp_live.exe --frames --watch %MHZ% --comb --gain %GAIN% 2> kp_live.log | ffplay -hide_banner -loglevel error -window_title "kepyur %MHZ% MHz" -f rawvideo -pixel_format rgb0 -video_size 720x480 -framerate 60 -fflags nobuffer -flags low_delay -i -
