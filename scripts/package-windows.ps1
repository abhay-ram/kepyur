# The Windows package: kepyur.exe (the launcher, kepyur_gui.pyw frozen with PyInstaller), kepyur.bat (the same
# without a window of its own), the tools in bin\, README, licence -> kepyur-windows.zip beside the clone.
# Build the tools first (scripts/build-windows.sh). Needs a Python with tkinter and PyInstaller:
#   powershell -File scripts\package-windows.ps1 -Python C:\path\to\venv\Scripts\python.exe
param([string]$Python = "python", [string]$Out = (Join-Path (Split-Path $PSScriptRoot -Parent) "..\kepyur-windows.zip"))
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$build = Join-Path $root "build\windows"
$stage = Join-Path $root "build\package\kepyur"
$work = Join-Path $root "build\package\pyinstaller"

if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force (Join-Path $stage "bin") | Out-Null

# the launcher as one exe, with the app icon
& $Python -m PyInstaller --noconfirm --onefile --noconsole --name kepyur --icon (Join-Path $root "kepyur.ico") `
  --distpath $stage --workpath $work --specpath $work (Join-Path $root "kepyur_gui.pyw")
if ($LASTEXITCODE -ne 0) { throw "PyInstaller failed" }

# the tools and what they need beside them
foreach ($f in "kp_live.exe", "kp_view.exe", "libgcc_s_seh-1.dll", "libstdc++-6.dll", "libwinpthread-1.dll") {
  Copy-Item (Join-Path $build $f) (Join-Path $stage "bin")
}
Copy-Item (Join-Path $root "scripts\fix-driver.ps1") (Join-Path $stage "bin")
Copy-Item (Join-Path $root "kepyur.ico") $stage
foreach ($f in "kepyur.bat", "Fix driver.bat", "README.txt") {  # CRLF: cmd's labels need it
  $t = [IO.File]::ReadAllText((Join-Path $root "packaging\windows\$f")) -replace "`r?`n", "`r`n"
  [IO.File]::WriteAllText((Join-Path $stage $f), $t)
}
$t = [IO.File]::ReadAllText((Join-Path $root "LICENSE")) -replace "`r?`n", "`r`n"
[IO.File]::WriteAllText((Join-Path $stage "LICENSE.txt"), $t)

$Out = [IO.Path]::GetFullPath($Out)
if (Test-Path $Out) { Remove-Item $Out }
Compress-Archive -Path $stage -DestinationPath $Out
"{0} ({1:N1} MB)" -f $Out, ((Get-Item $Out).Length / 1MB)
