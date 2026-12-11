# Troubleshooting

## First launch looks frozen
LARP translates ~90 000 pipelines on first run and the proxy converts mesh shaders as they
appear. 15-30 minutes of 100 % CPU is normal on an 8-core. Killing it leaves a partial cache and
the next launch pays again. Launch a second time only after the world is visible.

## Shader heap / early device removal
Run once, as Administrator, from `Larp\bin`:

```
.\larp.exe nv-profile --mb 2048
```

It must print `shader heap 2048 MiB`. If it prints `default 512 MiB` the profile did not apply —
that alone causes `0x887A0005` device-lost crashes. On an 8 GB card, if you see out-of-memory or
texture thrash, try `--mb 1024` or `--mb 1536`.

## Crash
The launcher prints `send folder: ...\Larp\logs\gtx-<time>`. Zip that folder and send it with:

- GPU model and driver version (e.g. `581.57`)
- how long you played and what was on screen
- whether it was the first time that model/area appeared

Known crash: first draw of some mesh+bary-GS pairs, `Error_DMA_PageFault`, address 0. The two families
measured on 12-10/12-11 (`ps=37e1433b`, then `68c114bb`) are closed by the proxy lowering
`attributeAtVertex`, and a 63 min 50 s run afterwards took 0 device removals; the general class is not
proven closed. A log folder is the most useful thing you can give.

## Python missing (a crash that looks unfixable)
The proxy lowers `attributeAtVertex` by running `tools\aav_fix.py`, so it needs a Python 3.6+ it can start
(`py -3`, then `python`; the script uses f-strings). Two different lines, two different problems, both in
`Larp\bin\meshemu\meshemu.log` (not `Larp\bin\convert.log`, and not `Larp\cache`):

- `aav: could not start py -3 (2)` / `aav: could not start python (2)` — no usable interpreter: the process
  was never created, so nothing was even attempted.
- `aav: FAILED <id> via <interpreter>` — the interpreter ran but the rewrite did not produce a container;
  its own output is appended to `Larp\bin\meshemu\convert.log`.

Either way the shader keeps its original container, the first-draw fault comes back, and the proxy leaves
`Larp\bin\meshemu\cache\noaav\<id>.failed` so it never retries it. Install Python 3.6+, delete those
`.failed` files, and run again — the launcher now warns about this before launch and counts any markers
it finds.

## Ex-mining card?
A large share of GTX 1070/1080/1080 Ti in the wild are ex-mining units. Before reporting a crash,
separate the card from the proxy:

- run a VRAM test (`memtest_vulkan`, or OCCT's VRAM test) for 10 minutes. Errors there are the
  card, not this proxy — no amount of layer work fixes bad memory.
- mining BIOS: undervolt/clock tables survive a driver reinstall. Set the card back to stock
  (reflash the stock BIOS, or at least remove the undervolt) before testing.
- watch the hotspot/memory temperature under load; worn pads on a 24/7 card throttle or crash in
  ways that look like a driver fault.
- the proxy's own known crash reports `Error_DMA_PageFault` with **address 0** in a fragment
  shader and a `landing at the removal` line naming pipelines. A random `0x887A0005` with no such
  line, or artifacts/black screen before any crash, points at the card or driver instead.

## Too slow
- close browsers/renderers/OBS during the run — this path is CPU-bound
- `-Level 2` lowers the ambient fill cost a little
- do not lower resolution: frame time barely moves (measured 92.4 -> 82.5 ms for 720p-class)

## Things that are not bugs
- textures loading late in the first minutes: streaming budget is the title's own (Series S)
- cutscene frames look normal while interiors are dark: the cutscene path does not consume the
  light buffer, so it proves nothing about the ambient stand-in
- HUD/fonts slightly soft: upscaler scale, unrelated to mesh emulation
