# Release state — v2, 2026-12-11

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
```

One profile covers sunrise, midday, dusk and midnight: the light floor follows the frame's own radiance
instead of a single number, so the title's own auto-exposure is not pushed into crushing the sky. The
estimate's multiplier must stay below 1 (deVIant's own default is 0.6): at 3.0 the lifted ground fed the
radiance that set the next frame's floor, the floor climbed to its ceiling, and the sky went black at dawn.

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
- `tools/aav_ids.txt` holds 45 digests of the title's own shader containers. They are digests, not code, and
  the proxy falls back to trying a shader anyway when its id is not listed — but a public release should read
  the barycentrics flag instead and ship no digests at all.
- Deep interior shadows in daylight are still dark. A 13-tap local mean cannot reach light far outside its
  window; that needs a real gather, which is not in this release.
