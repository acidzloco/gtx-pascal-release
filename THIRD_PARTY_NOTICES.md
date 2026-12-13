# Third-party notices

This project is licensed under the GNU General Public License v3.0 (see [LICENSE](LICENSE)).

**Additional permission under GNU GPL version 3 section 7:** If you modify this Program, or any covered
work, by linking or combining it with the DirectX Shader Compiler (`dxc.exe`, `dxcompiler.dll`,
`dxil.dll`), or a modified version of it, containing parts covered by the terms of its license, the
licensors of this Program grant you additional permission to convey the resulting work.

## DirectX Shader Compiler (Microsoft)

The release package includes `dxcompiler.dll` (x64), unmodified, from the official
[DirectX Shader Compiler](https://github.com/microsoft/DirectXShaderCompiler) release
[v1.8.2502](https://github.com/microsoft/DirectXShaderCompiler/releases/tag/v1.8.2502)
(`dxc_2025_02_20.zip`), in `meshemu\tools`. The DirectX Shader Compiler is open source, built from LLVM and
Clang: it is licensed under the University of Illinois/NCSA Open Source License (`LICENSE-LLVM.txt`) and
the MIT License (`LICENSE-MIT.txt`). Those files and the release's `LICENSE-MS.txt` are included unmodified
in `meshemu\tools\dxc-licenses`. The package does not include `dxil.dll`, Microsoft's separately licensed
validator: since v1.8.2502, `dxcompiler.dll` signs shaders itself, and the result is byte-identical.

`build.ps1` downloads that official release from GitHub (and `dxc.exe` and `dxil.dll` for building and
testing, which are not redistributed). `meshemu-conv.exe` (`conv/src/dxc.rs`) and
`converter/dxasm.cpp`, both part of this project, load `dxcompiler.dll` (and `dxil.dll` if present) at run
time through their public `DxcCreateInstance` interface; `dxasm.cpp` includes `dxcapi.h` from the Windows
SDK.

## Rust crates (meshemu-conv.exe)

`meshemu-conv.exe` statically links the Rust crates `lz4_flex`, `regex`, `regex-automata`, `regex-syntax`,
`aho-corasick` and `memchr`, each used under the MIT License. Their copyright and license notices are in
[conv/THIRD_PARTY_LICENSES.txt](conv/THIRD_PARTY_LICENSES.txt), included in the release package as
`meshemu\tools\meshemu-conv-licenses.txt`.

## DirectMesh (lonewolf0622)

Splitting a mesh draw that overflows the working buffer into an ordered series of draws, rather than
dropping the overflow, follows the overflow handling of the index route in
[DirectMesh](https://github.com/lonewolf0622/Mesh-Shaders-for-Rdna-1-), lonewolf0622's mesh shader
support for AMD BC-250 / RDNA 1 in Mesa's RADV driver (MIT license), used with the author's permission.
Only the idea was used; no code from that project is included.

## Windows SDK / Direct3D 12

The proxy is built against the Windows SDK headers and forwards to the system `d3d12.dll`.

## meshemu (upstream proxy) and the two compiled headers

`proxy/nullvs.h` holds 2,668 bytes of the upstream meshemu proxy's placeholder vertex shader, cut from its
`d3d12.dll` (the same block `tools/extract-nullvs.py` rebuilds from a copy you own). `proxy/clampargs.h` is
our own `clampargs.hlsl` compiled with dxc; `tools/mkheader.py` regenerates it. Both are compiled bytecode
rather than source, which is why they are listed here rather than under GPL-3.0-or-later with the rest.

`tools/aav_ids.txt` lists digests of the title's own shader containers (used to decide which pixel shaders
carry `dx.op.attributeAtVertex`). They are digests, not code or assets. The proxy tries a shader anyway when
its id is not listed, and a later release should read the barycentrics flag instead and ship no digests.

## LARP (larpcity/larp)

The modifications in `larp-patch/` are changes to [LARP](https://github.com/larpcity/larp), licensed
under GPL-3.0. They are published as source diffs against its v1.2.3 release, so the complete
corresponding source of a patched build is upstream v1.2.3 plus these patches. No LARP binary and no
game data are distributed here.

`larp-patch/` 下的改动是对 [LARP](https://github.com/larpcity/larp)（GPL-3.0）的修改，以针对 v1.2.3
的源码 diff 形式发布；因此打过补丁的构建所对应的完整源码 = 上游 v1.2.3 + 这些补丁。

## pascal-gtx10 (cicicitroen)

`LARP_RT_MISS` — making every substituted ray-query site miss so a card without DXR tier 1.1 accepts the
program — is ported from [cicicitroen/pascal-gtx10](https://github.com/cicicitroen/pascal-gtx10), which is
GPL-3.0. The idea and the translator change are that author's; the port here re-applies it to LARP 1.2.3,
adds the switch to `SWITCHES`, and passes query-carrying replacements over under it.

`LARP_RT_MISS`（让被替换的光线查询点一律 miss，使不支持 DXR tier 1.1 的显卡也能接受该程序）移植自
[cicicitroen/pascal-gtx10](https://github.com/cicicitroen/pascal-gtx10)（GPL-3.0）。

v4 also copies cicicitroen's phone-screen fix as-is: the three `Code` entries for program
`909d7b7af414d9e0` in `crates/larp-shader/src/emit/by_hash/code.rs` (GPL-3.0).

v4 还原样复制了 cicicitroen 的手机屏幕修复：`crates/larp-shader/src/emit/by_hash/code.rs` 中程序
`909d7b7af414d9e0` 的三条 `Code` 条目（GPL-3.0）。

## ReVIctory (staticman256), via LARP 1.2.6rc1

The guard that gives a null view instead of `CreateSampler` when a sampler record sits in a view heap
(`sampler_in_views` in `crates/larp-gpu/src/descriptor/host.rs`) is ported from LARP 1.2.6rc1, which took it
from ReVIctory commit c8e29fa by staticman256 (2026-12-03). GPL-3.0, like LARP.

当采样器记录位于视图堆中时写入空视图、而不调用 `CreateSampler` 的保护（`crates/larp-gpu/src/descriptor/host.rs`
中的 `sampler_in_views`）移植自 LARP 1.2.6rc1，后者取自 staticman256 的 ReVIctory 提交 c8e29fa（2026-12-03）。
与 LARP 相同，GPL-3.0。
