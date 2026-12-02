@echo off
rem kepyur: FPV video (analog or HDZero) from a TP-Link Archer T3U Plus / T3U / T4U v3 (WinUSB driver, see README.txt).
rem   kepyur.bat            asks for the channel (Enter: search analog and HDZero, watch the strongest)
rem   kepyur.bat R4         analog, a band and channel     kepyur.bat 5769    analog, a frequency in MHz
rem   kepyur.bat hd R1      HDZero on R1                   kepyur.bat scan    search both, watch the strongest
setlocal
cd /d "%~dp0bin"

set CH_A1=5865& set CH_A2=5845& set CH_A3=5825& set CH_A4=5805& set CH_A5=5785& set CH_A6=5765& set CH_A7=5745& set CH_A8=5725
set CH_B1=5733& set CH_B2=5752& set CH_B3=5771& set CH_B4=5790& set CH_B5=5809& set CH_B6=5828& set CH_B7=5847& set CH_B8=5866
set CH_E1=5705& set CH_E2=5685& set CH_E3=5665& set CH_E4=5645& set CH_E5=5885& set CH_E6=5905& set CH_E7=5925& set CH_E8=5945
set CH_F1=5740& set CH_F2=5760& set CH_F3=5780& set CH_F4=5800& set CH_F5=5820& set CH_F6=5840& set CH_F7=5860& set CH_F8=5880
set CH_R1=5658& set CH_R2=5695& set CH_R3=5732& set CH_R4=5769& set CH_R5=5806& set CH_R6=5843& set CH_R7=5880& set CH_R8=5917
set CH_L1=5362& set CH_L2=5399& set CH_L3=5436& set CH_L4=5473& set CH_L5=5510& set CH_L6=5547& set CH_L7=5584& set CH_L8=5621

set CH=%~1%~2
if not "%CH%"=="" goto have
echo kepyur - FPV video, analog or HDZero
echo.
echo   Analog:  the band and channel (R4, F2, E1, A3, B5, L1) or a frequency in MHz (5769)
echo   HDZero:  HD and the channel (HD R1 ... HD R8)
echo   Or just press Enter to search both and watch the strongest signal.
echo.
set /p CH=Channel:
:have
if defined CH set CH=%CH: =%
if not defined CH set CH=scan
if /i "%CH%"=="scan" goto scan

set SYS=analog
set KIND=
if /i "%CH:~0,2%"=="HD" (
  set SYS=HDZero
  set KIND=--hdz
  set CH=%CH:~2%
)
set MHZ=
echo %CH%| findstr /r "^[0-9][0-9][0-9][0-9]$" >nul && set MHZ=%CH%
if "%MHZ%"=="" call set MHZ=%%CH_%CH%%%
if "%MHZ%"=="" (
  echo Unknown channel "%CH%". Use e.g. R4, F2, 5769, or HD R1 for HDZero.
  pause
  exit /b 1
)
echo Watching %SYS% on %CH% (%MHZ% MHz).
echo Starting the adapter takes up to 30 seconds; the picture goes fullscreen once video arrives.
echo Esc closes the picture, f toggles fullscreen. Status: bin\kp_live.log
.\kp_live.exe --frames --slices 4 --watch %MHZ% %KIND% --comb --gain auto 2> kp_live.log | .\kp_view.exe --slices --stats --fullscreen --title "kepyur %SYS% %CH% %MHZ% MHz" 2> kp_view.log
goto done

:scan
echo Starting the adapter (up to 30 seconds), then searching HDZero (R1-R8) and all analog bands,
echo and watching the strongest signal. The picture goes fullscreen once video arrives.
echo Esc closes it, f toggles fullscreen.
.\kp_live.exe --frames --slices 4 --scan --system both --comb --gain auto 2> kp_live.log | .\kp_view.exe --slices --stats --fullscreen --title "kepyur" 2> kp_view.log

:done
findstr /c:"open failed" kp_live.log >nul && (
  echo.
  echo The adapter could not be opened. Is it plugged in, and on the WinUSB driver? See README.txt.
  pause
)
