@echo off
rem Puts the WinUSB driver back on the adapter when Windows has swapped its own Wi-Fi driver back in
rem (after a Windows update or replugging). Needs Zadig to have been run once (README.txt). Asks for admin.
powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process powershell -Verb RunAs -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-NoExit','-File','\"%~dp0bin\fix-driver.ps1\"'"
