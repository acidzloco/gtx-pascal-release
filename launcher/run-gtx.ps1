# GTX (Pascal) launcher for LARP + meshemu proxy. Put this file in Larp\bin and run:
#   powershell -NoProfile -ExecutionPolicy Bypass -File run-gtx.ps1
# Optional: -Level 8 -Reach 0.85 (ambient), -Reflection 2 (reflection clamp/fill), -NoBatch (slower).
# Logs go to Larp\logs\gtx-<date-time>\ (run log + meshemu.log). Send that folder back after a crash.
# -Global 6: night-aware ambient floor (see below). -Vise: load VISE 0.4.0 (Luau scripts, e.g. scripts\nofilter.luau) for this run only. See VISE-STAGED.txt.
param([string]$Level = '8', [string]$Reach = '0.85', [string]$Most = '2.5', [string]$Estimate = '0', [string]$Reflection = '2', [string]$Skip = '', [switch]$NoBatch, [string]$Exe = 'larp.exe', [switch]$Vise, [string]$Global = '6', [switch]$Aftermath, [switch]$Dred, [switch]$NoVise, [string]$Floor = '0.008', [bool]$SkyMiss = $true)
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
# v4.1 defaults (2026-12-14): -Level 8 -Global 6, -SkyMiss on, -Reflection 2 on, no VISE, no DRED.
# Launcher screenshot preset: gamma 20 in F10 -> Picture (settings.ini `gamma = 20`); frame_generation off,
# exposure default. -Global 0 = the old constant floor, which turns night scenes white (the night prologue) and flat.
# -Vise loads VISE + No Filter (optional, not shipped).
if ($NoVise) { $Vise = $false }
$out = Join-Path $here "logs\gtx-$stamp"
New-Item -ItemType Directory -Force $out | Out-Null
# -Aftermath (2026-12-13): NVIDIA Aftermath crash dumps into <run folder>\aftermath (the faulting shader of a
# device removal, e.g. the Xid 13 TEX LAYOUT crashes). Runs larp-aftermath.exe (same source, built with
# --features aftermath) unless -Exe names another; GFSDK_Aftermath_Lib.x64.dll must sit in bin.
Get-ChildItem env:LARP_* | ForEach-Object { Remove-Item "env:$($_.Name)" }
# 2026-12-14: the clear above also wiped LARP_AMBIENT_LIVE set in the shell, so bin\ambient-live.txt was never
# read (0 "updated live" lines in all Dec-14 logs; calm/night/etc. stayed at defaults). Set it after the clear.
if (Test-Path (Join-Path $bin 'ambient-live.txt')) { $env:LARP_AMBIENT_LIVE = Join-Path $bin 'ambient-live.txt' }
# Set after the clear above (2026-12-13 fix: set before it, -Dred and -Aftermath were wiped and never on).
# -Dred (2026-12-13): Windows' device-removed data (any card, GTX too): on a crash the log names the
# command each list stopped at and the faulting address. COSTS 3-4x FPS (22 -> 5.5 measured): crash hunts only.
$env:LARP_D3D12_DRED = $(if ($Dred) { '1' } else { '' })
if ($Aftermath) {
    if ($Exe -eq 'larp.exe') { $Exe = 'larp-aftermath.exe' }
    $env:LARP_AFTERMATH = Join-Path $out 'aftermath'
    New-Item -ItemType Directory -Force $env:LARP_AFTERMATH | Out-Null
    $env:LARP_AFTERMATH_PATH = $bin
}

Get-ChildItem env:MESHEMU_* | ForEach-Object { Remove-Item "env:$($_.Name)" }
$env:RUST_LOG = $(if ($Aftermath) { 'info,larp_gpu::aftermath=debug' } else { 'info' })  # Aftermath says 'on' at debug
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
$env:LARP_AMBIENT_ESTIMATE = $Estimate  # -Estimate 0 (default since 2026-12-12 17:00): no 13-tap estimate, constant floor = level. With RT_MISS the 13 taps copied bright objects (jetski ghosts, light streaks) and crushed shade; -Estimate 1.2 = old. -Global (on by default) wins over it.
$env:LARP_AMBIENT_ESTIMATE_FLOOR = $Floor  # -Floor: least floor as a share of level (mode 2-4); 0.008 = crushes dark ground when looking down in mode 4, source default 0.25
# -Global <gain> (2026-12-13, off = 0): one floor for the whole frame = gain x the frame's mean radiance, capped at
# -Level. Day = the constant floor's look, night falls with the frame (Estimate 0 made far trees glow at night).
# Wins over -Estimate. Needs larp.exe with ambient mode 4 (2026-12-13 or later).
$env:LARP_AMBIENT_GLOBAL = $Global
# -Most: cap as a multiple of the floor. 12 tested 2026-12-12 with RT_MISS: did NOT lift the dark shade, back to 2.5.
$env:LARP_AMBIENT_MOST = $Most
# No hardware ray query tier 1.1 on GTX 10: every translated ray query misses, so reflections/GI fall back to
# the title's own miss path (sky/probes) instead of the refused program leaving black (ported from cicicitroen/pascal-gtx10).
$env:LARP_RT_MISS = '1'
# -SkyMiss (v4.1, on by default): CS_RayMiss for opaque/transparent surfaces left out, so missed reflection rays
# stop taking the sky's light indoors (glowing eyes, sunglasses, picture glass, mirrors, chrome). Water keeps its own.
# Needs the v4.1 larp.exe (glowfix base); older exes ignore the variable. Pass -SkyMiss:$false to turn it off.
if ($SkyMiss) { $env:LARP_SKY_MISS_SKIP = '1' }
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
if ($Skip) { $env:LARP_SKIP_PIPELINES += ',' + $Skip }  # -Skip <hash,hash>: extra programs to drop, for bisecting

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

# VISE rides in on larp.exe's static xinput1_4.dll import, so a proxy left in bin would load into EVERY exe
# here (larp-aftermath.exe crash captures too). It is only present while a -Vise run is up: copied from
# xinput1_4.dll.vise-off before the launch, deleted after the exit. A leftover proxy (a killed run) is
# deleted here on the next run without -Vise; anything else named xinput1_4.dll is not touched.
$viseOff   = Join-Path $bin 'xinput1_4.dll.vise-off'
$viseProxy = Join-Path $bin 'xinput1_4.dll'
function Remove-ViseProxy {
    if ((Test-Path $viseProxy) -and (Test-Path $viseOff) -and
        (Get-FileHash $viseProxy).Hash -eq (Get-FileHash $viseOff).Hash) {
        try { Remove-Item $viseProxy -Force }
        catch { Write-Warning 'xinput1_4.dll (VISE proxy) still in use: it is removed on the next run without -Vise' }
    }
}
if ($Vise) {
    if (-not (Test-Path $viseOff)) { throw 'no xinput1_4.dll.vise-off in Larp\bin: VISE is not staged (see VISE-STAGED.txt)' }
    if ((Test-Path $viseProxy) -and (Get-FileHash $viseProxy).Hash -ne (Get-FileHash $viseOff).Hash) {
        throw 'Larp\bin\xinput1_4.dll exists and is not the VISE proxy: refusing to overwrite it'
    }
    Copy-Item $viseOff $viseProxy -Force
    Remove-Item (Join-Path $bin 'vise.log') -ErrorAction SilentlyContinue
} else {
    Remove-ViseProxy
}

"GTX run $stamp  level=$Level reach=$Reach most=$Most estimate=$Estimate global=$Global floor=$Floor aftermath=$([bool]$Aftermath) dred=$([bool]$Dred) exe=$Exe reflection=$Reflection skip=$Skip batch=$(-not $NoBatch) vise=$([bool]$Vise) skymiss=$([bool]$SkyMiss)  logs: $out"
$args_ = @('run', "`"$title`"", '--execute', '--console', 'series-s', '--', '-skipToIIS')
try {
    $p = Start-Process -FilePath (Join-Path $bin $Exe) -ArgumentList $args_ -NoNewWindow -PassThru `
         -RedirectStandardOutput (Join-Path $out 'run.log') -RedirectStandardError (Join-Path $out 'run.log.err')
    $null = $p.Handle
    $p.WaitForExit()
} finally {
    if ($Vise) {
        Remove-ViseProxy
        $viseLog = Join-Path $bin 'vise.log'
        if (Test-Path $viseLog) {
            Copy-Item $viseLog (Join-Path $out 'vise.log') -Force
        } else {
            Write-Warning 'VISE wrote no vise.log this run: it never booted (proxy present? title image matched?). The run itself is still valid, just without VISE.'
        }
    }
}
Copy-Item (Join-Path $bin 'meshemu\meshemu.log') (Join-Path $out 'meshemu.log') -ErrorAction SilentlyContinue
Get-CimInstance Win32_VideoController | Select-Object Name, DriverVersion, AdapterRAM |
    Format-List | Out-File (Join-Path $out 'gpu.txt')
"exit $($p.ExitCode)  -> send folder: $out"
