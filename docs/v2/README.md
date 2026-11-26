# Voxel Engine v2 实现文档总览（M5–M9）

在 v1（M0–M4：现代 Vulkan 1.3 渲染、Quadral 材质包、`FastNoiseLite` 地形、10 线程流式加载、视锥剔除与 Greedy Meshing）稳定交付的基础上，v2 聚焦于**真实可交互体验、GPU 驱动级渲染管线升级、原生持久化存档**以及**面向多体素游戏可扩展的 Minecraft 1.20.1 存档互通能力**。

## v2 核心目标

1. **方块体系扩容与世界高度对齐（M5）**：世界垂直范围扩展至 `y ∈ [-64, 319]`（对齐 MC 1.18+ 主世界 384 格高度），方块库扩容至 **64+ 种**（含深板岩/矿石/6 种木材与树叶/玻璃/熔岩/建筑方块/十字花草植被），并建立基于 `namespaced_id` 的双向注册表。
2. **方块破坏 / 放置与 3D DDA 射线拾取（M5）**：精准体素射线步进、立方体线框选中盒、准星与 ImGui 快捷栏、Copy-on-Write 零竞态体素修改及 0 帧延迟邻块网格重建。
3. **GPU Indirect Draw + Compute 视锥剔除（M6）**：基于 `VmaVirtualBlock` 的统一 Mega Vertex Buffer、GPU 元数据 SSBO、`cull_chunks.comp` 视锥剔除与 `vkCmdDrawIndexedIndirectCount`，将整屏区块 Draw Calls 从数百次压降至固定 **2 次**（Opaque + Water）。
4. **可扩展多游戏存档架构与原生 `.vxr` 区域持久化（M7）**：定义引擎无关的 `IVoxelWorldCodec` 插件接口（为未来导入/导出 Luanti/Minetest、MagicaVoxel `.vox`、Litematica 等预留），实现高压缩增量脏区块区域存档与异步磁盘 I/O。
5. **Minecraft 1.20.1 Anvil 存档导入与导出（M8–M9）**：纯 C++20 NBT 编解码器 + 基于现有 `miniz` 的 `.mca` / `level.dat` 读写，直接对接本机 `C:\VD\Software\PCL\.minecraft\versions\1.20.1-Fabric 0.19.5\saves`（支持中文世界目录名、独立导出与非破坏性补丁回写）。

## v2 文档目录

| 文档 | 对应里程碑 | 内容概要 |
| :--- | :-: | :--- |
| [01-blocks-and-raycast.md](01-blocks-and-raycast.md) | M5 | `y ∈ [-64, 319]` 高度对齐、64+ 方块与 `CrossQuad` 形态、已核验 Quadral 贴图表、3D DDA 射线拾取、CoW 零延迟重建、选中框与快捷栏 |
| [02-indirect-draw-and-gpu-culling.md](02-indirect-draw-and-gpu-culling.md) | M6 | `VmaVirtualBlock` Mega-Buffer、48B `ChunkGpuMeta` SSBO、`cull_chunks.comp`、Sync2 屏障、`gl_BaseInstance` 与 `vkCmdDrawIndexedIndirectCount` |
| [03-persistence-and-codec-architecture.md](03-persistence-and-codec-architecture.md) | M7 | `IVoxelWorldCodec` 多体素游戏编解码抽象、原生 `.vxr` 区域文件二进制格式、Palette+BitPack+miniz 压缩、增量脏保存与异步 I/O |
| [04-minecraft-anvil-import-export.md](04-minecraft-anvil-import-export.md) | M8–M9 | 纯 C++20 NBT 编解码规范、Anvil `.mca` 与 `16³×8 = 32³` 映射、MC 1.16+ 非跨 64-bit 位打包、双向方块映射、独立导出与非破坏性回写 |
| [05-roadmap-m5-to-m9.md](05-roadmap-m5-to-m9.md) | M5–M9 | 分阶段开发步骤、新增/改造文件清单、自动化冒烟与真机验收标准、关键避坑清单 |

## 依赖增量说明

v2 **无需新增任何重型第三方库**：
- 压缩/解压（`.vxr`、MC `.mca` zlib、`level.dat` gzip）：直接复用已安装的 **`miniz`**；
- Mega-Buffer 显存子分配：直接复用 **`VMA 3.3.0`** 内置的 `VmaVirtualBlock`；
- NBT / Anvil / `.vxr` 编解码：纯 C++20 实现，代码可控、编译零额外开销。
