# Pascal mesh-shader emulation for LARP (GTX 10-series)

A drop-in `d3d12.dll` that lets a Pascal GPU (GTX 1060 / 1070 / 1080 / 1080 Ti — no mesh
shaders, DXR tier 1.0) run a current console title that draws all of its geometry with mesh
shaders, through [LARP](https://github.com/larpcity/larp) on Windows.

Built and measured on a GTX 1080 Ti. **Status: experimental.** The game runs. The longest runs on
record: 111 min of heavy chaos on 12-13 (a v4 precursor build) and 63 min 50 s on v2 (night → flight → day),
both with 0 device removals. The two crash families measured on
12-10/12-11 are closed by the proxy lowering `attributeAtVertex`; the general class (any mesh pair
that needs a barycentric GS) is not proven closed — see [Known issues](#known-issues).

## What's new in v4.1 (2026-12-14)

- **Rainbow mosaic on skin, tattoos and clothes fixed.** Two title compute shaders that compress textures at
  runtime (`CS_CompressBC1Mip0_493aacc1`, `CS_CompressBC3Mip0_fe9b3daf`) were refused by the driver on Pascal
  (`0x8007000E`), so runtime-injected textures (tattoos, skin decals, NPC clothing variants) were read as
  garbage blocks. The package ships small BC1/BC3 encoder replacements in `Larp\bin\shader-replace\`
  (with their `heap-2097152` wide variants); the title's shaders are replaced at load, 0 pipelines refused.
- **`-SkyMiss` on by default:** missed reflection rays no longer take the sky's light on opaque/transparent
  surfaces (glowing eyes, picture glass, mirrors, chrome indoors); water keeps its own.
- **`-Reflection 2` on by default:** the 3x3 clamp + hole fill for reflection fireflies.
- **New launcher defaults:** `-Level 8 -Global 6`, gamma 20 in F10 -> Picture (`gamma = 20` in `settings.ini`),
  frame generation off, exposure default.
- Measured on the GTX 1080 Ti (run 2026-12-14 19:44, `larp.exe` 6F86BAC1): 2 BC shaders replaced, 0 host
  pipelines refused, 0 device removals during the session, 11-14 fps at `-Reflection 2`. The 60-minute run was
  still being watched when this release was published — see Known issues.

## What's new in v4 (2026-12-13)

- **Night looks like night.** The ambient floor now follows the frame (`-Global 4`, the new default): the
  night prologue no longer turns white, and night streets keep dark shade with street lamps and headlights
  standing out. The old constant floor (`-Global 0`) lifted everything to one brightness at night: flat,
  "cartoon", and a white flash in cutscenes.
- **Set gamma to 15** (F10 -> Picture, or `gamma = 15` in `settings.ini`). Gamma 20 lifts every shadow to grey;
  15 measured closest to an RTX card's picture of the same scenes.
- **Stability:** a sampler record that the title leaves in a view heap now gets a null view instead of
  `CreateSampler` there (ported from LARP 1.2.6rc1 / ReVIctory). That write is a suspect for the Xid 13
  "TEX LAYOUT" device removals seen on Pascal; not yet proven by a crash-free 60 min run on this build.
- **The phone screen is readable** (cicicitroen's fix for one program).
- **`-Dred` works now** (an env-variable ordering bug kept it off), but it costs 3-4x fps: crash hunts only.
- Run on a GTX 1080 Ti: 36 min, 0 device removals, 15-20 fps in scenes (median 16.4 in game).

This repository contains **no game data**. You need your own copy of the game and a working
LARP v1.2.3 install.

语言 / Language: [中文说明](README.zh-CN.md)

## How it works

The proxy sits between the game and the real `d3d12.dll` and translates every mesh-shader draw
into compute + vertex shader work a Pascal card can run, then patches the one thing Pascal cannot
do without geometry hardware:

1. **Barycentrics via geometry stage.** LARP rewrites `SV_Barycentrics` to a `LARPBARY` input on
   GPUs without barycentrics and adds a geometry shader for *vertex-shader* pipelines. Emulated
   *mesh* pipelines had no GS, so `LARPBARY` stayed 0 and pixel shaders using
   `dx.op.attributeAtVertex` faulted at address 0 (`Error_DMA_PageFault`). The proxy now builds
   that GS with LARP's own emitter (`larp_shader::emit::barycentrics_emulation_gs`, via
   `tools/larp-bary-gs`) and caches it per VS/PS pair. A pair whose GS cannot be built is not
   drawn — a missing draw beats a device removal.
2. **Batching.** Per-draw compute→graphics transitions cost more than the work itself. Held draws
   get their own scratch base (collision-checked) and one barrier per flush instead of one per
   draw: 19.8 draws per flush measured.
3. **Root signature hygiene.** Setting the root signature that is already set keeps its
   arguments; a fresh one wipes them. Without this the batched draws read stale arguments and
   textures break.

## Requirements

| | |
|---|---|
| GPU | GTX 1060 6 GB or better (Pascal). 3-4 GB cards: expect crashes/out-of-memory |
| Driver | tested on 581.57 — report your version |
| Python | Python 3.6+ on PATH (`py -3` or `python`). The proxy runs `tools/aav_fix.py` to lower `attributeAtVertex`; without it those shaders stay original and the known first-draw crash returns. After installing it, delete `Larp\bin\meshemu\cache\noaav\*.failed`. |
| Host | LARP v1.2.3 (full Windows release), `configure.cmd` done, your own game copy |
| OS | Windows 10/11 x64 |

## Install

> **AMD RDNA 3/4 (RX 7000 / 9000): this pack is not for you.** Those cards have native mesh shaders
> and DXR tier 1.1, so the proxy and `LARP_RT_MISS` here would only cost image and speed. Use
> [`docs/SOP-AMD.md`](docs/SOP-AMD.md) and `launcher/run-amd.ps1` instead.

Download **`gtx-pascal-v4.1.zip`** from [Releases](https://github.com/acidzloco/gtx-pascal-release/releases/latest) (built from this repo's source and patches; `SHA256SUMS.txt` inside). Short version: back up `Larp\bin\larp.exe` and `Larp\bin\d3d12.dll`, copy this package's `Larp\`
over your install, set the shader heap once as Administrator:

```
.\larp.exe nv-profile --mb 2048
```

then run `powershell -NoProfile -ExecutionPolicy Bypass -File .\run-gtx.ps1` from `Larp\bin`.

**Easiest (v4.1): double-click `PLAY-GTX.cmd` in `Larp\bin`.** If the game folder is not set yet it opens a folder picker —
choose the folder that holds `game_scarlett_master.exe` (e.g. `...\Grand Theft Auto VI\game`) — writes
`Larp\game-dir.txt`, sets the shader-heap profile once (UAC), and starts the game with the v4.1 defaults.

Full instructions (in Malay) are in [`docs/SOP-BM.md`](docs/SOP-BM.md); troubleshooting in
[`docs/TROUBLESHOOTING.md`](docs/TROUBLESHOOTING.md).
Preset settings from PascalVODKA v0.8.2 (the competing GTX 10-series pack, tested on the same
GTX 1080 Ti) are recorded in [`docs/VODKA-SETTINGS.md`](docs/VODKA-SETTINGS.md) for reference.

## Measured performance (GTX 1080 Ti, i7-9700K, 32 GB)

| configuration | fps |
|---|---|
| LARP alone, mesh shaders unemulated | does not draw |
| proxy, no batching | 9.2 |
| proxy + batching v1 | 5.3 (broken textures) |
| proxy + batching v2 | 15.4-16.5 |
| proxy + batching v2 + RS fix (shipped) | 14.9 median, 24.6 in a car |

Emulation is ~48 % of GPU time; the run is CPU-bound. Expect roughly: 1080 Ti 14-15, 1080 ~12,
1070 8-10, 1060 5-7.

## Known issues

- **Crash on the first draw of some mesh+bary-GS pairs** (`Error_DMA_PageFault`, address 0,
  fragment shader, device removed), typically 2-16 minutes in. Every root argument is present at
  the fault; suspect the `t252` offset coming from `UserData` constant buffer 0 on first use.
  The two families measured here (`ps=37e1433b`, then `68c114bb`) are **closed** by the proxy
  lowering `attributeAtVertex` (`tools/aav_fix.py`) — 63 min 50 s afterwards with 0 device
  removals. The general class is **not** proven closed: a pair that needs a barycentric GS and has
  none is still a candidate. If you hit one, send the log folder — it moves the diagnosis.
- First launch is slow: LARP translates ~90 000 pipelines and the proxy converts mesh shaders on
  demand. 15-30 minutes of pinned CPU on a modern 8-core is normal. Do not kill it.
- Skinning/mesh quality is emulated, not native: 48 of 8 058 VS/PS register pairs have no remap.
- **Speckles on water and wet surfaces** (single bright pixels — "fireflies"). Reflection rays that miss
  without hardware ray tracing leave holes and probe garbage in the reflection resolve. v4.1 enables the clamp
  by default (`-Reflection 2` / `LARP_AMBIENT_REFLECTION=2`): it caps each reflected pixel against its 3x3
  neighbourhood and fills empty ones. The gain is how many times its 3x3 neighbours' mean a pixel may be, so
  higher is looser — 2 ships, 3-4 if the cloud reflection looks soft, lower only if dots survive; `-Reflection 0`
  turns it off. The matte-surface version of the same artefact is what `LARP_AMBIENT_MOST` clamps.
- **After a crash, restart the PC before playing again.** On 12-13 four crashes followed each other, each sooner
  than the last, with no reboot in between; after a reboot, runs of 111 min were clean. Send the run's folder
  `Larp\logs\gtx-<time>` and your GPU model.
- **Known v4.1 limitations (no hardware ray tracing):**
  - Eyes in dim interiors have no catch-light. `-SkyMiss` (on by default in v4.1) stops glossy surfaces indoors
    (glass, picture frames, mirrors) from reflecting the sky instead of the room.
  - The rainbow mosaic on arms, skin and clothes is fixed in v4.1 by the BC1/BC3 shader replacements; if it
    still appears, make sure `Larp\bin\shader-replace\4e296b1885c37b29.compute.dxil` and
    `95988cc1e16f1d89.compute.dxil` were copied and the run log says `shader replaced`.
  - The floor follows the whole frame, so the same wall can get a little brighter when the camera turns toward
    lights. A steadier version is being tested.
  - Ghosting on fast motion comes from the low frame rate plus TAA. Frame generation needs an upscaler, and
    FSR on a 1080 Ti measured lower fps, so it stays off.
  - Long-session device removals (`0x887A0005`) are still seen: on 2026-12-14 one glowfix session hit it after
    ~42 minutes, and a session with many F10 setting changes hit it earlier. Restart the PC after a crash; the
    60-minute stability run of this exact build was still in progress at publication.
- **v3 note: the ambient stand-in was a constant floor (`-Estimate 0`, the default since 12-12).**
  The 13-tap estimate it replaced copied bright objects into dark walls (ghost copies on walls, light
  streaks across characters) once `LARP_RT_MISS` changed what the light buffer holds. With the constant
  floor those copies are gone and shaded surfaces keep their detail: at one spot, pixels below luma 8 fell
  from 42.67% to 3.79% and mean luma rose 59.7 -> 84.4, while an already-good scene moved only
  2.15% -> 1.73% (that pair is the control). At night that constant floor made planes and trees glow
  and the night prologue turn white, which is what v4's `-Global 4` fixes. `-Estimate 1.2` restores the
  older behaviour.
- **No 3 x 60 min run yet on this configuration.** The 63 min 50 s record above was taken before the
  ambient default changed.

## Not included (deliberately)

Game files, dump instructions, translated shader caches (`meshemu/cache`, any `.dxil` produced
from the game), and LARP binaries. Those are the game's data, not ours. Do not send them to this
repository either.

## Building

- `proxy/` — the `d3d12.dll`: adjust the `vcvars64.bat` path in `build.cmd` for your MSVC, then
  run it. `clampargs.h` and `nullvs.h` are pre-generated from the `.hlsl` sources.
- `tools/larp-bary-gs/` — the GS builder. It links against `larp_shader`, so build it as an app
  inside a LARP v1.2.3 workspace (`cargo build --release -p larp-bary-gs`).
- `larp-patch/larp-1.2.3-local.patch` — the modifications our `larp.exe` carries, as a diff
  against upstream v1.2.3. Apply with `git apply`, build with `RUSTUP_TOOLCHAIN=1.98.1 cargo
  build --release -p larp`.
- `larp-patch/larp-1.2.3-rtmiss.patch` — the `LARP_RT_MISS` port (`crates/larp-shader` and
  `crates/larp-gpu/src/shader_replace.rs`), kept separate because it changes the translation cache key:
  applying it re-translates the whole pipeline set once (~90 000 pipelines).
- `larp-patch/larp-1.2.3-v4.patch` — v4 on top of the two above (ambient mode 4, the sampler guard, the phone
  screen fix, the reflection clamp on indirect dispatches). Apply all three, one command each, in
  this order: `git apply larp-1.2.3-local.patch`, then `git apply larp-1.2.3-rtmiss.patch`, then
  `git apply larp-1.2.3-v4.patch` (one `git apply` with all three fails: v4 builds on the other two). The phone fix re-translates
  only that one program.

## License

GPL-3.0 (see [`LICENSE`](LICENSE)), inherited from the FF7:Rebirth Mesh-Shaderless patch this
proxy is forked from. Third-party notices in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)
and `proxy/dxc-licenses/`. LARP is GPL-3.0 and is not distributed here; the three patches under `larp-patch/` are our
modifications to it and carry the same license.

## Credits

- meshemu proxy base: FF7:Rebirth Mesh-Shaderless patch by JamieTheAnything and contributors
- LARP: the layer, the shader emitter, and the console-shader translation
- `LARP_RT_MISS` — every substituted ray query misses, so a card without DXR tier 1.1 accepts the program
  instead of dropping it: ported from cicicitroen's
  [pascal-gtx10](https://github.com/cicicitroen/pascal-gtx10) (GPL-3.0). The water fix is that author's
  design; this project ported it to LARP 1.2.3, added the `LARP_RT_MISS` switch, and took the
  measurements.
- The phone screen fix (program `909d7b7af414d9e0`): also cicicitroen's
  [pascal-gtx10](https://github.com/cicicitroen/pascal-gtx10) (GPL-3.0), copied as-is.
- The sampler-in-view-heap guard: staticman256's ReVIctory commit c8e29fa, as carried by LARP 1.2.6rc1.
- **PascalVODKA** by [CheatoOfficial](https://github.com/CheatoOfficial/pascalvodka) (GPL-3.0) —
  the other GTX 10-series pack we tested against on the same 1080 Ti. Its Pascal base is
  cicicitroen's [pascal-gtx10](https://github.com/cicicitroen/pascal-gtx10) on top of
  skuza-oss/vodka. Its v0.8.2 preset and comparison numbers are recorded in
  [`docs/VODKA-SETTINGS.md`](docs/VODKA-SETTINGS.md); our BC1/BC3 replacement shaders drop into
  its `shader-replace\` folder unchanged. Go give it a star.
- The GS, batching, root-signature work, ambient mode 4 and the measurements: this project
