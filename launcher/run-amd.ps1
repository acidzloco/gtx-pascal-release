# Launcher for AMD RDNA 3 / 4 (RX 7000 / 9000): LARP with no Pascal workarounds.
#
# These cards have native mesh shaders (RDNA 3/4) and DXR tier 1.1, so the GTX pack's
# proxy is not wanted and must not be loaded: bin\d3d12.dll would still be picked up by
# name from the exe's folder. This script refuses to continue while it is there.
#
# What it deliberately does NOT set: LARP_RT_MISS (that makes every ray query miss), any
# LARP_AMBIENT_* (the Pascal ambient floor over-brightens a frame the engine lights
# itself), and MESHEMU_* (no proxy at all).

param(
    [string]$Console = 'series-x',   # 16 GB card: series-x. 8 GB card: series-s
    [string]$Fps = '',               # 30 / 40 / 60 only (LARP_FRAME_RATE); empty = title default
    [string]$Exe = 'larp.exe',
    [switch]$Force                   # continue even with a d3d12.dll beside the exe
)

$ErrorActionPreference = 'Stop'
$bin = $PSScriptRoot
if (-not (Test-Path (Join-Path $bin $Exe))) { throw "no $Exe in $bin - run this from Larp\bin" }
if (-not (Test-Path (Join-Path $bin '..\game-dir.txt'))) { throw 'no ..\game-dir.txt - run configure.cmd first' }
$gameDir = (Get-Content (Join-Path $bin '..\game-dir.txt') -TotalCount 1).Trim()
$title = Join-Path $gameDir 'game_scarlett_master.exe'
if (-not (Test-Path $title)) { throw "no game at $title - fix game-dir.txt" }

$proxy = Join-Path $bin 'd3d12.dll'
if ((Test-Path $proxy) -and -not $Force) {
    Write-Host ''
    Write-Host 'A d3d12.dll sits beside larp.exe. If that is the Pascal proxy (meshemu), it WILL be loaded'
    Write-Host 'and your RDNA card will run the GTX pack emulation instead of native mesh shaders.'
    Write-Host "Rename it away (d3d12.dll.pascal) or pass -Force if it is a different DLL you want."
    throw 'refusing to launch with an unknown d3d12.dll beside the exe'
}

# Nothing from a previous Pascal session may leak into this run.
Get-ChildItem env:LARP_* -ErrorAction SilentlyContinue | ForEach-Object { Remove-Item "env:$($_.Name)" }
Get-ChildItem env:MESHEMU_* -ErrorAction SilentlyContinue | ForEach-Object { Remove-Item "env:$($_.Name)" }
$env:LARP_AUDIO_LOCK = '1'
if ($Fps -ne '') {
    if ($Fps -notin @('30', '40', '60')) { throw "-Fps accepts 30, 40 or 60 only (settings.rs)" }
    $env:LARP_FRAME_RATE = $Fps
}

$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$out = Join-Path $PSScriptRoot "logs\amd-$stamp"
New-Item -ItemType Directory -Force $out | Out-Null

"AMD run $stamp  console=$Console fps=$(if ($Fps) { $Fps } else { 'default' })  logs: $out"
# --skipToIIS is the title's own skip-intro argument; remove it if you want the intro.
$args_ = @('run', "`"$title`"", '--execute', '--console', $Console, '--', '-skipToIIS')
$p = Start-Process -FilePath (Join-Path $bin $Exe) -ArgumentList $args_ -NoNewWindow -PassThru `
     -RedirectStandardOutput (Join-Path $out 'run.log') -RedirectStandardError (Join-Path $out 'run.log.err')
$null = $p.Handle
$p.WaitForExit()
Get-CimInstance Win32_VideoController | Select-Object Name, DriverVersion, AdapterRAM |
    Format-List | Out-File (Join-Path $out 'gpu.txt')
"exit $($p.ExitCode)  -> send folder: $out"
