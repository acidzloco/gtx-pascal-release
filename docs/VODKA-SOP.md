# PascalVODKA v0.8.2 — quick SOP on GTX 10-series (Pascal)

Tested 2026-12-14 on GTX 1080 Ti (same rig as gtx-pascal-release v4.1). Companion to
[VODKA-SETTINGS.md](VODKA-SETTINGS.md) (full preset values + measurements).

## 1. First launch (must do)

1. Extract `vodka-win64.zip`, run `Run-Pascal.cmd` once with the game folder:
   `Run-Pascal.cmd "E:\games\Grand Theft Auto VI\game"` (or `scripts\import-game.ps1`).
2. **Let the first-run mesh conversion finish.** `meshemu-conv.exe` runs in batches
   (up to ~10 min each) and fills `meshemu\cache\` (~20k files). Do not judge missing
   clothes during this phase — `ExecuteIndirect(DispatchMesh) skipped (null pipeline)`
   in `meshemu.log` is the converter catching up, not a bug in the game.
   After the cache is complete, restart `Run-Pascal.cmd`; later launches skip this.
   Optional: `Install.cmd` -> "Precompile pipelines now?" to do it before playing.

## 2. Apply our BC1/BC3 fix (fixes "blocky/rainbow people" at intro/ending)

Copy these two files from gtx-pascal-release v4.1 (`Larp\bin\shader-replace\`) into
`<vodka folder>\shader-replace\` and restart Vodka:

- `4e296b1885c37b29.compute.dxil` (SHA-256 `9fc99a726a22a01f...`) — CS_CompressBC1Mip0
- `95988cc1e16f1d89.compute.dxil` (SHA-256 `90f0195b0e94c3bc...`) — CS_CompressBC3Mip0

Check `vodka.exe` output for `shader replaced hash="4e296b1885c37b29"` and
`"95988cc1e16f1d89"`. (Vodka has no replacements for these; Pascal refuses the originals
with 0x8007000E, so runtime-compressed skin/tattoo/clothing textures read as garbage.)

## 3. Runtime settings

- Launcher preset: see `VODKA-SETTINGS.md` (FSR 0.9, MVFG 4x, `LARP_SKIP_SHADOW_MESH=far`,
  `LARP_SKIP_PIPELINES=f22a76fcb967ee59,b58eb3ca6ee46427,f607780aa8e502d0`).
- Ambient live (`ambient-live.txt`, hot-reloads while playing): `ambient=6 neutral=2 chroma=1
  raymiss=1 specular=0.55,0.35 replaced=0 self=0.8 hue=1.6 calm=0.9 knee=0 evsoft=1 most=12
  night=0.05` (shipped `specular=0.4`; the `,0.35` sky share lifts car paint reflections).

## 4. Known issues & workarounds

- **Glowing eyes / glass:** with `raymiss=1` (shipped) the reflections' miss program runs
  on opaque/transparent surfaces and missed rays still take sky light. `vodka.exe` does
  carry a switch in `ambient-live.txt`: `raymiss=0` leaves that miss program out, and
  `replaced=1` lets the ambient specular stand-in replace it (not A/B tested yet; hot-reloads).
  No rebuild needed — `strings vodka.exe` states it: "reflections' miss program left out for
  opaque and transparent surfaces (raymiss=1 in LARP_AMBIENT_LIVE runs it)".
- **Save folder:** `%LOCALAPPDATA%\larp\data\7952987A\saves\0009000000000001\...`.
  Vodka saves use `Player~...\v6` + `SARC...\/v2` (with `blobs`); LARP 1.2.3 saves use
  `v153` / `v700`. Back up before copying saves between packs — they are not interchangeable.
- **Stutter:** `LARP_HITCH_MS=70` logs many 70–103 ms hitches; CPU prep ~25–30 ms/frame at
  14–17 fps. Our v4.1 prep is ~7.8 ms. Worth profiling `dlssfg`, `thin_wait`, `heapfeed`.

## 5. Suggestions for the car / vehicle look (reported by user)

User feedback: cars in Vodka look worse than gtx-pascal-release v4.1. In daytime/night
captures the black car paint collapses into a flat silhouette with almost no clearcoat/sky
reflections, rims/bed textures are muddy, glass has noisy streaks at bright day, and the
coupe's cab/windshield read as odd geometry.

Suggested fixes to try (most are already in our v4.1 patches, GPL-3.0 — port them):

1. **Port `LARP_SKY_MISS_SKIP` (-SkyMiss).** Missing ray-miss on opaque/transparent surfaces
   leaves reflection/probe buffers with uninitialised data; at bright day this shows up as
   noisy streaks on glass and dead reflections on car paint. Our patch leaves the miss
   program out for opaque/transparent but keeps water's own.
2. **Port the reflection clamp/fill (`-Reflection 2`, `reflection.rs`).** 3x3 firefly clamp
   + hole fill on indirect dispatches; raise `SLOTS` 8 -> 64 before shipping (we still carry
   that as a v4.2 task). Helps car glass/mirror fireflies.
3. **Don't crush blacks with the ambient preset.** `ambient=6 + chroma=1 + calm=0.9 +
   night=0.05` lifts environment but the tone curve clips dark bodywork. Try `evsoft=1`
   with lower `most`/`ambient` (e.g. ambient 4.5–5, neutral 1–2) or raise `specular` a
   little (0.45–0.5) so car clearcoat picks up probe light; keep `self <= 0.8` to avoid
   feedback tint. Compare in daylight, not just night.
4. **Re-check car material shaders after BC fix.** Vehicle paint/livery textures are also
   runtime-compressed in some paths; confirm no `CS_CompressBC*` refusals remain and that
   decals/liveries resolve after the two BC files are installed.
5. **Check screen-space reflection layers.** Our log has `sky miss` dispatches split by
   layer (0/2); ensure the reflection resolve is not reading a skipped miss buffer in
   daylight (test night vs day with the same preset).
