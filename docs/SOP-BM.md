# SOP: GTA VI (LARP) di GTX Pascal (1060 / 1070 / 1080 / 1080 Ti)

Pakej ni bagi kad GTX (yang takde mesh shader) jalankan game melalui meshemu proxy.

**Status: BETA — pakej `v4`, 13 Disember 2026.** Malam dah betul: tak lagi putih silau atau rupa "cartoon",
lampu jalan dan lampu kereta menyerlah. Skrin phone boleh baca. Fix sampler untuk crash Xid 13 "TEX LAYOUT"
dah masuk (belum terbukti 60 minit). Air laut, shade dan cop hantu kekal macam v3. Log kau yang paling membantu.

## Apa kau perlukan sendiri (TAK ada dalam pakej)

1. Game dump kau sendiri (folder yang ada `game_scarlett_master.exe`).
2. LARP v1.2.3 (pakej penuh, folder `Larp\`) yang dah siap `configure.cmd` (`game-dir.txt` menunjuk ke
   game kau).
3. Driver NVIDIA untuk Pascal (R580 / 581.xx). Yang kami uji: **581.57**. Kalau kau guna versi lain,
   tulis nombor versi dalam report, sebab crash boleh datang dari driver.
4. **Python 3.6+ dalam PATH** (`py -3` atau `python`). Proxy guna dia untuk lower
   `dx.op.attributeAtVertex`; tanpa Python, crash first-draw yang lama akan balik. Tengok langkah 4
   dalam Install — bukan setakat install, marker lama pun kena buang.

## Apa ada dalam pakej

| Fail | Guna |
|---|---|
| `Larp\bin\larp.exe` | Build LARP yang kita guna untuk semua test |
| `Larp\bin\d3d12.dll` | meshemu Pascal proxy (emulasi mesh shader) |
| `Larp\bin\meshemu\tools\*` | Penukar shader + bary GS tool + dxcompiler |
| `Larp\bin\run-gtx.ps1` | Launcher (default dah ditetapkan untuk kad Pascal) |
| `tools\aav_fix.py` | Lower `attributeAtVertex` (dipanggil proxy sendiri) |

Takde shader game dalam pakej ni. Folder `Larp\bin\meshemu\cache\` dibina sendiri di PC kau.

## Install

1. **Backup dulu** `Larp\bin\larp.exe`: rename jadi `larp.exe.original`.
   Kalau ada `Larp\bin\d3d12.dll`, rename jadi `d3d12.dll.original`.
2. Download **`gtx-pascal-v4.zip`** dari https://github.com/acidzloco/gtx-pascal-release/releases/latest (中文：从这里下载). Extract zip. Copy folder `Larp\` dari zip ke atas folder `Larp\` kau (pilih *Replace*).
3. Sekali je, buka **PowerShell as Administrator** dalam folder `Larp\bin`, run:
   ```
   .\larp.exe nv-profile --mb 2048
   ```
   Kena keluar `shader heap set to 2048 MiB`. (Kad 6GB: `--mb 1024`.)
4. Sekali je, pastikan Python betul-betul jalan, dari `Larp\bin`:
   ```
   py -3 -c "import sys; print(sys.version)"
   ```
   Kalau keluar nombor versi 3.6+, ok. Lepas pasang Python (atau lepas tukar versi), **padam**
   `Larp\bin\meshemu\cache\noaav\*.failed` kalau ada — marker tu kekal dan buat proxy ingat shader tu
   memang tak boleh dibaiki.

## Gamma 15 (penting, sekali je)

Dalam game tekan **F10 -> Picture -> gamma = 15** (atau tulis `gamma = 15` dalam
`Larp\data\7952987A\settings.ini`). Gamma 20 naikkan semua bayang jadi kelabu macam berkabus; 15 paling dekat
dengan rupa kad RTX dalam scene yang sama.

## Main

Buka PowerShell biasa dalam `Larp\bin`, run:

```
powershell -NoProfile -ExecutionPolicy Bypass -File .\run-gtx.ps1
```

**Launch pertama lambat: 15-30 minit CPU penuh** (~90 000 pipeline diterjemah + shader mesh
ditukar). Jangan kill. Launch seterusnya jauh lebih cepat.

Default dalam launcher (v4, 13-12): `-Global 4 -Level 4 -Reach 0.85 -Most 2.5 -Estimate 0 -Reflection 0`.

| Param | Default | Bila nak ubah |
|---|---|---|
| `-Global` | 4 | **Biar.** Lantai cahaya ikut terang scene: malam kekal gelap. `-Global 0` = lantai tetap lama (malam jadi putih/"cartoon") |
| `-Estimate 0` | 0 | Biar. `-Global` menang atas dia |
| `-Level` | 4 | VRAM kecil (1060 3GB/6GB) atau kerap crash awal: `-Level 2` |
| `-Reach` | 0.85 | Biar. Rendah = lebih gelap dan lebih berkontras |
| `-Most` | 2.5 | Kalau malam nampak petak-petak warna atas tangan/lengan watak: cuba `-Most 1.5` dan report |
| `-Dred` | off | Hanya untuk buru crash: rekod punca crash dalam log, tapi **FPS jatuh 3-4 kali** |
| `-Reflection` | 0 | Kalau nampak titik putih berkelip atas air: `-Reflection 2` (naik 3-4 kalau awan nampak lembut) |
| `-Skip` | kosong | **Jangan skip program RT.** Kita dah cuba: jetski hilang dan device removed |

Jangan run benda berat lain masa test (render, AI, browser banyak tab). Audio crackle = CPU starving,
bukan bug shader.

## Lepas crash / habis main

**Kalau crash: RESTART PC dulu sebelum main semula.** Tanpa restart, crash datang berturut-turut dan makin
cepat (kami ukur: 14, 12.5, 12, 3.5 minit). Lepas restart, run 111 minit bersih.

Script akan cetak `send folder: ...\Larp\logs\gtx-<tarikh>`. **Zip folder tu dan hantar balik**, sekali
dengan:

- model GPU + versi driver,
- berapa minit main, dan apa yang kau buat masa crash (contoh: malam, dalam kereta, dekat pokok),
- jam dalam game (siang / senja / malam) — untuk laporan malam, tulis juga `-Estimate` yang dipakai.

**Kalau crash, jangan tutup window.** Biar launcher habis sendiri: exit code dan baris terakhir dalam
log tu yang bezakan fault (`0x887A0005`) dengan hang/TDR (`0x887A0006`). Window yang ditutup tangan =
`exit 0`, dan kita tak boleh tahu apa berlaku.

## Jangan

- Jangan share folder `meshemu\cache\`, `cache\gs\`, `dump\` atau apa-apa fail shader (`.dxil`) pada
  orang lain: itu dari game, bukan dari kita.
- Jangan `-Skip` program ray-tracing (lihat jadual di atas).
- Jangan share pakej ni secara public. Untuk tester kenalan je.

## Uninstall

Delete `Larp\bin\d3d12.dll`, `Larp\bin\run-gtx.ps1`, folder `Larp\bin\meshemu\`, rename balik
`larp.exe.original` -> `larp.exe`. Buang profile heap (admin): `.\larp.exe nv-profile --remove`.

---

## 中文速查（简要）

**状态：BETA（`v4`，2026-12-13）。** 夜晚已修好：不再整屏发白，也不再像"卡通"，路灯和车灯清晰突出。
手机屏幕可以看清。针对 Xid 13 "TEX LAYOUT" 崩溃的采样器修复已加入（尚未经 60 分钟验证）。
海面反射、阴影细节、无鬼影与 v3 相同。

**请把 gamma 设为 15**：游戏内按 **F10 -> Picture -> gamma = 15**（或在
`Larp\data\7952987A\settings.ini` 写 `gamma = 15`）。gamma 20 会让阴影发灰像起雾。

**崩溃后请先重启电脑再玩。** 不重启的话崩溃会接连发生、一次比一次快；重启后可连续 111 分钟无崩溃。

自己需要准备：① 自己的游戏 dump；② 完整 LARP v1.2.3 且 `configure.cmd` 已指向游戏；
③ NVIDIA Pascal 驱动（我们测的是 581.57，用别的版本请在报告里写版本号）；
④ **Python 3.6+ 在 PATH 中**（`py -3` 或 `python`）—— 否则旧的 `attributeAtVertex` 首绘崩溃会回来。

安装：从 https://github.com/acidzloco/gtx-pascal-release/releases/latest 下载 `gtx-pascal-v4.zip`；先备份 `larp.exe`（和 `d3d12.dll`），解压覆盖 `Larp\`；管理员 PowerShell 里运行一次
`.\larp.exe nv-profile --mb 2048`（6GB 卡用 `--mb 1024`）；再运行一次
`py -3 -c "import sys; print(sys.version)"` 确认 Python，然后**删除** `Larp\bin\meshemu\cache\noaav\*.failed`
（如果有），否则那些着色器永远不会再被修复。

启动（`Larp\bin` 里）：
`powershell -NoProfile -ExecutionPolicy Bypass -File .\run-gtx.ps1`
首次启动要翻译约 90 000 条管线，**CPU 满载 15-30 分钟属正常，不要强杀**。

默认值（v4）：`-Global 4 -Level 4 -Reach 0.85 -Most 2.5 -Estimate 0 -Reflection 0`。
`-Global 4` 让补光下限跟随场景亮度（夜里保持暗）；`-Global 0` 是旧的固定下限（夜里发白）。
夜间人物手臂出现彩色小方块时可试 `-Most 1.5` 并报告；`-Dred` 只用于排查崩溃（帧率掉 3-4 倍）；`-Level 2` 给 3GB/6GB 卡；
水面有白色闪点用 `-Reflection 2`；**不要 `-Skip` 光线追踪程序**（会让物体消失并 device removed）。

出问题后：把 `Larp\logs\gtx-<日期>` 整个文件夹压缩寄回，附上显卡型号、驱动版本、玩了多久、崩溃时在做什么
（白天/夜晚）、以及所用的 `-Estimate`。**崩溃时不要关窗口**，让启动器自己结束。

不要分享 `meshemu\cache\`、`cache\gs\`、`dump\` 或任何 `.dxil`（那是游戏的数据）；
本包只给熟人测试，不要公开发布。
