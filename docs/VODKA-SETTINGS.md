# PascalVODKA v0.8.2 — settings recorded for reference

Tested on the same rig as this project: **GTX 1080 Ti**, 2026-12-14, against
[CheatoOfficial/pascalvodka](https://github.com/CheatoOfficial/pascalvodka) `vodka-win64.zip`
(SHA-256 `51e7ce87946d894fd0f120ca51438eff6846d297e9e594513f76dfb6e002a261`).
Recorded so GTX 10-series owners can follow the preset that scored **9/10** in our
side-by-side test (bright, vivid picture, ~16.8 fps in-world vs 12.9 fps for our v4.1 run).

Vodka ([CheatoOfficial/pascalvodka](https://github.com/CheatoOfficial/pascalvodka), GPL-3.0, Pascal base
[cicicitroen/pascal-gtx10](https://github.com/cicicitroen/pascal-gtx10)) is a separate project.
The values below come
from its own `Run-Pascal.cmd` and `ambient-live.txt`; they are not a claim that every
variable exists in this project's LARP 1.2.3 layer.

## Launcher environment (`Run-Pascal.cmd`)

```bat
rem --- picture ---
set "LARP_UPSCALER=fsr"
set "LARP_UPSCALER_SCALE=0.9"        rem 1728x976 internal -> 1920x1080 output
set "LARP_SHARPENING=0.5"
set "LARP_TEXTURE_DETAIL=0"
set "LARP_FRAME_GENERATOR=mvfg"
set "LARP_FRAME_GENERATION=4x"
set "LARP_FG_HUDLESS=1"
set "LARP_FG_TURN_RESET=8"
set "LARP_SKIP_SHADOW_MESH=far"      rem drops 2403-4507 far-cascade mesh draws/frame
set "LARP_FRAME_RATE=60"
set "LARP_REFLEX=boost"
set "LARP_DISPLAY_MODE=windowed"
set "LARP_PROMPTS=xbox"
set "LARP_FIRST_PERSON=0"

rem --- light ---
set "LARP_AMBIENT=0.8"
set "LARP_AMBIENT_ASIDE=1"
set "LARP_AMBIENT_LIVE=%~dp0ambient-live.txt"

rem --- no ray-tracing hardware ---
set "LARP_SKIP_PIPELINES=f22a76fcb967ee59,b58eb3ca6ee46427,f607780aa8e502d0"

rem --- intro / diagnostics ---
set "LARP_SKIP_INTRO=1"
set "LARP_HITCH_MS=70"

rem launch
vodka.exe run game_scarlett_master.exe --execute --console series-s
```

## Ambient live preset (`ambient-live.txt`)

```
ambient=6
neutral=2
chroma=1
raymiss=1
specular=0.55,0.35
replaced=0
self=0.8
hue=1.6
calm=0.9
knee=0
evsoft=1
most=12
night=0.05
```

Shipped values had `specular=0.4` (`share=0.4, sky=0.0`); `specular=<share>,<sky>`
with `sky=0.35` raises the layered reflection estimate on paint/glass (GTX 1080 Ti,
user reported cars flat/crushed before this). The file is **watched and hot-reloaded**
(`updated live` in the log; no restart). `skip=<hashes>` is also accepted in this
file. `raymiss=0` leaves the reflections' miss program out for opaque/transparent
surfaces (the built-in equivalent of our `LARP_SKY_MISS_SKIP`; `raymiss=1` runs it),
and `replaced=1` lets the stand-in replace that miss program — not A/B tested yet.

This preset is why Vodka looks brighter and more saturated than our v4.1 preset
(`ambient=4, neutral/chroma/raymiss/specular/replaced=0, self=0.7, hue=1.6, calm=0.05, knee=0, most=2.5, night=0.1`).
If you port a higher `ambient`/`self` to another layer, watch for ghosting at low fps
(`calm=0.9` is very slow temporal smoothing) and the pink/violet feedback tint that
`self` > 0.8 + `hue` can produce.

## Measured on the GTX 1080 Ti (Vodka v0.8.2, 2026-12-14)

| Metric | Vodka v0.8.2 | gtx-pascal-release v4.1 |
|---|---|---|
| fps in-world | 16.8 fps (12-13 fps on the porch with RTSS overlay) | median 12.9 fps |
| Render | 1728x976 -> 1920x1080 (FSR 0.9) | 1920x1080, -Reflection 2 |
| RAM (`vodka.exe` / `larp.exe`) | 10.6-12.0 GB | ~9.7 GB |
| CPU prep in log | ~25-30 ms/frame (p95 57 ms) | median 7.8 ms |
| Hitches | 70-103 ms frequent (`LARP_HITCH_MS=70`) | none logged below threshold |
| Pipeline refused | 0 | 0 (2 BC shaders replaced) |
| Missing geometry | clothes (occasional) | none observed |

### Known issues in Vodka v0.8.2 on Pascal

- **Missing clothes / geometry:** `meshemu.log` shows `ExecuteIndirect(DispatchMesh) skipped (null pipeline)`,
  ~1.9 million draws while `meshemu-conv.exe` is still converting mesh pipelines on first run
  (`late builds: ~827 corner / ~826 emulation`, converter batches up to 629 s). After conversion
  completes and the game restarts (cache is kept), the draws stop being dropped.
- **Glowing eyes:** `vodka.exe` has no `LARP_SKY_MISS_SKIP` (`-SkyMiss`); missed reflection rays
  still take sky light on opaque surfaces. This is a code-level flag, not a config file.
- **Blocky/rainbow people at intro/ending:** same Pascal `CS_CompressBC1Mip0` / `CS_CompressBC3Mip0`
  refusal our v4.1 fixed. **Workaround that worked:** copy our two BC replacement files into Vodka's
  `shader-replace\` folder:
  - `4e296b1885c37b29.compute.dxil` (SHA-256 `9fc99a726a22a01f...`)
  - `95988cc1e16f1d89.compute.dxil` (SHA-256 `90f0195b0e94c3bc...`)
  Restart Vodka; its log then prints `shader replaced` for both hashes.

## Saves

Vodka stores saves under `%LOCALAPPDATA%\larp\data\7952987A\saves\0009000000000001\`.
Its container format is different from our LARP 1.2.3 saves:

- Vodka: `Player~...\v6\...` and `SARC0015~.../v2/...` (with `blobs`)
- LARP 1.2.3: `Player~...\v153\...` and `SARC0015~.../v700/...` (older LARP saves are `/v1/`)

Copying LARP saves directly into Vodka does not make them appear in the Load menu.
Back up the folder before experimenting.

## Visual verdict (user, 2026-12-14)

User's final call: **PascalVODKA is the winner.** Each build has what the other lacks
(Vodka: brighter vivid picture, interiors, fps; our v4.1: cleaner paths, BC fix default,
no sky-miss leak) — user awards it to Vodka.

Vodka 9/10: brighter, higher contrast, more saturated, interiors very readable — "cantik".
Our v4.1: more natural/balanced (no clipped highlights, no glowing eyes, no mosaic), but dimmer.

**Cars:** initially the weak spot — black paint crushed into a flat silhouette with almost no
clearcoat/sky reflections (`Screenshot 2026-12-14 212219.png`). Partly addressed by the
`specular=0.55,0.35` live tweak above; environment brightness alone does not make up for
weak vehicle materials.
