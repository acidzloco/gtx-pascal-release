# GTX (Pascal) launcher for LARP + meshemu proxy. Put this file in Larp\bin and run:
#   powershell -NoProfile -ExecutionPolicy Bypass -File run-gtx.ps1
# Optional: -Level 2.5 -Reach 0.7 (ambient), -NoBatch (slower, for comparison).
# Logs go to Larp\logs\gtx-<date-time>\ (run log + meshemu.log). Send that folder back after a crash.
param([string]$Level = '4', [string]$Reach = '0.85', [switch]$NoBatch, [string]$Exe = 'larp.exe')
$ErrorActionPreference = 'Stop'
$bin  = $PSScriptRoot
$here = Split-Path -Parent $bin

$gameFile = Join-Path $here 'game-dir.txt'
if (-not (Test-Path $gameFile)) { throw 'no game-dir.txt: run configure.cmd first' }
$gameDir = (Get-Content $gameFile -TotalCount 1).Trim()
$title = Join-Path $gameDir 'game_scarlett_master.exe'
if (-not (Test-Path $title)) { throw "no game at ${title}: run configure.cmd again" }
if (-not (Test-Path (Join-Path $bin 'd3d12.dll'))) { throw 'no d3d12.dll (meshemu proxy) in Larp\bin' }
if (-not (Test-Path (Join-Path $bin 'meshemu\tools\larp-bary-gs.exe'))) { throw 'no meshemu\tools\larp-bary-gs.exe' }

$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$out = Join-Path $here "logs\gtx-$stamp"
New-Item -ItemType Directory -Force $out | Out-Null

Get-ChildItem env:LARP_* | ForEach-Object { Remove-Item "env:$($_.Name)" }
Get-ChildItem env:MESHEMU_* | ForEach-Object { Remove-Item "env:$($_.Name)" }
$env:RUST_LOG = 'info'
$env:LARP_CACHE_DIR  = Join-Path $here 'cache'
$env:LARP_DATA_DIR   = Join-Path $here 'data'
# 30: the title's pacer takes 30/40/60 only. A 25 or 24 lock has to come from RTSS or the driver.
$env:LARP_FRAME_RATE = '30'
$env:LARP_DLSS_PATH  = Join-Path $bin 'dlss'
$env:LARP_FSR_PATH   = Join-Path $bin 'fsr'
$env:LARP_DS_TRIGGERS = '1'
$env:LARP_PROMPTS = 'auto'
$env:LARP_AMBIENT = $Level
$env:LARP_AMBIENT_REACH = $Reach
# The shipped preset (measured on a GTX 1080 Ti, 12-11): the floor follows the frame's own radiance, so one
# profile covers sunrise, midday, dusk and midnight without relaunching. Estimate stays below 1.0 so the
# bounce can never feed itself; the floor share keeps a dark foreground out of pure black; MOST clamps the
# noise the title's probe resolve leaves behind (the glitter on matte surfaces).
$env:LARP_AMBIENT_ESTIMATE = '1.2'
$env:LARP_AMBIENT_ESTIMATE_FLOOR = '0.008'
$env:LARP_AMBIENT_MOST = '2.5'
# Radio and music in a vehicle are a burst of new voices; unlocked, the mixer misses its deadline (crackle).
$env:LARP_AUDIO_LOCK = '1'
$env:MESHEMU_BATCH = $(if ($NoBatch) { '' } else { '1' })

"GTX run $stamp  level=$Level reach=$Reach batch=$(-not $NoBatch)  logs: $out"
$args_ = @('run', "`"$title`"", '--execute', '--console', 'series-s', '--', '-skipToIIS')
$p = Start-Process -FilePath (Join-Path $bin $Exe) -ArgumentList $args_ -NoNewWindow -PassThru `
     -RedirectStandardOutput (Join-Path $out 'run.log') -RedirectStandardError (Join-Path $out 'run.log.err')
$null = $p.Handle
$p.WaitForExit()
Copy-Item (Join-Path $bin 'meshemu\meshemu.log') (Join-Path $out 'meshemu.log') -ErrorAction SilentlyContinue
Get-CimInstance Win32_VideoController | Select-Object Name, DriverVersion, AdapterRAM |
    Format-List | Out-File (Join-Path $out 'gpu.txt')
"exit $($p.ExitCode)  -> send folder: $out"
