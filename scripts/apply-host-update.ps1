param(
    [string]$GameDir = 'D:\SteamLibrary\steamapps\common\Elite Dangerous\Products\elite-dangerous-odyssey-64'
)

# Swap the .new files already in the game directory to their final names. File moves only:
#   * refuse to run while the game process is running, and never terminate it;
#   * rename the old file to a backup first, so a failure never leaves neither the old nor the new file in place;
#   * touch only edrt.addon64 / edrt_logic.dll, never d3d11.dll / dxgi.dll.
$ErrorActionPreference = 'Stop'

if (-not (Test-Path $GameDir)) {
    throw "game dir not found: $GameDir"
}

$running = Get-Process -Name 'EliteDangerous64' -ErrorAction SilentlyContinue
if ($null -ne $running) {
    throw "EliteDangerous64.exe is running (pid $($running.Id)); close the game first. This script never kills it."
}

$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'

$hostNew = Join-Path $GameDir 'edrt.addon64.new'
$hostTarget = Join-Path $GameDir 'edrt.addon64'
$logicNew = Join-Path $GameDir 'edrt_logic.new.dll'
$logicTarget = Join-Path $GameDir 'edrt_logic.dll'

if (-not (Test-Path $hostNew)) {
    throw "nothing staged: $hostNew missing"
}

# Swap the host first: it is only loaded the next time the game starts.
if (Test-Path $hostTarget) {
    $backup = "$hostTarget.old-$stamp"
    Move-Item -LiteralPath $hostTarget -Destination $backup
    Write-Host "backup  $hostTarget -> $backup"
}
Move-Item -LiteralPath $hostNew -Destination $hostTarget
Write-Host "swap    $hostNew -> $hostTarget"

# The logic module and the host must be paired (v2); if a .new file is present, swap it too.
if (Test-Path $logicNew) {
    if (Test-Path $logicTarget) {
        $logicBackup = Join-Path $GameDir "edrt_logic.old-$stamp.dll"
        Move-Item -LiteralPath $logicTarget -Destination $logicBackup
        Write-Host "backup  $logicTarget -> $logicBackup"
    }
    Move-Item -LiteralPath $logicNew -Destination $logicTarget
    Write-Host "swap    $logicNew -> $logicTarget"
} else {
    Write-Host "note: no edrt_logic.new.dll staged; logic module left as is (host expects an ABI v2 logic module)"
}

Write-Host 'done. d3d11.dll / dxgi.dll untouched.'
