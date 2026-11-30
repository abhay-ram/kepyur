<#
.SYNOPSIS
  A proper kepyur shortcut: the launcher (kepyur_gui.pyw) with the app icon, no console window, on the Desktop and
  in the Start Menu.

.DESCRIPTION
  Points the shortcut at a windowed Python (pyw.exe, or pythonw.exe found on PATH) so nothing flashes a console, sets
  "Start in" to the kepyur folder, the tooltip, and the icon from kepyur.ico (scripts/make-icon.py builds it).

  The launcher opens idle: pick a channel (or Scan) and press Watch. Nothing starts until you do.

.PARAMETER Python
  The pythonw.exe (or pyw.exe) to launch with. Default: the Windows launcher's default interpreter if it has
  tkinter, else the first pythonw.exe on PATH whose python.exe has it.

.PARAMETER ExtraArgs
  More arguments for kepyur_gui.pyw, one string, e.g. "--mhz 5658".

.PARAMETER NoDesktop
  Only the Start Menu entry.

.PARAMETER NoStartMenu
  Only the Desktop shortcut.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File scripts\make-shortcut.ps1
#>
[CmdletBinding()]
param(
  [string]$Python,
  [string]$ExtraArgs = "",
  [switch]$NoDesktop,
  [switch]$NoStartMenu
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot            # .../kepyur
$gui = Join-Path $root "kepyur_gui.pyw"
$ico = Join-Path $root "kepyur.ico"
if (-not (Test-Path $gui)) { throw "kepyur_gui.pyw not found next to scripts\: $gui" }

function Test-Tk([string]$pythonExe) {
  # a windowed interpreter prints nothing, so the check runs the console one beside it
  if (-not (Test-Path $pythonExe)) { return $false }
  & $pythonExe -c "import tkinter" 2>$null
  return $LASTEXITCODE -eq 0
}

if (-not $Python) {
  $launcher = Join-Path $env:WINDIR "pyw.exe"
  if ((Test-Path $launcher) -and (Test-Tk (Join-Path $env:WINDIR "py.exe"))) {
    $Python = $launcher                             # the launcher picks the default 3.x interpreter
  } else {
    foreach ($c in (Get-Command pythonw.exe -All -ErrorAction SilentlyContinue)) {
      $console = Join-Path (Split-Path -Parent $c.Source) "python.exe"
      if (Test-Tk $console) { $Python = $c.Source; break }
    }
  }
}
if (-not $Python) {
  throw "No Python with tkinter found. Install Python 3 from python.org (tkinter is included), or pass -Python <pythonw.exe>."
}
if (-not (Test-Path $ico)) {
  Write-Host "kepyur.ico missing; building it (needs Pillow: python scripts\make-icon.py)" -ForegroundColor Yellow
}

$shell = New-Object -ComObject WScript.Shell
function New-KepyurShortcut([string]$path) {
  $dir = Split-Path -Parent $path
  if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }
  $previous = $null
  if (Test-Path $path) { $previous = $shell.CreateShortcut($path).TargetPath }
  $sc = $shell.CreateShortcut($path)
  $sc.TargetPath = $Python
  $sc.Arguments = '"' + $gui + '"' + $(if ($ExtraArgs) { " $ExtraArgs" } else { "" })
  $sc.WorkingDirectory = $root
  $sc.WindowStyle = 1                                # normal, not maximised/minimised
  if (Test-Path $ico) { $sc.IconLocation = "$ico,0" }
  $sc.Description = "kepyur - FPV receiver: analog video on the T3U Plus, scan, gain, 3D SLAM"
  $sc.Save()
  Write-Host "  $path" -ForegroundColor Green
  if ($previous -and $previous -ne $Python) { Write-Host "    (was $previous)" -ForegroundColor DarkGray }
}

Write-Host "kepyur shortcut -> $Python `"$gui`""
if (-not $NoDesktop) { New-KepyurShortcut (Join-Path ([Environment]::GetFolderPath('Desktop')) "kepyur.lnk") }
if (-not $NoStartMenu) {
  New-KepyurShortcut (Join-Path ([Environment]::GetFolderPath('Programs')) "kepyur.lnk")
}
if ($env:WINDIR) {
  # make Explorer pick the new icon up now, not after its cache expires
  $refresh = Join-Path $env:WINDIR "System32\ie4uinit.exe"
  if (Test-Path $refresh) { & $refresh -show 2>$null }
}
Write-Host "Done. The launcher opens idle: pick a channel or Scan, then Watch."
