# 让 Pascal 显卡（GTX 10 系）跑 LARP 的网格着色器模拟

一个可直接替换的 `d3d12.dll`，让没有网格着色器（Mesh Shader）、只有 DXR 1.0 的 Pascal 显卡
（GTX 1060 / 1070 / 1080 / 1080 Ti）通过 [LARP](https://github.com/larpcity/larp) 在 Windows 上
运行一款全部几何体都用网格着色器绘制的当代主机游戏。

在 GTX 1080 Ti 上开发和测量。**状态：实验性。** 游戏能跑，最长一次连续运行 63 分 50 秒
（夜晚 → 飞行 → 白天，0 次设备移除）。12-10/12-11 测到的两类崩溃已由代理的
`attributeAtVertex` 降级关闭；但这一大类（任何需要重心 GS 的网格配对）尚未证明已关闭——见下文。

本仓库**不包含任何游戏数据**。你需要自己的游戏副本，以及可用的 LARP v1.2.3 安装。

## 原理

代理层位于游戏与真正的 `d3d12.dll` 之间，把每个网格着色器绘制翻译成 Pascal 能跑的
compute + vertex shader 工作，然后补上 Pascal 硬件缺少的那一步：

1. **用几何着色器模拟重心坐标。** 没有 SV_Barycentrics 时，LARP 会把 `SV_Barycentrics` 改写成
   `LARPBARY` 输入，并为*顶点着色器*管线加一个几何着色器（GS）。但*网格*模拟管线原本没有 GS，
   于是 `LARPBARY` 始终为 0，使用 `dx.op.attributeAtVertex` 的像素着色器在地址 0 处触发页错误
   （`Error_DMA_PageFault`）。现在代理用 LARP 自己的发射器
   （`larp_shader::emit::barycentrics_emulation_gs`，通过 `tools/larp-bary-gs`）生成该 GS，
   并按 VS/PS 对缓存。无法生成 GS 的配对不会绘制——少画一个比设备被移除好。
2. **批处理。** 逐 draw 的 compute→graphics 切换比工作本身还贵。被暂缓的 draw 各自获得独立的
   scratch 基址（已做重叠检查），每次 flush 只切一次屏障，而不是每个 draw 一次：实测平均
   19.8 draw / flush。
3. **根签名细节。** 重复设置同一个根签名会保留参数；设置新的会清空参数。没有这一步，批处理后的
   draw 读到过期参数，贴图就会坏。

## 要求

| | |
|---|---|
| 显卡 | GTX 1060 6GB 或更好（Pascal）。3-4GB 显存：可能崩溃/爆显存 |
| 驱动 | 在 581.57 上测试——请报告你的版本 |
| Python | PATH 上的 Python 3.6+（`py -3` 或 `python`）。代理要运行 `tools/aav_fix.py` 来降级 `attributeAtVertex`；没有它这些着色器保持原样，已知的首次绘崩溃会复现。装好之后要删掉 `Larp\bin\meshemu\cache\noaav\*.failed`。 |
| 环境 | LARP v1.2.3 完整 Windows 版、已运行 `configure.cmd`、自己的游戏副本 |
| 系统 | Windows 10/11 x64 |

## 安装

> **AMD RDNA 3/4（RX 7000 / 9000）用户请勿使用本包。** 这些显卡原生支持网格着色器与 DXR tier 1.1，
> 本包中的代理与 `LARP_RT_MISS` 只会拖慢画面与性能。请改用 [`docs/SOP-AMD.md`](docs/SOP-AMD.md)
> 与 `launcher/run-amd.ps1`。

简版：先备份 `Larp\bin\larp.exe` 和 `Larp\bin\d3d12.dll`，把本包的 `Larp\` 覆盖到安装目录，
以**管理员**身份设置一次着色器堆：

```
.\larp.exe nv-profile --mb 2048
```

然后在 `Larp\bin` 运行：

```
powershell -NoProfile -ExecutionPolicy Bypass -File .\run-gtx.ps1
```

详细步骤见 [`docs/SOP-BM.md`](docs/SOP-BM.md)（马来语）与
[`docs/TROUBLESHOOTING.md`](docs/TROUBLESHOOTING.md)（英文）。

## 实测性能（GTX 1080 Ti, i7-9700K, 32GB）

| 配置 | fps |
|---|---|
| 仅 LARP，网格着色器未模拟 | 画不出来 |
| 代理，无批处理 | 9.2 |
| 代理 + 批处理 v1 | 5.3（贴图损坏） |
| 代理 + 批处理 v2 | 15.4-16.5 |
| 代理 + 批处理 v2 + 根签名修复（当前发布） | 中位 14.9，车内 24.6 |

模拟约占 GPU 时间的 48%，瓶颈在 CPU。参考预期：1080 Ti 14-15，1080 约 12，1070 约 8-10，
1060 约 5-7（调优后）。

## 已知问题

- **某些 网格+重心 GS 配对首次绘制时崩溃**（`Error_DMA_PageFault`，地址 0，像素着色器，设备被移除），
  通常在进入游戏后 2-16 分钟。崩溃时所有根参数都在，怀疑首次使用时 `UserData` cb0 里的
  `t252` 偏移。本机测到的两类（`ps=37e1433b`，之后 `68c114bb`）已由代理降级
  `attributeAtVertex` 关闭——此后连跑 63 分 50 秒、0 次设备移除。但这一大类**尚未证明已关闭**：
  任何需要重心 GS 却没有的配对仍是候选。遇到请把日志文件夹发来。
- **首次启动很慢**：LARP 要翻译约 90 000 个管线，代理按需转换网格着色器。8 核 CPU 满载
  15-30 分钟属正常，不要强杀。
- **卡顿（重要）**：某些管线第一次出现时会卡 0.3-5 秒。正在修（把构建移到加载阶段）。
- 蒙皮/网格质量是模拟的，不是原生：8058 组 VS/PS 寄存器里有 48 组没有映射。
- **水面与湿表面的颗粒/亮点**（单个亮像素，"fireflies"）。没有硬件光追时反射射线全部落空，反射解析
  结果里留下空洞和探针垃圾。`run-gtx.ps1 -Reflection 2` 会把每个反射像素压到 3x3 邻域的亮度并填补
  空洞（`LARP_AMBIENT_REFLECTION`；默认关闭，因为在本 build 上的 A/B 还没做）。gain 是像素允许达到
  3x3 邻域均值的倍数：**越大越宽松**（保留真实云影，只压极端的点），越小越严格（会把真镜像压糊）。
  先试 2，云影变软就升到 3-4，只有点还在才往下降。
  同样问题出现在哑光表面时，由 `LARP_AMBIENT_MOST` 负责压制。

- **本版本的氛围补光是固定下限（`-Estimate 0`，12-12 起的默认值）。** 它取代的 13 点采样估计在
  `LARP_RT_MISS` 改变光照缓冲区内容之后，会把亮物体复制到暗墙上（墙上的鬼影复制、角色身上的光带）。
  改成固定下限后这些复制消失，背光面保留细节：同一地点，亮度低于 8 的像素从 42.67% 降到 3.79%，
  平均亮度从 59.7 升到 84.4；而本来就正常的水面场景只从 2.15% 变到 1.73%（作为对照）。
  **夜间尚未在此设置下测试**：固定下限在午夜正是此前让飞机和树木发亮、天空变黑的配置。
  `-Estimate 1.2` 可恢复旧行为。
- **此配置尚未做 3 x 60 分钟稳定性测试。** 上面 63 分 50 秒的记录是在氛围默认值改变之前测的。

## 不包含（故意的）

游戏文件、获取途径、由游戏生成的着色器缓存（`meshemu/cache`、任何 `.dxil`）、LARP 二进制。
那些是游戏的数据，不是我们的。也不要把它们上传到本仓库。

## 构建

- `proxy/` — `d3d12.dll` 源码：按你的 MSVC 修改 `build.cmd` 里的 `vcvars64.bat` 路径后运行。
  `clampargs.h` 与 `nullvs.h` 是从 `.hlsl` 预生成的头文件。
- `tools/larp-bary-gs/` — GS 生成器，链接 `larp_shader`，需放在 LARP v1.2.3 工作区内构建
  （`cargo build --release -p larp-bary-gs`）。
- `larp-patch/larp-1.2.3-local.patch` — 我们 `larp.exe` 里带的改动，针对上游 v1.2.3 的 diff。
  `git apply` 后用 `RUSTUP_TOOLCHAIN=1.98.1 cargo build --release -p larp` 构建。
- `larp-patch/larp-1.2.3-rtmiss.patch` — `LARP_RT_MISS` 的移植（`crates/larp-shader` 与
  `crates/larp-gpu/src/shader_replace.rs`），单独成文件，因为它会改变翻译缓存键：应用后需要重新翻译
  全部管线一次（约 90 000 条）。

## 许可

GPL-3.0（见 [`LICENSE`](LICENSE)），继承自本代理所 fork 的 FF7:Rebirth Mesh-Shaderless 补丁。
第三方声明见 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) 与 `proxy/dxc-licenses/`。
LARP 为 GPL-3.0，本仓库不分发 LARP；`larp-patch/` 下的两个补丁是我们对它的改动，采用同一许可。

## 致谢

- meshemu 代理基础：FF7:Rebirth Mesh-Shaderless 补丁（JamieTheAnything 与贡献者）
- LARP：层本身、着色器发射器、主机着色器翻译
- `LARP_RT_MISS` —— 让被替换的每条光线查询都 miss，使不支持 DXR tier 1.1 的显卡也能接受该程序：
  移植自 cicicitroen 的 [pascal-gtx10](https://github.com/cicicitroen/pascal-gtx10)（GPL-3.0）。
  水面修复是原作者的设计；本项目将其移植到 LARP 1.2.3，加入 `LARP_RT_MISS` 开关并完成测量。
- GS、批处理、根签名修复与全部测量：本项目
