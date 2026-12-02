# v3 / 04 - Axiom 风格高级体素编辑系统架构与分期实施路线（A0–A4）

本文档定义本引擎 **Edit Mode** 向 **Minecraft Axiom** 级专业体素创作工具演进的完整技术方案、模块边界、渲染管线扩展、文件清单及分期实施计划（**A0 → A4**）。

---

## 1. 设计目标与架构原则

1. **正交底座先行，避免巨石类膨胀**：
   - 将所有工具共享的核心能力抽取为 4 个正交组件：**`BlockMask`（全局蒙版）**、**`BlockPalette`（多方块权重/噪声/坡度调色板）**、**`VoxelSelection`（通用选区）** 与 **`VoxelBuffer`（体素剪贴板/预览缓冲）**；
   - 所有编辑工具通过统一接口 **`IEditorTool`** 注册到 **`EditorSession`**，单工具独立成文件，不再向单一 `LandscapeEditor` 无限制堆叠代码。
2. **严格保持 `src/voxel/` 的 Vulkan / GLFW 无关性**：
   - `src/voxel/editor/` 下所有逻辑（选区、蒙版、调色板、Gizmo 射线数学、形状/样条体素化、剪贴板、蓝图编解码）均为纯 C++20 + GLM；
   - 预览线框输出至 `DebugLineBatch`，全息体素预览输出至 `VoxelBuffer`（由渲染层复用 `ChunkMesher` 生成网格），完全解耦，可直接编写独立 CPU 单元测试。
3. **所见即所得（WYSIWYG）交互手感**：
   - 支持 **3D 交互 Gizmo**（轴向拖拽箭头、平面滑块、旋转环）直接操作选区框、粘贴位置、形状尺寸与样条控制点；
   - 支持 **半透明体素 Ghost Preview Pass**（A2 引入）：复制粘贴、形状放样、曲线建桥、平面挤出均先在预览层实时呈现，按 `Enter` 才调用 `World::applyBlockEditsBatch()` 落盘并写入 `EditHistory`，按 `Esc` 零开销取消。
4. **高性能与大事务安全**：
   - 复用现有 `World::applyBlockEditsBatch()`（按 Chunk 去重 CoW + 单次脏标记 + 单次重建网格）；
   - 扩充 `DebugLineBatch` 与 `EditHistory` 预算，并在 A4 为超大选区（> 20 万体素）接入 `PriorityThreadPool` 后台计算与分帧提交，避免主线程掉帧。

---

## 2. 总体架构与模块职责

```text
Application (GLFW Input / Raycast / Frame Loop)
  │
  ├── EditorSession (src/voxel/editor/)  [Vulkan/GLFW 无关]
  │     ├── BlockMask          全局体素过滤（空气/固体/白黑名单/表壳/Y范围/坡度/邻接/选区/反选）
  │     ├── BlockPalette       多方块采样（当前热键 / 权重随机 / 3D噪声 / 坡度渐变）
  │     ├── VoxelSelection     [A1] AABB 快速路径 + 稀疏集合（Box / Magic Flood-Fill / 布尔运算）
  │     ├── TransformGizmo3D   [A1] 3轴平移/缩放/面推拉/旋转射线求交状态机
  │     ├── VoxelBuffer        [A2] 稀疏/密集体素剪贴板 + 90°旋转/镜像 + .vxstruct 蓝图序列化
  │     ├── SymmetryState      [A4] X/Z/径向对称轴变换与批量镜像提交
  │     └── Active IEditorTool 插件式工具集：
  │           ├── [A0] SculptBrushTool  (封装升级后的 LandscapeEditor：Sculpt/Smooth/Flatten/Paint/Sphere)
  │           ├── [A1] BoxSelectTool / MagicSelectTool
  │           ├── [A2] PasteMoveTool / BlueprintTool
  │           ├── [A3] ShapeTool / SplineTool / ExtrudeTool / ErodeRockTool / ClutterTool
  │           └── [A4] Symmetry & Async Region Ops + .schem/.litematic 蓝图互通
  │
  ├── Renderer (src/render/)
  │     ├── Pass 4   DebugLine 3D 线框叠加（容量扩展至 65,536 顶点：选区网格、Gizmo、样条）
  │     └── Pass 4.2 [A2] Ghost Voxel Preview（复用 ChunkMesher + 半透明全息着色器 + 深度偏置）
  │
  └── EditorUi (src/ui/)
        ├── 左侧紧凑竖排工具栏（Axiom 风格工具切换 + 快捷键标识）
        └── 右侧停靠检查器（当前工具参数 + Global Palette + Global Mask + Selection/History/Telemetry）
```

---

## 3. 分阶段技术设计（A0–A4）

### Phase A0：编辑底座重构 + Global Mask & Palette（当前阶段）

**目标**：建立 Axiom 风格的可扩展编辑底座，让现有 5 个 3D/2.5D 雕刻笔刷立即支持**全局蒙版过滤**与**多方块噪声/坡度混合调色板**，并为后续选区与 Gizmo 做好容量扩容。

1. **核心数据结构**：
   - **`BlockMask`**（`src/voxel/editor/block_mask.h/.cpp`）：
     - 主开关 `enabled` + 全局取反 `invertAll`；
     - 方块规则：`Any / AirOnly / SolidOnly / Whitelist / Blacklist`（支持从 Hotbar 一键添加/删除方块芯片）；
     - 表面规则：`Any / SurfaceOnly（6邻接含空气）/ InteriorOnly（6邻接全实心）`；
     - 空间与地形规则：`Y 高度区间 [minY, maxY]`、`坡度角区间 [minSlopeDeg, maxSlopeDeg]`、`6 邻接方块条件（包含/排除指定相邻方块）`、以及预留 `restrictToSelection`（A1 接入选区裁剪）。
   - **`BlockPalette`**（`src/voxel/editor/block_palette.h/.cpp`）：
     - `SingleActive`（默认：兼容原有单方块模式，直接取 Hotbar 激活方块）；
     - `WeightedRandom`（基于 `(wx, wy, wz, seed)` 的确定性空间哈希按权重采样，同一坐标多次笔刷不闪烁）；
     - `Noise3D`（基于 `external/FastNoiseLite.h` 的 3D OpenSimplex2 噪声映射到权重区间，生成自然岩脉/苔藓斑块）；
     - `SlopeGradient`（按局部表面坡度 `0°..90°` 叠加可控抖动 `slopeJitterDeg`，映射到有序调色板条目，一笔即可刷出“平地草皮 → 缓坡泥土 → 陡崖岩石”的山地过渡）；
     - 内置 4 套开箱预设（`Stone Cliff`、`Forest Floor`、`Mossy Ruin`、`Alpine Slope`）。
   - **`IEditorTool` & `EditorSession`**（`src/voxel/editor/editor_tool.h`、`editor_session.h/.cpp`）：
     - 统一封装每帧输入 `EditorFrameInput`（射线、按键、修饰键、鼠标状态）、共享上下文 `EditorContext`（`World`、`BlockRegistry`、`EditHistory`、`BlockMask`、`BlockPalette`）；
     - `SculptBrushTool` 将现有 `LandscapeEditor` 接入 `IEditorTool`，并将 `BlockMask` 与 `BlockPalette` 深度贯通到全部 9 个笔刷实现（`2D/3D Sculpt/Smooth/Flatten/Paint` + `Sphere`）；
     - 在 `Paint3D` / `Sculpt3D` 中按局部 3×3×3 体素梯度计算每体素真实坡度，在 `2.5D` 中按相邻列高差中心差分计算坡度。
2. **渲染与历史容量扩容**：
   - `Renderer::MAX_DEBUG_LINE_VERTICES`：`4096` → **`65536`**（每帧槽 ~1.8 MB，容纳大型 3D 网格/选区/样条）；
   - `EditHistory`：`MAX_TRANSACTIONS` `50` → **`80`**，`MAX_TOTAL_ENTRIES` `500,000` → **`2,000,000`**，新增 `estimatedMemoryBytes()` 统计。
3. **UI 升级（Axiom 布局雏形）**：
   - 左侧新增紧凑竖排工具栏（可一键切换 5 种笔刷，预留 A1–A3 选区/形状/样条槽位）；
   - 右侧检查器新增可折叠的 **`Block Palette`** 面板与 **`Global Mask`** 面板（含 3D `IconAtlas` 方块缩略图、状态徽章与预设按钮），并在底部实时显示光标处 **Surface Slope（坡度°）** 与历史内存占用。

---

### Phase A1：选区系统（Box / Magic Select）+ 3D Gizmo + 区域批量操作

**目标**：实现类似 Axiom / WorldEdit 的 3D 选区工作流，配合交互式 3D Gizmo 与高频区域命令。

1. **`VoxelSelection`**（`src/voxel/editor/voxel_selection.h/.cpp`）：
   - 双表示：纯盒选走 $O(1)$ 的 `AABB` 快速路径；非规则选区（魔棒/布尔合并）使用分块稀疏位图（按 `16×16×16` 块存 `uint64_t[64]` bitset，内存仅为 `unordered_set` 的 1/40）；
   - 支持操作：`setBox`、`expand(dir, amount)`、`contract`、`move(delta)`、`clear`、`contains(pos)`、`forEachSelected(fn)`、以及布尔模式（`Replace / Union(Shift) / Subtract(Alt)`）；
   - 接入 `BlockMask::restrictToSelection`，所有笔刷均可自动限制在选区内雕刻/上色。
2. **`TransformGizmo3D`**（`src/voxel/editor/transform_gizmo.h/.cpp`）：
   - 纯数学射线-线段最近点 & 射线-平面求交，支持 **X(红) / Y(绿) / Z(蓝) 三轴拖拽箭头** 与 **6 面推拉手柄**，支持网格整数吸附与悬停高亮；
   - 通过 `DebugLineBatch` 绘制立体箭头与辅助平面网格。
3. **选区工具与区域命令**：
   - **`BoxSelectTool`**：左键设点 A、右键设点 B（或拖拽拉框），生成 3D 选区后自动出现 6 面缩放与 3 轴移动 Gizmo；
   - **`MagicSelectTool`**：3D 6-邻接 / 26-邻接 BFS 魔棒选区（同材质 / 同表面连通域 / 暴露面模式，带最大体素上限护栏如 `250,000`）；
   - **`RegionOps`**（`src/voxel/editor/region_ops.h/.cpp`）：针对当前选区一键执行 `Fill`（用 Palette 填充）、`Replace`（结合 Mask 替换）、`Delete/Clear`、`Walls`（仅四壁）、`Outline/Shell`（空心外壳，可调壁厚）、`Hollow`（清空内部实心）、`Overlay`（仅在顶部表面铺一层，如铺雪/铺草）、`Smooth Selection`（对整块选区平滑），全部原子提交 `EditHistory`。

---

### Phase A2：Ghost 体素全息预览管线 + 剪贴板/变换/原生蓝图库

**目标**：解锁 Axiom 标志性的“悬空全息体素预览 + Gizmo 精确定位 + 一键落盘”及可复用蓝图库。

1. **`VoxelBuffer`**（`src/voxel/editor/voxel_buffer.h/.cpp`）：
   - 紧凑三维体素容器（包围盒尺寸 + 密集或分块 `BlockId` 数组，跳过空气存储）；
   - 支持无损变换：`rotateY90(steps)`、`flipAxis(X/Y/Z)`、`cropAir()`、`captureFromWorld(world, selection)`、`commitToWorld(world, origin, mask, ignoreAir, history)`。
2. **Vulkan Pass 4.2：Ghost Voxel Preview**（`shaders/ghost_voxel.vert/.frag` + `Renderer` 扩展）：
   - 当 `EditorSession` 提供非空 `VoxelBuffer` 与世界偏移 `ghostOrigin` 且版本号变化时，在 CPU 复用 `ChunkMesher` 仅对预览体素做轻量网格化并上传至每帧独立动态缓冲（与主世界 Mega-Buffer 完全隔离，0 污染）；
   - 渲染管线开启 Alpha 混合、轻度深度偏置（防 Z-fighting）与微弱蓝青全息色调 + 边缘轮廓高亮，支持调节预览透明度。
3. **剪贴板工具与蓝图持久化**：
   - **`PasteMoveTool`**：`Ctrl+C` 复制选区、`Ctrl+X` 剪切、`Ctrl+V` 进入悬浮 Ghost 预览模式，Gizmo 拖动位置、`R` 绕 Y 轴 90° 旋转、`F` 镜像、`Shift+箭头` 堆叠平铺（`Stack N` 次），`Enter` 确认落盘、`Esc` 取消；
   - **`BlueprintCodec`**（`src/io/blueprint_codec.h/.cpp`）：将 `VoxelBuffer` 以压缩二进制格式保存到 `blueprints/*.vxstruct`（带名称、作者、尺寸与 `engine:*` palette 映射表），并在 `EditorUi` 提供 **Blueprint Browser** 列表一键加载放置。

---

### Phase A3：Axiom 招牌程序化建模与高级生态笔刷

**目标**：覆盖建筑、道路、桥梁、悬崖与植被布置的全流程创作工具。

1. **`ShapeTool`（几何体放样）**：
   - 支持 `Sphere / Ellipsoid / Cylinder / Cone / Torus / Arch / Pyramid / Box`；
   - 实心/空心（可调壁厚）、旋转角度、半径/长宽高实时调节，全部通过 **Ghost Preview + Gizmo** 实时预览后再 `Enter` 落盘，自动应用 `BlockPalette` 与 `BlockMask`。
2. **`SplineTool`（3D 样条路径/桥梁/树干工具）**：
   - 在场景中点击放置 3D Catmull-Rom / 贝塞尔控制点，每个节点可被 `TransformGizmo3D` 单独拖动；
   - 沿曲线截面放样（圆形管/矩形路基/拱桥横截面/斜坡护栏），可选贴地投影（道路自动贴合地形）或 3D 悬空（桥梁、树根、浮空通道），实时 Ghost 预览。
3. **`ExtrudeTool`（法线面一键推拉挤出）**：
   - 类似 SketchUp / Axiom Extrude：点击任意方块面，自动按同平面+同材质连通域扩散（可配置最大半径），拖动或点击沿法线向正方向挤出扩展或向负方向内推切削。
4. **高级地形与生态笔刷**：
   - **`Noise / Rock Brush`**：结合 3D `FastNoiseLite` 扭曲球体，快速塑形自然巨石、钟乳石与侵蚀岩壁；
   - **`Erode / Melt Brush`**：简化热力侵蚀 + 坡度坍塌算子，把生硬阶梯地形一键变为自然冲刷地貌；
   - **`Weld Brush`**：检测笔刷球内两个分离实心表面并生成平滑桥接曲面；
   - **`Clutter / Foliage Scatter Brush`**：按密度与 `BlockMask`（如仅草方块上方空气）随机散布草、花、灌木、石头或从 `blueprints/` 抽选的自定义树木蓝图！

---

### Phase A4：对称镜像模式、后台大选区调度与外部建筑格式互通

**目标**：打磨大规模创作性能与跨生态（Minecraft）蓝图互通能力。

1. **`SymmetryState`（全局对称建筑系统）**：
   - 在场景中放置/拖拽对称中心点（Gizmo 可调），支持 `Mirror X`、`Mirror Z`、`Mirror XZ (4x)`、`Radial 4x (90° 旋转对称)`；
   - 在 `EditorSession` 提交层统一将单次 `VoxelBlockEdit` 批次按对称变换展开并去重，同时渲染半透明对称轴参考平面；任何笔刷、Shape、Paste、Extrude 自动生效。
2. **超大操作异步后台调度**：
   - 当区域操作预估体素数超过阈值（如 `200,000`）时，将只读区块快照 + `BlockMask` + `BlockPalette` 投递至现有 `PriorityThreadPool` 后台线程计算 `std::vector<VoxelBlockEdit>`，UI 显示进度条，计算完成后主线程安全原子提交并分帧驱动 mesh 上传，保持主视口 60+ FPS 不卡死。
3. **外部蓝图格式互通（`.schem` / `.litematic`）**：
   - 复用引擎已有的 [nbt.h](file:///c:/VD/CProjects/voxel_engine/src/io/nbt.h)、`miniz` 与 [mc_anvil_codec.cpp](file:///c:/VD/CProjects/voxel_engine/src/io/mc_anvil_codec.cpp) 的 `engine:* ↔ minecraft:*` 双向映射层，实现 Sponge Schematic v2/v3（`.schem`）与 Litematica（`.litematic`）导入至 `VoxelBuffer`（直接进 Ghost 预览摆放）及导出。

---

## 4. 完整文件清单（A0–A4）

### 新增文件

| 阶段 | 文件路径 | 核心职责 |
| :--- | :--- | :--- |
| **A0** | `src/voxel/editor/block_mask.h/.cpp` | 全局体素蒙版（空气/固体/白黑名单/表壳/Y/坡度/邻接/选区/取反） |
| **A0** | `src/voxel/editor/block_palette.h/.cpp` | 多方块调色板（单方块/权重随机/3D噪声/坡度渐变 + 预设） |
| **A0** | `src/voxel/editor/editor_tool.h` | `IEditorTool` 接口、`EditorFrameInput` 与 `EditorContext` |
| **A0** | `src/voxel/editor/sculpt_brush_tool.h/.cpp` | 封装 `LandscapeEditor` 的雕刻笔刷工具适配器 |
| **A0** | `src/voxel/editor/editor_session.h/.cpp` | Edit 模式工作区协调器（持有 Mask、Palette、工具集与生命周期） |
| **A1** | `src/voxel/editor/voxel_selection.h/.cpp` | AABB + 分块稀疏位图通用选区与布尔运算 |
| **A1** | `src/voxel/editor/transform_gizmo.h/.cpp` | 3D 平移/缩放/面推拉/旋转 Gizmo 射线求交与线框生成 |
| **A1** | `src/voxel/editor/select_tools.h/.cpp` | `BoxSelectTool` 与 `MagicSelectTool` |
| **A1** | `src/voxel/editor/region_ops.h/.cpp` | 选区批量操作（Fill/Replace/Clear/Walls/Outline/Hollow/Overlay/Smooth） |
| **A2** | `src/voxel/editor/voxel_buffer.h/.cpp` | 剪贴板/预览体素缓冲与旋转镜像变换 |
| **A2** | `src/voxel/editor/paste_tool.h/.cpp` | Copy/Cut/Paste/Move/Stack 交互工具 |
| **A2** | `src/io/blueprint_codec.h/.cpp` | 原生 `blueprints/*.vxstruct` 压缩蓝图读写 |
| **A2** | `shaders/ghost_voxel.vert/.frag` | 半透明体素全息预览着色器 |
| **A3** | `src/voxel/editor/shape_tool.h/.cpp` | 几何体程序化放样工具（球/柱/锥/环/拱/金字塔） |
| **A3** | `src/voxel/editor/spline_tool.h/.cpp` | 3D 样条曲线道路/桥梁/树干放样工具 |
| **A3** | `src/voxel/editor/extrude_tool.h/.cpp` | 连通面法线推拉挤出工具 |
| **A3** | `src/voxel/editor/advanced_brushes.h/.cpp` | Noise/Rock、Erode/Melt、Weld、Clutter 散布笔刷 |
| **A4** | `src/voxel/editor/symmetry.h/.cpp` | X/Z/4x/径向对称轴变换与参考面渲染 |
| **A4** | `src/io/schematic_codec.h/.cpp` | Minecraft `.schem` / `.litematic` 蓝图导入导出 |

### 修改既有文件

| 阶段 | 文件路径 | 修改要点 |
| :--- | :--- | :--- |
| **A0** | [landscape_editor.h](file:///c:/VD/CProjects/voxel_engine/src/voxel/landscape_editor.h) / [landscape_editor.cpp](file:///c:/VD/CProjects/voxel_engine/src/voxel/landscape_editor.cpp) | 全量接入 `BlockMask` 过滤与 `BlockPalette`（含 3D/2.5D 坡度计算） |
| **A0** | [edit_history.h](file:///c:/VD/CProjects/voxel_engine/src/voxel/edit_history.h) | 扩容至 80 事务 / 200 万条记录，补充内存统计 |
| **A0** | [renderer.h](file:///c:/VD/CProjects/voxel_engine/src/render/renderer.h) | `MAX_DEBUG_LINE_VERTICES` 从 `4096` 扩容至 `65536` |
| **A0** | [application.h](file:///c:/VD/CProjects/voxel_engine/src/app/application.h) / [application.cpp](file:///c:/VD/CProjects/voxel_engine/src/app/application.cpp) | 由 `EditorSession` 接管 Edit 模式，透传完整 `EditorFrameInput` |
| **A0** | [editor_ui.h](file:///c:/VD/CProjects/voxel_engine/src/ui/editor_ui.h) / [editor_ui.cpp](file:///c:/VD/CProjects/voxel_engine/src/ui/editor_ui.cpp) | 新增左侧工具条、右侧 `Block Palette` / `Global Mask` 面板与实时坡度显示 |
| **A0** | [hud_ui.h](file:///c:/VD/CProjects/voxel_engine/src/ui/hud_ui.h) / [hud_ui.cpp](file:///c:/VD/CProjects/voxel_engine/src/ui/hud_ui.cpp) | 顶部状态栏与底栏提示增加 `[MASK]` / `[MIX]` 激活状态徽章 |
| **A0–A4** | [CMakeLists.txt](file:///c:/VD/CProjects/voxel_engine/CMakeLists.txt) | 注册新增源文件与着色器 |
| **A2** | [renderer.h](file:///c:/VD/CProjects/voxel_engine/src/render/renderer.h) / [renderer.cpp](file:///c:/VD/CProjects/voxel_engine/src/render/renderer.cpp) | 新增 Pass 4.2 Ghost Voxel Preview 管线与动态缓冲 |

---

## 5. 各阶段验收标准

1. **架构约束**：`src/voxel/editor/` 全目录禁止 `#include <vulkan/vulkan.h>` 与 `<GLFW/glfw3.h>`。
2. **编译质量**：Windows Debug & Release（`/W4 /permissive- /source-charset:utf-8`）均满足 **0 警告**；修改 `.h` 后执行 `--clean-first` 验证。
3. **运行时稳定性**：`--validation --no-save --smoke-frames 30` 必须满足 **`validationErrors=0, validationWarnings=0`**。
4. **单元测试覆盖**：每阶段均配套独立 CPU 单元测试（A0 覆盖 `BlockMask` 全部过滤规则、`BlockPalette` 四种采样模式及确定性、`EditorSession` + `SculptBrushTool` 结合 Mask/Palette 的批量写入与 Undo/Redo 闭环）。
