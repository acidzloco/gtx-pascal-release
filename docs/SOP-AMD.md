# SOP: GTA VI (LARP) di AMD RDNA 3 / 4 (RX 7000 / 9000) — **bukan** pack GTX

Kad RDNA 3/4 ada **mesh shader asli** dan **DXR tier 1.1**, jadi semua kerja Pascal dalam pack
`gtx-pascal-release` ni tak perlu — malah merosakkan.

## Jangan (paling penting)

| Jangan | Sebab |
|---|---|
| Jangan copy `d3d12.dll` proxy | Kad ni tak perlu emulasi mesh shader; proxy cuma tambah kos (convert + batch + GS) |
| Jangan set `LARP_RT_MISS=1` | RT_MISS paksa **setiap ray query miss**; kad ni boleh trace betul → air, GI, shadow hilang jadi fallback |
| Jangan set `LARP_AMBIENT_*` | Floor Pascal akan bakar frame yang enjin dah lighting sendiri |
| Jangan guna `run-gtx.ps1` | Ia set semua knob Pascal di atas |

## Perlu

1. Game dump sendiri + LARP **v1.2.3 stock** (atau build kita, tapi tanpa knob Pascal).
2. Driver AMD Adrenalin terkini untuk RDNA 4.
3. VRAM: 16 GB cukup (title minta ~12 GB pada profil Series X).
4. Fail `launcher\run-amd.ps1` dari repo ni (takde knob Pascal; ia **menolak** jalan kalau ada
   `d3d12.dll` di sebelah `larp.exe`).

## Jalan

Dalam `Larp\bin` (letak `run-amd.ps1` situ), PowerShell biasa:

```
powershell -NoProfile -ExecutionPolicy Bypass -File .\run-amd.ps1
```

- `-Console series-s` untuk kad 8 GB (default `series-x`, 16 GB).
- `-Fps 60` kalau nak cap 60 (hanya 30/40/60 diterima).
- Dalam menu game: **ray tracing ON**, upscaler (FSR) ON, resolution ikut kad.

## Angka jangkaan (bukan janji)

Satu laporan benchmark pada line layer yang sama (bukan build ni) untuk **RX 9070 XT 16 GB** +
Ryzen 7 7800X3D, Windows 11, profil **Series X**, 1440p dengan FSR dari 1080p, RT **off**:
~**36.5 fps** (27.4 ms), VRAM **12.31 GB**. Layer itu guna DXR 1.1 asli; shadow pass turun ~80×
berbanding emulasi software. Anggap ini kelas prestasi, bukan nombor yang dijanjikan.

## Kalau ada masalah

Zip folder `Larp\bin\logs\amd-<tarikh>\` dan hantar dengan: model kad, versi driver, profil
(`series-x`/`series-s`), resolusi + upscaler, RT on/off, berapa minit main, dan apa berlaku.
Jangan tutup window masa crash — exit code dan baris terakhir dalam log tu yang berguna.

## Jangan share

Folder cache shader (`.dxil`, `meshemu\cache`, `dump\`) — itu data game, bukan milik kita.

---

## 中文（AMD RDNA 3/4 速查）

RDNA 3/4 原生支持 **mesh shader** 和 **DXR tier 1.1**，所以本仓库里的 Pascal 方案全部不适用，甚至有害。

**不要做**：不要复制 `d3d12.dll` 代理（本地卡不需要网格着色器模拟）；不要设置 `LARP_RT_MISS=1`
（它会让每条光线查询都 miss，丢掉真实的反射/GI/阴影）；不要设置 `LARP_AMBIENT_*`（Pascal 的环境光下限会
把画面烧掉）；不要用 `run-gtx.ps1`（它会打开全部 Pascal 开关）。

**需要**：自己的游戏 dump + LARP v1.2.3（原版，或本项目构建但不加 Pascal 开关）；最新 Adrenalin 驱动；
16 GB 显存（Series X 配置约需 12 GB）；本仓库的 `launcher\run-amd.ps1`（不含 Pascal 开关，并且如果
`larp.exe` 旁边存在 `d3d12.dll` 会拒绝启动）。

**运行**（在 `Larp\bin`）：`powershell -NoProfile -ExecutionPolicy Bypass -File .\run-amd.ps1`
8 GB 卡加 `-Console series-s`；需要帧率上限用 `-Fps 60`（只接受 30/40/60）。游戏内：**开启光线追踪**、
开启 FSR。

**参考性能**（其它同族层的基准，不是本构建）：RX 9070 XT 16GB + 7800X3D，Windows 11，Series X，
1440p（FSR 从 1080p 升采样），RT 关闭：约 **36.5 fps**（27.4 ms），显存 **12.31 GB**。

出问题请把 `Larp\bin\logs\amd-<日期>\` 整个压缩寄回，附显卡、驱动版本、配置、分辨率和问题描述。
崩溃时不要关窗口。不要分享任何 `.dxil` / `meshemu\cache` / `dump`（那是游戏数据）。
