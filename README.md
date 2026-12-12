# Pascal mesh-shader emulation for LARP (GTX 10-series)

A drop-in `d3d12.dll` that lets a Pascal GPU (GTX 1060 / 1070 / 1080 / 1080 Ti — no mesh
shaders, DXR tier 1.0) run a current console title that draws all of its geometry with mesh
shaders, through [LARP](https://github.com/larpcity/larp) on Windows.

Built and measured on a GTX 1080 Ti. **Status: experimental.** The game runs, and the longest run on
record is 63 min 50 s (night → flight → day, 0 device removals). The two crash families measured on
12-10/12-11 are closed by the proxy lowering `attributeAtVertex`; the general class (any mesh pair
that needs a barycentric GS) is not proven closed — see [Known issues](#known-issues).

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

Short version: back up `Larp\bin\larp.exe` and `Larp\bin\d3d12.dll`, copy this package's `Larp\`
over your install, set the shader heap once as Administrator:

```
.\larp.exe nv-profile --mb 2048
```

then run `powershell -NoProfile -ExecutionPolicy Bypass -File .\run-gtx.ps1` from `Larp\bin`.

Full instructions (in Malay) are in [`docs/SOP-BM.md`](docs/SOP-BM.md); troubleshooting in
[`docs/TROUBLESHOOTING.md`](docs/TROUBLESHOOTING.md).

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
  without hardware ray tracing leave holes and probe garbage in the reflection resolve. `run-gtx.ps1
  -Reflection 2` caps each reflected pixel against its 3x3 neighbourhood and fills empty ones
  (`LARP_AMBIENT_REFLECTION`; it ships off because the A/B on this build is still pending). The gain is how
  many times its 3x3 neighbours' mean a pixel may be, so higher is looser — 2 first, 3-4 if the cloud
  reflection looks soft, lower only if the dots survive. The matte-surface version of the same artefact is
  what `LARP_AMBIENT_MOST` clamps.
- **The ambient stand-in is a constant floor on this build (`-Estimate 0`, the default since 12-12).**
  The 13-tap estimate it replaced copied bright objects into dark walls (ghost copies on walls, light
  streaks across characters) once `LARP_RT_MISS` changed what the light buffer holds. With the constant
  floor those copies are gone and shaded surfaces keep their detail: at one spot, pixels below luma 8 fell
  from 42.67% to 3.79% and mean luma rose 59.7 -> 84.4, while an already-good scene moved only
  2.15% -> 1.73% (that pair is the control). **Night is not tested on this setting**: a constant floor at
  midnight is the configuration that previously made planes and trees glow while the sky went black.
  `-Estimate 1.2` restores the old behaviour.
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

## License

GPL-3.0 (see [`LICENSE`](LICENSE)), inherited from the FF7:Rebirth Mesh-Shaderless patch this
proxy is forked from. Third-party notices in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)
and `proxy/dxc-licenses/`. LARP is GPL-3.0 and is not distributed here; the two patches under `larp-patch/` are our
modifications to it and carry the same license.

## Credits

- meshemu proxy base: FF7:Rebirth Mesh-Shaderless patch by JamieTheAnything and contributors
- LARP: the layer, the shader emitter, and the console-shader translation
- `LARP_RT_MISS` — every substituted ray query misses, so a card without DXR tier 1.1 accepts the program
  instead of dropping it: ported from cicicitroen's
  [pascal-gtx10](https://github.com/cicicitroen/pascal-gtx10) (GPL-3.0). The water fix is that author's
  design; this project ported it to LARP 1.2.3, added the `LARP_RT_MISS` switch, and took the
  measurements.
- The GS, batching, root-signature work and the measurements: this project
