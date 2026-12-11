# GTX (Pascal) launcher for LARP + meshemu proxy. Put this file in Larp\bin and run:
#   powershell -NoProfile -ExecutionPolicy Bypass -File run-gtx.ps1
# Optional: -Level 2.5 -Reach 0.7 (ambient), -Reflection 2 (reflection clamp/fill), -NoBatch (slower).
# Logs go to Larp\logs\gtx-<date-time>\ (run log + meshemu.log). Send that folder back after a crash.
param([string]$Level = '4', [string]$Reach = '0.85', [string]$Reflection = '0', [switch]$NoBatch, [string]$Exe = 'larp.exe')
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
# profile covers sunrise, midday, dusk and midnight without relaunching. The gain is 1.2, not below 1.0: at 3.0
# the lifted ground fed the radiance that set the next frame's floor, the floor climbed to its ceiling and the
# sky went black at dawn, and 1.2 measured clean at all four times of day. The floor share keeps a dark
# foreground out of pure black; MOST clamps the noise the title's probe resolve leaves behind (the glitter on
# matte surfaces).
$env:LARP_AMBIENT_ESTIMATE = '1.2'
$env:LARP_AMBIENT_ESTIMATE_FLOOR = '0.008'
$env:LARP_AMBIENT_MOST = '2.5'
# The screen-space reflections the title resolves are capped against their 3x3 neighbourhood, and pixels that
# carry nothing take the neighbourhood's average (crates/larp-gpu/src/reflection.rs). The gain is how many
# times its neighbours' mean a pixel may be, so a HIGHER gain is looser (keeps real clouds, kills only the
# extreme dots) and a lower one is tighter (dulls a real mirror). Off by default: the A/B on this build is
# still pending. Start at 2, raise to 3-4 if the cloud reflection looks soft, lower only if dots survive.
if ($Reflection -match '^[0-9]+(\.[0-9]+)?$' -and [double]$Reflection -gt 0) {
    $env:LARP_AMBIENT_REFLECTION = $Reflection
} elseif ($Reflection -ne '0') {
    Write-Warning "-Reflection '$Reflection' is not a number; the reflection clamp stays off"
}
# Radio and music in a vehicle are a burst of new voices; unlocked, the mixer misses its deadline (crackle).
$env:LARP_AUDIO_LOCK = '1'
$env:MESHEMU_BATCH = $(if ($NoBatch) { '' } else { '1' })
# Three indirect-lighting programs walk ray-tracing structures that nothing builds on this card and read
# whatever was in that memory: indoors that is white grain on floors, parquet and clothing. Dropping their
# pipelines (the shader ids are the title's own 16-hex hashes) costs no measurable fps and leaves the rest of
# the lighting alone — measured on a Pascal build of the same title.
$env:LARP_SKIP_PIPELINES = 'f22a76fcb967ee59,b58eb3ca6ee46427,f607780aa8e502d0'

# `attributeAtVertex` lowering runs in tools\aav_fix.py, so the proxy needs a Python 3.6+ it can start
# ("py -3", then "python"; the script uses f-strings, so 2.x and 3.0-3.5 do not count). Without one the
# shader stays original, the known first-draw fault comes back, and the proxy marks it
# bin\meshemu\cache\noaav\<id>.failed so it is never retried: installing Python afterwards then needs those
# markers deleted, or the fix stays invisible.
$python = $null
if (Get-Command py -ErrorAction SilentlyContinue) {
    try { & py -3 -c 'import sys; sys.exit(0 if sys.version_info >= (3, 6) else 1)' 2>$null; if ($LASTEXITCODE -eq 0) { $python = 'py -3' } } catch { }
}
if (-not $python -and (Get-Command python -ErrorAction SilentlyContinue)) {
    try { & python -c 'import sys; sys.exit(0 if sys.version_info >= (3, 6) else 1)' 2>$null; if ($LASTEXITCODE -eq 0) { $python = 'python' } } catch { }
}
if (-not $python) {
    Write-Warning 'no Python 3.6+ found (tried "py -3" and "python"): shaders that need attributeAtVertex lowering stay original, which is the known first-draw crash. Install Python 3, then delete Larp\bin\meshemu\cache\noaav\*.failed so they are lowered on the next run.'
} else {
    # meshemu\cache, not Larp\cache: the proxy lives in Larp\bin and keeps its own dir under bin\meshemu.
    $aavDir = Join-Path $bin 'meshemu\cache\noaav'
    if (Test-Path $aavDir) {
        $failed = @(Get-ChildItem $aavDir -Filter *.failed -ErrorAction SilentlyContinue).Count
        if ($failed -gt 0) {
            Write-Host "aav: $failed shader(s) marked .failed in bin\meshemu\cache\noaav and will not be lowered - delete those files to retry now that Python is present"
        }
    }
}

"GTX run $stamp  level=$Level reach=$Reach reflection=$Reflection batch=$(-not $NoBatch)  logs: $out"
$args_ = @('run', "`"$title`"", '--execute', '--console', 'series-s', '--', '-skipToIIS')
$p = Start-Process -FilePath (Join-Path $bin $Exe) -ArgumentList $args_ -NoNewWindow -PassThru `
     -RedirectStandardOutput (Join-Path $out 'run.log') -RedirectStandardError (Join-Path $out 'run.log.err')
$null = $p.Handle
$p.WaitForExit()
Copy-Item (Join-Path $bin 'meshemu\meshemu.log') (Join-Path $out 'meshemu.log') -ErrorAction SilentlyContinue
Get-CimInstance Win32_VideoController | Select-Object Name, DriverVersion, AdapterRAM |
    Format-List | Out-File (Join-Path $out 'gpu.txt')
"exit $($p.ExitCode)  -> send folder: $out"
