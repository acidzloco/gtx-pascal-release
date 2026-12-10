# Release state — 2026-12-10

What is in the tester package, and where each number came from. Every sha below was checked on
disk, not quoted from a chat.

| file | sha256 (first 8) | what it is |
|---|---|---|
| `Larp\bin\d3d12.dll` | 2598B9AF | proxy: bary GS + batching v2 + RS fix + `MESHEMU_NEXT_D3D12` chain |
| `Larp\bin\larp.exe` | 0FE362BC | LARP v1.2.3 + `larp-patch/larp-1.2.3-local.patch` |
| `Larp\bin\run-gtx.ps1` | 2602EB9B | launcher: Series S, `-skipToIIS`, batch on, logs to `Larp\logs\gtx-<time>` |
| `Larp\bin\meshemu\tools\larp-bary-gs.exe` | CE020057 | GS builder (LARP emitter) |
| `Larp\bin\meshemu\tools\meshemu-conv.exe` | 1144C6DF | mesh→CS/VS converter |

Proxy source in `proxy/` corresponds to the `best-batch2` state (meshemu commit 4056283); the
working branch also carries shared root-argument snapshots and an opt-in async build, which are
**not** in the shipped DLL and not measured in game.

Perf numbers in the README are the median/min of run logs kept outside this repository
(`perf-a-base` ... `perf-s-watch`), fps lines counted from `run-constant.log.err`.

Open bug at this release: first draw of some mesh+bary-GS pairs (`ps=37e1433b...` observed),
`Error_DMA_PageFault`, address 0, every root argument present. Suspect `t252` from `UserData`
cb0. Not fixed as of this state.
