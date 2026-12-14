# PLAY-GTX.ps1 - double-click launcher (called by PLAY-GTX.cmd).
# If the game folder is not known yet, asks for it once (pick the folder that holds
# game_scarlett_master.exe) and writes Larp\game-dir.txt. Then starts run-gtx.ps1 with the v4.1 defaults.
$ErrorActionPreference = 'Stop'
$bin  = $PSScriptRoot
$here = Split-Path -Parent $bin
Add-Type -AssemblyName System.Windows.Forms | Out-Null

function Test-GameDir([string]$d) {
    if ([string]::IsNullOrWhiteSpace($d)) { return $false }
    try { return (Test-Path -LiteralPath (Join-Path $d 'game_scarlett_master.exe')) } catch { return $false }
}

# 1. Must be inside a real LARP install (the zip is an overlay).
if (-not (Test-Path -LiteralPath (Join-Path $here 'data'))) {
    [System.Windows.Forms.MessageBox]::Show(
        "Folder 'data' tiada sebelah bin.`n`nCopy folder 'Larp' dari zip ke atas folder LARP v1.2.3 yang dah ada (pilih Replace),`nlepas tu jalankan PLAY-GTX.cmd dari Larp\bin.`n`n(The zip is an overlay for a LARP v1.2.3 install: copy its Larp folder over yours first.)",
        'PLAY-GTX', 'OK', 'Warning') | Out-Null
    exit 1
}

# 2. Find or ask for the game folder (game-dir.txt, first line).
$gameFile = Join-Path $here 'game-dir.txt'
$gameDir = $null
if (Test-Path -LiteralPath $gameFile) {
    $g = (Get-Content -LiteralPath $gameFile -TotalCount 1).Trim()
    if (Test-GameDir $g) { $gameDir = $g }
}
while (-not $gameDir) {
    $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
    $dlg.Description = 'Pilih folder GAME (yang ada game_scarlett_master.exe) / Pick the game folder containing game_scarlett_master.exe'
    $dlg.ShowNewFolderButton = $false
    if ($dlg.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) {
        Write-Host 'Dibatalkan. / Cancelled.'
        exit 1
    }
    $pick = $dlg.SelectedPath
    if (Test-GameDir $pick) {
        $gameDir = $pick
    } else {
        # Maybe the parent folder was picked: look one level down.
        $hit = Get-ChildItem -LiteralPath $pick -Directory -ErrorAction SilentlyContinue |
               Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'game_scarlett_master.exe') } |
               Select-Object -First 1
        if ($hit) {
            $gameDir = $hit.FullName
        } else {
            [System.Windows.Forms.MessageBox]::Show("game_scarlett_master.exe tak dijumpai dalam:`n$pick`n`nPilih folder yang betul (cth ...\Grand Theft Auto VI\game).", 'PLAY-GTX', 'OK', 'Warning') | Out-Null
        }
    }
}
if (-not (Test-Path -LiteralPath $gameFile) -or ((Get-Content -LiteralPath $gameFile -TotalCount 1).Trim() -ne ($gameDir -replace '\\','/'))) {
    Set-Content -LiteralPath $gameFile -Value ($gameDir -replace '\\','/') -Encoding ASCII
    Write-Host "game-dir.txt disimpan / saved: $gameDir"
}

# 3. First run: set the NVIDIA shader-heap profile (needs Administrator once).
$marker = Join-Path $bin '.nvprofile-ok'
if (-not (Test-Path -LiteralPath $marker)) {
    Write-Host 'Set shader heap profile (UAC prompt, sekali je / once)...'
    try {
        $p = Start-Process -FilePath (Join-Path $bin 'larp.exe') -ArgumentList @('nv-profile','--mb','2048') -Verb RunAs -Wait -PassThru
        if ($p.ExitCode -eq 0) { Set-Content -LiteralPath $marker -Value 'ok' -Encoding ASCII }
        else { Write-Host "nv-profile exit $($p.ExitCode) - boleh run manual: .\larp.exe nv-profile --mb 2048" }
    } catch {
        Write-Host 'UAC dibatalkan - jalan tanpa profile (boleh run manual sebagai Admin: .\larp.exe nv-profile --mb 2048)'
    }
}

# 4. Go: the launcher runs the game and blocks until it exits.
& (Join-Path $bin 'run-gtx.ps1')
