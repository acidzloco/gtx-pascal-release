# SOP: GTA VI (LARP) di GTX Pascal (1060 / 1070 / 1080 / 1080 Ti)

Pakej ni bagi kad GTX (yang takde mesh shader) jalankan game melalui meshemu proxy.
**Status: TEST.** Game boleh jalan (~13-19 fps di 1080 Ti), tapi **masih crash** bila objek tertentu
muncul pertama kali (selalunya dalam 2-16 minit). Kita tengah betulkan. Log kau sangat membantu.

## Apa kau perlukan sendiri (TAK ada dalam pakej)
1. Game dump kau sendiri (folder yang ada `game_scarlett_master.exe`).
2. LARP v1.2.3 (pakej penuh, folder `Larp\`) yang dah siap `configure.cmd` (game-dir.txt menunjuk ke game).
3. Driver NVIDIA untuk Pascal (R580 / 581.xx). Yang kami uji: **581.57** - kalau kau guna versi lain,
   tulis nombor versi dalam report, sebab crash boleh datang dari driver.

## Apa ada dalam pakej
| Fail | Guna |
|---|---|
| `Larp\bin\larp.exe` | Build LARP yang kita guna untuk semua test |
| `Larp\bin\d3d12.dll` | meshemu Pascal proxy (emulasi mesh shader) |
| `Larp\bin\meshemu\tools\*` | Penukar shader + bary GS tool + dxcompiler |
| `Larp\bin\run-gtx.ps1` | Launcher |

Takde shader game dalam pakej ni. Folder `Larp\bin\meshemu\cache\` akan dibina sendiri di PC kau
(first launch lambat, beberapa minit compile, itu normal).

## Install
1. **Backup dulu** `Larp\bin\larp.exe` kau: rename jadi `larp.exe.original`.
   Kalau ada `Larp\bin\d3d12.dll`, rename jadi `d3d12.dll.original`.
2. Extract zip. Copy folder `Larp\` dari zip ke atas folder `Larp\` kau (pilih *Replace*).
3. Sekali je, buka **PowerShell as Administrator** dalam folder `Larp\bin`, run:
   ```
   .\larp.exe nv-profile --mb 2048
   ```
   Kena keluar `shader heap set to 2048 MiB`.

## Main
Buka PowerShell biasa dalam `Larp\bin`, run:
```
powershell -NoProfile -ExecutionPolicy Bypass -File .\run-gtx.ps1
```
- VRAM kecil (1060 3GB/6GB) atau kerap crash awal: cuba `-Level 2`.
- Jangan run benda berat lain masa test (render, AI, browser banyak tab).

## Lepas crash / habis main
Script akan cetak `send folder: ...\Larp\logs\gtx-<tarikh>`. **Zip folder tu dan hantar balik**, sekali
dengan: model GPU, berapa minit main, dan apa yang berlaku masa crash (contoh: malam, dalam kereta, pokok).

## Uninstall
Delete `Larp\bin\d3d12.dll`, `Larp\bin\run-gtx.ps1`, folder `Larp\bin\meshemu\`, rename balik
`larp.exe.original` -> `larp.exe`. Buang profile heap (admin): `.\larp.exe nv-profile --remove`.

## Jangan
- Jangan share folder `meshemu\cache\` atau apa-apa fail shader (`.dxil`) pada orang lain: itu dari game.
- Jangan share pakej ni secara public. Untuk tester kenalan je.
