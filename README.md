<p align="center">
  <img src="assets/voxblock_icon.png" alt="Voxblock Engine Icon" width="128" height="128" />
</p>

<h1 align="center">Voxblock Engine</h1>

> **名称与协议说明**：项目名暂定为 **Voxblock Engine**，开源协议暂定为 **GNU General Public License v3.0 (GPLv3)**，详见 [LICENSE](LICENSE)。

一个从零开发的现代高性能体素引擎与三维体素编辑器，采用 **C++20 + Vulkan 1.3 + GLSL 460 + Dear ImGui** 构建，支持 **Play 游玩模式**、**Axiom 风格 Edit 建筑/地形编辑模式**、**Minecraft 26.3 同款顺序无关透明（OIT）**，以及 **Minecraft（`.mca` / `.schem` / `.litematic`）**、**Survivalcraft 2.4（`.scworld`）** 与引擎原生 **`.vxr` / `.vxstruct`** 格式的高保真双向互通。

---

## 核心特性

### 1. 现代 Vulkan 1.3 GPU-Driven 渲染管线
- **Vulkan 1.3 核心特性**：Dynamic Rendering、Synchronization2、`vk-bootstrap`、`VulkanMemoryAllocator (VMA)`。
- **GPU Compute 剔除 + Indirect Draw**：统一 `MegaVertexBuffer`（默认自动分配 ~640 MB）与共享静态索引缓冲，通过 `shaders/cull_chunks.comp` 在 GPU 上并行完成视锥剔除与 `vkCmdDrawIndexedIndirectCount` 指令生成（整帧仅 ~8 次 CPU Draw Call）。
- **16 字节子体素顶点与 2D Greedy Meshing**：支持 `1/64` 格定点子体素坐标（含 22.5° 斜插墙火把、楼梯、半砖、灯笼、栏杆等精细几何）与 `1/256` 精细 UV 裁剪/旋转；完整保留满块 2D Greedy 合并与 4 级平滑顶点 AO。
- **Minecraft 26.3 同款 4-Pass Depth-Bin OIT 顺序无关透明**：
  - 紧致对数视角深度范围（`RG32F` / 自动回退 `RG16F`）→ 4×`RGBA16F` MRT 16 深度分桶吸光度累加 → 前方透射率采样与自吸收剔除 → 能量守恒硬件预乘合成；
  - 完整复用 GPU Indirect 无序绘制列表，彻底消除染色玻璃、染色玻璃板、冰、史莱姆块与水面叠加时的帧闪烁、遮挡错乱与玻璃板内部接缝；支持 **`F3 + X`** 实时对比开关。

### 2. BlockState 体系与 533 种材质家族方块
- **零额外区块内存的扁平化状态注册表**：沿用 `uint16_t BlockId`（`64 KB / 32³ Chunk`）扁平承载 **534 种基础方块 / 1,378 个方块状态**（原木/柱体 3 轴、站立与四向墙插火把、上下/双半砖、正倒楼梯、栅栏门、活板门、立/吊灯笼、3 轴锁链、4 向梯子等）。
- **材质家族数据化生成**：内置 11 大木系/菌柄家族、28+ 石材/深板岩/凝灰岩/铜/砂岩/石英/海晶石/黑石/下界砖家族、16 色羊毛/地毯/混凝土/陶瓦/染色玻璃/染色玻璃板，以及金属矿物与照明装饰件。
- **统一盒元模型引擎（`BlockModel`）**：单一几何真源同时驱动主世界网格、全息 Ghost 预览、Play 模式右手 3D 手持物品与 `2048×2048`（`1,024` 槽）`IconAtlas` 烘焙；网格期自动计算楼梯内外转角与栅栏/石墙/玻璃板/铁栏杆动态邻居连接。

### 3. 双模式交互：Play 游玩 + Axiom 风格 Edit 编辑器
- **Play 模式**：Creative 风格物理碰撞、重力、跳跃、双击空格飞行、水体浮力、梯子攀爬、子体素命中框（DDA）与 **0.6m 自动平滑跨步上楼梯**；右键交互开关活板门/栅栏门；按视线与贴面自动判定放置状态；9 分类 + 中英文关键词检索创造背包（`E`）。
- **Edit 模式**：
  - **选区与变换**：Box / Magic Select、3D 交互拖拽 Gizmo、Fill / Replace / Walls / Hollow / Outline、Copy / Cut / Paste / Move / Stack / Rotate / Mirror、Vulkan 半透明全息 Ghost 预览。
  - **建形与地形笔刷**：Shape 几何体、Spline 样条道路与桥梁、Extrude 挤出、3D Sculpt / Smooth / Flatten / Paint / Sphere、Rock / Erode / Weld / Clutter 生态散布。
  - **全局控制**：Global Block Mask、多方块加权/3D 噪声/坡度调色板、全局镜像与 4× 旋转对称（同步翻转方块状态朝向）、方块状态属性选择器、大选区后台异步调度与事务级 Undo/Redo（`Ctrl+Z / Ctrl+Y`）。

### 4. 多生态世界存档与蓝图双向互通
- **Minecraft Java Edition（1.20.1 / 1.21）**：
  - 支持 `.mca` 存档多线程高速导入、独立导出与非破坏性 Diff 补丁导出（保留未编辑区块原始实体/箱子/群系/方块状态）；
  - 支持 Sponge Schematic（`.schem` v2/v3）与 Litematica（`.litematic` v6）蓝图导入导出；
  - **1,378 / 1,378 BlockState 1:1 双向往返**，导出自动基于 6 邻居与跨区块缓存计算 `stairs[shape]`、`fence/pane[north/east/south/west]`、`wall[north/east/south/west/up]`、`fence_gate[in_wall]`、`leaves[persistent=true]` 等完整规范属性。
- **Survivalcraft 2.4**：支持世界目录与 `.scworld` 压缩存档导入、编辑、独立导出与非破坏性补丁导出。
- **引擎原生格式**：支持 `.vxr` 区域持久化存档与 `.vxstruct`（RLE + Deflate + 状态串调色板）结构蓝图库。

### 5. 多格式资源包管理与运行时热切换
- **开箱即用默认 32× 材质包**：内置原创 **Amethyst Atelier 32x（紫晶工坊，`packs/amethyst_atelier_32`）**，完整覆盖全部 399 种方块贴图图层与 16 种 2D 工具物品图标，零外部依赖即可直接运行。
- 同时兼容引擎原生 **Engine Pack v1**（目录 / `.zip` / `.vxpack`）与 **Minecraft Java 资源包**（已完整验证 Quadral 1.21.4，400 GPU 图层、0 缺失贴图）。
- 自动处理灰度草叶生物群系着色、草方块侧面双层预合成、动画条首帧裁剪、Mipmap 生成，支持运行时热切换、`F3 + T` 重载与模板包导出。

---

## 快捷键速查

| 快捷键 | 功能 |
| :--- | :--- |
| `F1` | 打开 / 隐藏调试与导入导出面板 |
| `F2` | 切换 **Play 游玩模式** / **Edit 编辑器模式** |
| `E` | 打开 / 关闭创造模式物品背包（支持中英文检索与分类筛选） |
| `Tab` | 锁定 / 释放鼠标视角（Edit 模式亦支持按住右键旋转视角） |
| `WASD` / `Space` / `Shift` | 移动 / 跳跃（双击飞行）/ 潜行或下降 |
| `[` / `]` | Edit 模式缩小 / 放大笔刷半径 |
| `Ctrl + Z` / `Ctrl + Y` | Edit 模式撤销 / 重做 |
| `F3 + T` | 热重载当前资源包并重烘图标图集 |
| `F3 + X` | 实时开关 MC 26.3 风格 OIT 顺序无关透明（对比模式） |

---

## 环境要求与构建运行

### 环境要求
- **操作系统**：Windows 10 / 11 x64
- **编译器与工具链**：Visual Studio（MSVC C++20，含自带 CMake、Ninja、vcpkg）
- **图形 SDK**：Vulkan SDK 1.3+（需包含 `glslc` 着色器编译器）
- **可选资源包**：可放入 `packs/` 目录（支持 Engine Pack v1 或 Minecraft `.zip` 资源包，未指定时自动扫描加载）

### 构建命令（Visual Studio x64 开发者终端）

```powershell
# Release 构建（推荐日常运行）
cmake --preset windows-release
cmake --build --preset windows-release

# Debug 构建（默认开启 Vulkan Validation Layer）
cmake --preset windows-debug
cmake --build --preset windows-debug
```

### 运行示例

```powershell
# 使用默认 packs/ 资源包启动
.\build\windows-release\voxel_engine.exe

# 指定 Minecraft 资源包启动
.\build\windows-release\voxel_engine.exe --pack "C:\path\to\resource_pack.zip"

# 开启 Vulkan 1.3 Validation Layer 进行 30 帧无持久化冒烟自检
.\build\windows-debug\voxel_engine.exe --validation --no-save --smoke-frames 30 --pack "C:\path\to\resource_pack.zip"
```

> 更多 CLI 参数（`--import-mc`、`--import-sc`、`--render-distance`、`--vram-pool-mb`、`--no-vsync` 等）详见 [src/main.cpp](src/main.cpp)。

---

## 代码分层架构

```text
src/
├── core/      # 日志、配置、16B 顶点定义、3D 调试线批处理
├── jobs/      # 多线程优先级任务池
├── assets/    # ZIP/目录资源包解析、BlockRegistry、533 方块目录、ItemRegistry（无 Vulkan/GLFW/ImGui 依赖）
├── voxel/     # 区块体素、地形生成、BlockModel、ChunkMesher、物理/DDA、Axiom 编辑器全套工具（无 Vulkan/GLFW/ImGui 依赖）
├── io/        # NBT、.vxr、.vxstruct、Minecraft .mca/.schem/.litematic、Survivalcraft .scworld（无 Vulkan/GLFW/ImGui 依赖）
├── render/    # Vulkan 1.3 上下文、Swapchain、GPU Chunk Pool、Texture2DArray、IconAtlas、4-Pass OIT 渲染器
├── ui/        # Dear ImGui 调试面板、HUD/创造背包、Edit 模式工具面板
└── app/       # 窗口、摄像机与主循环调度
shaders/       # GLSL 460 着色器（Compute 剔除、Voxel、4-Pass OIT、Ghost、HeldItem、Sky、DebugLine）
assets/        # 程序图标（voxblock_icon.png / 多尺寸 voxblock_icon.ico）与 Windows 资源脚本（.rc）
```

---

## 文档导航

### v1 基础架构（M0–M4）
1. [文档总览与开发环境指南](docs/README.md)
2. [01 - 总体架构与构建系统](docs/01-architecture.md)
3. [02 - Vulkan 1.3 渲染系统与 GLSL 规范](docs/02-rendering-vulkan.md)
4. [03 - 资源包加载与方块注册表](docs/03-assets-quadral.md)
5. [04 - 多线程区块系统与基础地形生成](docs/04-world-and-threading.md)
6. [05 - ImGui 调试菜单与分阶段里程碑 (M0–M4)](docs/05-roadmap-and-imgui.md)

### v2 核心进化（M5–M9）
7. [v2 实现文档总览（DDA 交互 / GPU Indirect Culling / 持久化 / MC 1.20.1 互通）](docs/v2/README.md)

### v3 编辑生态与渲染升级
8. [01 - Survivalcraft 2.4 存档导入导出](docs/v3/01-survivalcraft-import-export.md)
9. [02 - 创造模式物品背包与地形编辑器](docs/v3/02-inventory-modes-and-landscape-editor.md)
10. [03 - 引擎命名空间与多格式资源包体系](docs/v3/03-engine-namespace-and-resource-packs.md)
11. [04 - Axiom 风格三维体素编辑器（Phase A0–A4）](docs/v3/04-axiom-style-editor.md)
12. [05 - BlockState 体系与 533 种 MC 方块目录（Phase B0–B3）](docs/v3/05-blockstates-and-mc-catalog.md)
13. [06 - Vulkan 1.3 顺序无关透明管线设计（MC 26.3 同款 16-Bin Depth-Bounds OIT）](docs/v3/06-oit-translucency-pipeline.md)

---

## 第三方依赖与素材声明

- **开源依赖库**（经 `vcpkg` 与 `external/` 集成）：GLFW、GLM、vk-bootstrap、VulkanMemoryAllocator (VMA)、Dear ImGui、miniz、stb、FastNoiseLite。
- **第三方资源与商标声明**：本仓库**不包含**任何 Minecraft、Survivalcraft 或第三方资源包（如 Quadral）的美术资产与受版权保护内容；Minecraft 为 Mojang Synergies AB 的商标，Survivalcraft 为 Kaalus / Candy Rufus Games 的作品，本项目为独立开源体素引擎实现，与上述权利人无官方关联。

---

## 开源协议（License）

本项目代码暂定基于 **GNU General Public License v3.0 (GPLv3)** 协议开源，完整协议文本见 [LICENSE](LICENSE)。
