@echo off
rem kepyur on this PC: scan, watch the strongest pilot, show the picture. Extra args go to kp_live
rem (e.g. --watch 5800 to skip the scan). Status lines go to build\windows\kp_live.log.
rem The picture goes to kp_view (the newest frame only: ~11 ms behind, against ffplay's ~250 ms); set KP_VIEWER=ffplay
rem to use ffplay instead (it is needed for its keys and its codecs, not for this).
cd /d "%~dp0..\build\windows"
if "%KP_VIEWER%"=="ffplay" goto ffplay
if not exist kp_view.exe goto ffplay
"%~dp0..\build\windows\kp_live.exe" --frames %* 2> kp_live.log | kp_view.exe --size 720x480 --title kepyur
goto :eof
:ffplay
"%~dp0..\build\windows\kp_live.exe" --frames %* 2> kp_live.log | ffplay -hide_banner -loglevel error -window_title kepyur -f rawvideo -pixel_format rgb0 -video_size 720x480 -framerate 60 -fflags nobuffer -flags low_delay -i -
