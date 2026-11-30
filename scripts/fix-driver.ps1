# Force the WinUSB driver (the one Zadig installed) back onto a plugged-in TP-Link 8812BU adapter.
# Windows ranks its own Realtek Wi-Fi driver higher and keeps putting it back; this forces WinUSB like Zadig does.
# Needs admin (the launcher asks Windows for it). Does nothing to other adapters.
$ErrorActionPreference = 'Stop'
Add-Type -Namespace KP -Name NewDev -MemberDefinition @'
[DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern bool UpdateDriverForPlugAndPlayDevices(IntPtr hwnd, string hwid, string inf, uint flags, out bool reboot);
'@
$pids = '0115', '012D', '0138'
$dev = Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -match "^USB\\VID_2357&PID_($($pids -join '|'))\\" } | Select-Object -First 1
if (-not $dev) { Write-Host 'No T4U v3 / T3U / T3U Plus plugged in.'; exit 2 }
$pid_ = ([regex]'PID_([0-9A-F]{4})').Match($dev.InstanceId).Groups[1].Value
$hwid = "USB\VID_2357&PID_$pid_"
$svc = (Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName DEVPKEY_Device_Service).Data
if ($svc -eq 'WinUSB') { Write-Host "$hwid already on WinUSB."; exit 0 }
# Zadig's package for this id (libwdi), newest first
$inf = Get-ChildItem "$env:WINDIR\INF\oem*.inf" | Where-Object {
  $t = Get-Content $_.FullName -Raw; $t -match 'libwdi' -and $t -match "VID_2357&PID_$pid_"  # Zadig writes DeviceID without the USB\ prefix
} | Sort-Object LastWriteTime -Descending | Select-Object -First 1
if (-not $inf) { Write-Host "No Zadig WinUSB package for ${hwid}: run Zadig once first."; exit 3 }
$reboot = $false
if (-not [KP.NewDev]::UpdateDriverForPlugAndPlayDevices([IntPtr]::Zero, $hwid, $inf.FullName, 1, [ref]$reboot)) {
  Write-Host "Failed (error $([Runtime.InteropServices.Marshal]::GetLastWin32Error()))."; exit 1
}
Write-Host "$hwid now on WinUSB ($($inf.Name))."
