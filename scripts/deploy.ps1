param(
    [string]$GameDir = 'D:\SteamLibrary\steamapps\common\Elite Dangerous\Products\elite-dangerous-odyssey-64',
    [string]$Build = ''
)

# Copy edrt.addon64, edrt_logic.dll and addon\shaders\*.hlsl into the game directory. Add-only:
# this script performs no deletion and explicitly refuses to target d3d11.dll / dxgi.dll (EDHM and ReShade itself).
# During a hot swap the game writes its own edrt_logic_<n>.dll copies there; those belong to the host and the script leaves them alone.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
if (-not $Build) { $Build = Join-Path $root 'build' }

$forbidden = @('d3d11.dll', 'dxgi.dll')

function Copy-WithBackup([string]$Source, [string]$Destination) {
    $name = [System.IO.Path]::GetFileName($Destination)
    if ($forbidden -contains $name) {
        throw "refusing to touch injection file: $Destination"
    }
    if (Test-Path $Destination) {
        Copy-Item $Destination "$Destination.bak" -Force
        Write-Host "backup  $Destination -> $Destination.bak"
    }
    Copy-Item $Source $Destination -Force
    Write-Host "deploy  $Source -> $Destination"
}

if (-not (Test-Path $GameDir)) { throw "game dir not found: $GameDir" }
if (-not (Test-Path (Join-Path $GameDir 'EliteDangerous64.exe'))) {
    throw "not the ED Odyssey folder (EliteDangerous64.exe missing): $GameDir"
}

$addon = Join-Path $Build 'edrt.addon64'
if (-not (Test-Path $addon)) { throw "build the add-on first: $addon" }
Copy-WithBackup $addon (Join-Path $GameDir 'edrt.addon64')

# The logic module must be swapped together with the host: swapping only the dll is a hot swap, and it will not load unless the host is deployed
$logic = Join-Path $Build 'edrt_logic.dll'
if (-not (Test-Path $logic)) { throw "build the logic module first: $logic" }
Copy-WithBackup $logic (Join-Path $GameDir 'edrt_logic.dll')

$shaders = Join-Path $root 'addon\shaders'
if (Test-Path $shaders) {
    Get-ChildItem -Path $shaders -Filter *.hlsl | ForEach-Object {
        Copy-WithBackup $_.FullName (Join-Path $GameDir $_.Name)
    }
}

Write-Host 'done. d3d11.dll / dxgi.dll untouched.'
