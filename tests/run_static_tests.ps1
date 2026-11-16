$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'build\BLESync.exe'
if (-not (Test-Path $exe)) { throw 'BLESync.exe missing.' }
$ini = Join-Path $root 'build\BLESync.ini'
if (-not (Test-Path $ini)) { throw 'BLESync.ini missing.' }
$text = Get-Content -Raw -Encoding UTF8 $ini
if (-not [regex]::IsMatch($text, '(?m)^StoragePath=')) { throw 'StoragePath missing.' }
if (-not [regex]::IsMatch($text, '(?m)^ScanInterval=')) { throw 'ScanInterval missing.' }
if (-not [regex]::IsMatch($text, '(?m)^LogSensitiveNames=')) { throw 'LogSensitiveNames missing.' }
if (-not [regex]::IsMatch($text, '(?m)^Enabled=')) { throw 'WiFi Enabled missing.' }
if (-not [regex]::IsMatch($text, '(?m)^SyncOnWiFiEnable=')) { throw 'WiFi SyncOnWiFiEnable missing.' }
if (-not [regex]::IsMatch($text, '(?m)^SyncOnBluetoothEnable=')) { throw 'Bluetooth SyncOnBluetoothEnable missing.' }
function Invoke-BLESync([string]$argument, [int]$timeoutSeconds = 10) {
  $p = Start-Process -FilePath $exe -ArgumentList $argument -PassThru -WindowStyle Hidden
  if (-not $p.WaitForExit($timeoutSeconds * 1000)) {
    Stop-Process -Id $p.Id -Force
    throw ($argument + ' timed out.')
  }
  return $p.ExitCode
}
$statusExit = Invoke-BLESync '--status' 10
if ($statusExit -ne 0) { throw ('--status returned ' + $statusExit) }
$unknownExit = Invoke-BLESync '--unknown-test-option' 10
if ($unknownExit -eq 0) { throw 'Unknown option returned success.' }
$captureExit = Invoke-BLESync '--capture' 15
if ($captureExit -notin @(0, 1)) { throw ('--capture returned unexpected code ' + $captureExit) }
$storage = 'D:\Storageredirect\BLESyncData'
$acl = (Get-Acl $storage).Access | ForEach-Object { $_.IdentityReference.Value }
if ($acl -contains 'Everyone' -or $acl -contains 'BUILTIN\Users' -or $acl -contains 'NT AUTHORITY\Authenticated Users') {
  throw 'Storage ACL grants access to ordinary users.'
}
$metadata = Join-Path $storage 'state\metadata.ini'
if (-not (Test-Path $metadata)) { throw 'metadata.ini missing.' }
$instance = Join-Path $storage 'state\instance.ini'
if (-not (Test-Path $instance)) { throw 'instance.ini missing.' }
$logPath = Join-Path $storage 'logs\BLESync.log'
if (Test-Path $logPath) {
  $log = Get-Content -Raw $logPath
  if ([regex]::IsMatch($log, '(?i)link.?key')) { throw 'Log contains Link Key text.' }
  if ([regex]::IsMatch($log, '(?i)[0-9a-f]{32,}')) { throw 'Log contains long hexadecimal text.' }
}

# Tombstone contract: --wifi-prune must delete the Global XML and clear metadata without scanning
# or propagating. This uses a throwaway storage directory.
$temp = Join-Path ([System.IO.Path]::GetTempPath()) ('blesync-tombstone-' + [Guid]::NewGuid().ToString('N'))
try {
  $storage = Join-Path $temp 'storage'
  $wifi = Join-Path $storage 'wifi'
  $profiles = Join-Path $wifi 'profiles'
  $tombstones = Join-Path $wifi 'tombstones'
  New-Item -ItemType Directory -Force -Path $profiles, $tombstones | Out-Null
  $testExe = Join-Path $temp 'BLESync.exe'
  Copy-Item $exe $testExe
  @"
[BLESync]
StoragePath=$storage
ScanInterval=5
LogLevel=INFO
LogSensitiveNames=false

[WiFi]
Enabled=true
ScanInterval=5
SyncOnServiceStart=false
SyncOnWiFiEnable=false
"@ | Set-Content -Path (Join-Path $temp 'BLESync.ini') -Encoding UTF8

  $xml = @'
<WLANProfile xmlns="http://www.microsoft.com/networking/WLAN/profile/v1">
  <name>TombstoneTest</name>
  <SSIDConfig><SSID><name>TombstoneTest</name></SSID></SSIDConfig>
  <connectionType>ESS</connectionType><connectionMode>manual</connectionMode>
  <MSM><security><authEncryption><authentication>open</authentication><encryption>none</encryption><useOneX>false</useOneX></authEncryption></security></MSM>
</WLANProfile>
'@
  $normalized = ($xml -replace "`r`n", "`n" -replace "`r", "`n").Trim()
  $sha = [System.Security.Cryptography.SHA256]::Create()
  try {
    $hash = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($normalized))).Replace('-', '').ToLowerInvariant()
  }
  finally {
    $sha.Dispose()
  }
  $profilePath = Join-Path $profiles ($hash + '.xml')
  Set-Content -LiteralPath $profilePath -Value $xml -Encoding UTF8
  Set-Content -LiteralPath (Join-Path $tombstones 'ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff.tombstone') -Value "ssid_hex=546f6d6273746f6e6554657374`nexpires=2000000000`n" -Encoding UTF8
  Set-Content -LiteralPath (Join-Path $wifi 'metadata.ini') -Value "[WiFi]`r`nProfileCount=1`r`nProfileHash=$hash`r`n" -Encoding UTF8

  $prune = Start-Process -FilePath $testExe -ArgumentList '--wifi-prune' -Wait -PassThru -WindowStyle Hidden
  if ($prune.ExitCode -ne 0) { throw ('--wifi-prune returned ' + $prune.ExitCode) }
  if (Test-Path -LiteralPath $profilePath) { throw 'Tombstoned Global profile was not deleted.' }
  $metadata = Get-Content -Raw -LiteralPath (Join-Path $wifi 'metadata.ini')
  if ($metadata -notmatch 'ProfileCount=0') { throw 'Tombstone prune did not update ProfileCount.' }
  Write-Output 'PASS: tombstone prune deleted the Global profile.'
}
finally {
  if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue }
}

Write-Output ('PASS: CLI and capture checks completed; capture_exit=' + $captureExit)
