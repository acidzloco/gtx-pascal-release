# Release state — v4, 2026-12-13

| file | sha256 (first 8) | what it is |
|---|---|---|
| `Larp\bin\larp.exe` | CF207CD6 | LARP v1.2.3 + `local` + `rtmiss` + `v4` patches (built and tested as `larp-stable-m4.exe`, then renamed: the NVIDIA shader-heap profile matches the file name `larp.exe`) |
| `Larp\bin\d3d12.dll` | 7BBB1941 | proxy, unchanged since v2 |
| `launcher/run-gtx.ps1` | 132C38C4 | launcher: `-Global 4` default, `-Floor`, `-Dred` and `-Aftermath` set after the env clear (they were wiped before), `-Vise` opt-in |

Preset changes from v3: `LARP_AMBIENT_GLOBAL = 4` (ambient mode 4: floor = min(level, 4 x the frame's mean
radiance over a 16x16 grid, taps capped), `LARP_AMBIENT_ESTIMATE_FLOOR = 0.008` (`-Floor`), gamma 15 in
`settings.ini` (no env var; F10 -> Picture). DRED stays off: measured 22.5 -> 5.5 fps median with it on.

Measured on the GTX 1080 Ti (run 2026-12-13 19:19, `-Global 4`, gamma 15): 36 min, 0 device removals,
0 errors other than the known `larp_gpu::regions` notes. Frame rate from the log's per-second lines (423
samples): 15-20 fps in scenes (in-game only: p25 14.2, median 16.4, p75 20.0); all samples median 17.7, of which
23% are the 30 fps menu cap.

Night prologue, recorded clip, 96 frames at 1 per 5 s, crop 1658x830+24,52 (the cutscene letterbox removed),
luma percentiles per frame, median over frames: p10 19 / p50 33 / p95 141. One frame of 96 has p10 > 150: the
game's own white dissolve into the "nine months ago" flashback. The same cutscene on mode 0 (constant floor),
earlier the same day: a continuous run of white frames (p10 > 200).

Not yet proven: a 60 min run on this exact build, and that the sampler guard closes Xid 13 (it did not fire
in 28 min, so this run is no evidence either way).

---

# SUPERSEDED — v2 release state (2026-12-11), kept for history

Everything below describes v2 and no longer matches the shipped files: the hashes, the preset
(`ESTIMATE = 1.2`, no `GLOBAL`, no `RT_MISS`), the 13-tap estimate and its open items. v4 is above.

## Release state — v2, 2026-12-11

What is in the package, and where each number came from. Every sha below was read off the disk this
session, not quoted from a chat.

| file | sha256 (first 8) | what it is |
|---|---|---|
| `Larp\bin\d3d12.dll` | 7BBB1941 | proxy: bary GS, batching, RS fix, PSO blob cache, compute-bind dedupe, hitch meter, `attributeAtVertex` lowered |
| `Larp\bin\larp.exe` | 58A62372 | LARP v1.2.3 + `larp-patch/larp-1.2.3-local.patch`: ambient estimate, upper clamp, reflection clamp |
| `Larp\bin\run-gtx.ps1` | F0664342 | launcher: the shipped preset (below), batch on, logs to `Larp\logs\gtx-<time>` |
| `Larp\bin\meshemu\tools\larp-bary-gs.exe` | CE020057 | GS builder (LARP emitter) |
| `Larp\bin\meshemu\tools\meshemu-conv.exe` | 1144C6DF | mesh→CS/VS converter |

## The preset

```
LARP_AMBIENT = 4.0            LARP_AMBIENT_REACH = 0.85
LARP_AMBIENT_ESTIMATE = 1.2   LARP_AMBIENT_ESTIMATE_FLOOR = 0.008
LARP_AMBIENT_MOST = 2.5       LARP_FRAME_RATE = 30        LARP_AUDIO_LOCK = 1
MESHEMU_BATCH = 1             LARP_SUBRENDER_WORKERS = 6  output 1920x1080
LARP_SKIP_PIPELINES = f22a76fcb967ee59,b58eb3ca6ee46427,f607780aa8e502d0
```

The three skipped shaders are indirect-lighting programs that walk ray-tracing structures nothing builds
on this card, so they read freed memory: indoors that shows as white grain on floors, parquet and clothing.
Dropping their pipelines costs no measurable fps (measured on a GTX 1080 build of the same title). Ported
from the GTX10 pack's preset; **the A/B on this build is still pending** — if indoors loses an indirect
term, take the line out and report it.

One profile covers sunrise, midday, dusk and midnight: the light floor follows the frame's own radiance
instead of a single number, so the title's own auto-exposure is not pushed into crushing the sky. The gain
ships at **1.2**, and the ceiling is not 1.0 — deVIant's own default is 0.6, and at 3.0 the lifted ground
fed the radiance that set the next frame's floor, the floor climbed to its ceiling, and the sky went black
at dawn. 1.2 measured clean at all four times of day; the guard against a runaway is the measured value,
not the number being under 1.

`MOST` is what removed the glitter. The title's probe resolve leaves, indoors and at night, blocks of what
its probes' memory held; the stand-in used to return early for any pixel already at or above the floor, so
every one of those passed through untouched and read as gold dust on a matte surface. Clamping the top
(`c *= fl * MOST / luma`) removed it at all three times of day.

**1080p is not native rendering.** With `upscaler = off` the title draws at two thirds of the output size:
at 1920x1080 the light chain's views measure 1280x720. That is why full HD costs almost nothing here — the
UI is sharper, the 3D scene is still ~720p. Native needs an upscaler at mode `native` and costs a large
share of the fps.

## Numbers (GTX 1080 Ti, 1280x720 internal, measured in game)

| scene | fps |
|---|---|
| on foot, in town | 13–18 |
| beach / car | 20–25 |
| flying, 434–1,050 ft | 25–35 |
| diving, deep dive | 18–22 |

Stability: one run of **3,830 s (63 min 50 s)** covered night → flight → day, 527–1,050 ft, most of the map,
NPCs and police chaos, with **0 device removals and 0 pipeline waits**; 12 hitches total, all during loading
(longest 2,281 ms). The crash families from 12-10/12-11 (a first draw on `ps=37e1433b`, then `68c114bb`) are
closed by the proxy lowering `attributeAtVertex` — see `docs/TROUBLESHOOTING.md`.

## Open at this release

- The ambient pass's own GPU cost in ms is not measured (a `-Level 0` A/B at a fixed spot would settle it).
  It matters for 1060/1070, not for the 1080 Ti numbers above.
- The preset was measured on a 1080 Ti only. It should hold on a 1070; that is unverified.
- `tools/aav_ids.txt` holds 45 digests of the title's own shader containers. They are digests, not code, but
  the list is also the trigger: a shader whose id is not in it is never lowered (it keeps its original
  container). A public release should decide from the barycentrics flag, or by the mesh-pair rule
  (`pascal-gtx10`'s converter lowers every PS paired with a mesh shader), and ship no digests at all.
- The 63 min 50 s run closes the two crash families it exercised, not the class: a mesh pair that needs a
  barycentric GS and gets none is still a candidate, and `tools/aav_ids.txt` only lists the ones seen so far
  (a pair outside the list keeps its original shader and can fault on its first draw).
- The reflection clamp (`crates/larp-gpu/src/reflection.rs`) is compiled into this binary but the launcher
  leaves it off (`LARP_AMBIENT_REFLECTION` unset). The water-speckle A/B on this build is **not done**: the
  first run to spend is one spot of open water, same time of day, off against `-Reflection 2`.
- Deep interior shadows in daylight are still dark. A 13-tap local mean cannot reach light far outside its
  window; that needs a real gather, which is not in this release.
