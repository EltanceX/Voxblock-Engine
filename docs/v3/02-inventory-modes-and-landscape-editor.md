# v3 / 02 - 物品栏与背包 UI、Play/Edit 模式、物理碰撞与 Landscape 地形编辑规范（E0–E4）

本文档定义本引擎 v3 交互与创作体系的完整技术方案与分步实施路线，涵盖：
1. **统一 Dear ImGui 架构 + 模块化 UI 分层**（`DebugUi` / `HudUi` / `EditorUi`）；
2. **方块 3D 立体模型图标 + 物品 2D 平面图标**：基于离线 CPU 等轴测烘焙的单张 Vulkan `IconAtlas`；
3. **Play 模式**：类似 Minecraft 创造模式的 AABB 分轴碰撞、重力、跳跃、水中浮力与双击空格飞行系统；
4. **Edit 模式**：参考 Unreal Engine Landscape 的体素地形笔刷系统（Sculpt / Smooth / Flatten / Paint / 3D Sphere）、浮点高度累加器、贴地双圆环 3D 预览、批量体素提交与 `Ctrl+Z / Ctrl+Y` 多步撤销重做。

---

## 1. UI 架构选型：统一基于 Dear ImGui（模块化拆层）

### 1.1 为什么不另写一套独立 UI 框架
- 本项目兼具**实时体素渲染**与**地形编辑器（Edit 模式）**双重定位，Edit 模式需要大量滑条、笔刷衰减曲线、方块/物品检索、分类标签、拖拽分配与快捷键；
- 引擎已完整接入 `ImGui_ImplVulkan`（Vulkan 1.3 Dynamic Rendering）及中文字体 `msyh.ttc`；
- 通过无边框样式（`ImGuiWindowFlags_NoTitleBar | NoResize | NoMove | NoScrollbar`）、自定义圆角与半透明主题、`ImGui::Image` 与原生拖拽（`BeginDragDropSource` / `AcceptDragDropPayload`），即可做出精致的游戏态 Hotbar 与创造模式背包，研发成本不到自研 UI 的 1/10。

### 1.2 UI 子系统拆分
避免继续在 [debug_ui.cpp](file:///c:/VD/CProjects/voxel_engine/src/ui/debug_ui.cpp) 中堆砌业务，按职责拆分为三个清晰模块：

| 模块 | 文件 | 职责 |
| :--- | :--- | :--- |
| **DebugUi** | `src/ui/debug_ui.h/.cpp` | `F1` 开关的调试/性能/GPU Culling/存档导入导出面板（保持既有能力） |
| **HudUi** | `src/ui/hud_ui.h/.cpp` | 顶部 `Play / Edit` 模式切换条、准星、底部 9 格 3D/2D 图标快捷栏、`E` 键创造模式背包窗口（分类 Tab、实时过滤、点击/拖拽换槽） |
| **EditorUi** | `src/ui/editor_ui.h/.cpp` | 仅在 `Edit` 模式显示的 Unreal Landscape 风格笔刷工具面板（工具切换、半径/衰减/强度、衰减曲线预览、材质目标、Undo/Redo 状态与快捷键提示） |

---

## 2. 物品系统与 `IconAtlas`（方块 3D 立体模型 vs 物品 2D 图标）

### 2.1 统一物品注册表（`src/assets/item_registry.h/.cpp`）

```cpp
using ItemId = uint16_t;

enum class ItemKind : uint8_t {
    None = 0,
    Block,   // 对应 BlockRegistry 中的方块：Cube 渲染 3D 等轴测方块模型，CrossQuad 渲染 2D 图标
    Tool,    // 工具/武器（镐、斧、铲、剑、桶、笔刷等）：渲染 2D 图标
    Material // 普通材料/消耗品（煤炭、矿锭、钻石、木棍、苹果等）：渲染 2D 图标
};

enum class ItemCategory : uint8_t {
    Terrain = 0,  // 地形与自然（草、土、石、沙、雪、冰、水、岩浆）
    GeologyOres,  // 地质与矿石（深板岩、花岗岩、矿石）
    WoodFlora,    // 木材、树叶与植物
    Building,     // 建筑与功能块（砖石、玻璃、光源、工作台、TNT）
    ToolsItems    // 2D 物品与工具（镐/斧/铲/剑/桶/笔刷/材料）
};

struct ItemDef {
    ItemId       id             = 0;
    ItemKind     kind           = ItemKind::None;
    ItemCategory category       = ItemCategory::Terrain;
    BlockId      blockId        = Block::Air;      // 仅 kind == Block 时有效
    std::string  name;                             // 显示名称
    std::string  namespacedId;                     // 如 "minecraft:diamond_pickaxe"
    std::string  iconTexturePath;                  // 2D 物品在材质包 ZIP 内的路径（assets/minecraft/textures/item/*.png）
    uint16_t     atlasSlot      = 0;               // 在 IconAtlas 中的格子索引 [0..255]
};
```

- **自动生成方块物品**：遍历 `BlockRegistry` 全部 81 种方块（`Block::Bedrock .. Block::Torch`），自动注册对应 `ItemKind::Block` 并按类别分组；
- **内置 2D 物品/工具示例**（直接读取 Quadral ZIP 中已核查存在的 `assets/minecraft/textures/item/*.png`，缺失时生成程序化兜底图标）：
  - `brush.png`（地形画笔）、`diamond_pickaxe.png`、`diamond_shovel.png`、`diamond_axe.png`、`diamond_sword.png`、`bucket.png`、`water_bucket.png`、`lava_bucket.png`、`compass_00.png`、`coal.png`、`iron_ingot.png`、`gold_ingot.png`、`diamond.png`、`stick.png`、`apple.png` 等。
- **Hotbar 与背包统一存储 `ItemId`**：
  - 9 格 Hotbar 既可放方块（Play 模式右键放置、Edit 模式用作 Paint/Sculpt 材质），也可放普通物品/工具（不触发放置，预留后续工具行为扩展）。

### 2.2 `IconAtlas` 离线一次性烘焙（`src/render/icon_atlas.h/.cpp`）

**核心策略**：启动时（或切换材质包时）在 CPU 一次性烘焙整张图集并上传为单张 GPU `VkImage`，通过 `ImGui_ImplVulkan_AddTexture` 注册为一个 `ImTextureID`，运行时绘制整个背包 + Hotbar **零额外 RenderPass、仅 1 次纹理绑定**。

| 参数 | 规格 |
| :--- | :--- |
| **图集尺寸** | `1024 × 1024`（RGBA8 UNORM，`16 × 16 = 256` 槽位） |
| **单格尺寸** | `64 × 64` 像素 |
| **采样器** | `VK_FILTER_NEAREST`（放大保留像素艺术锐利边）+ `CLAMP_TO_EDGE` |
| **生命周期** | `Renderer` 持有 `VkImage` / `VmaAllocation` / `VkImageView` / `VkSampler`；`DebugUi` / `HudUi` 初始化时调用 `ImGui_ImplVulkan_AddTexture`，析构前先 `vkDeviceWaitIdle` 并调用 `ImGui_ImplVulkan_RemoveTexture` 防止 Validation 泄漏 |

#### CPU 3D 等轴测方块光栅化算法（针对 `ItemKind::Block && BlockShape::Cube`）
直接读取 `TexturePackData::pixels`（已预着色、预合成好的 `16×16` RGBA8 贴图）：
1. **标准等轴测投影（Minecraft 视角）**：
   - 正交投影，绕 Y 轴旋转 `45°`、绕 X 轴俯视 `30°`，可见三个面：
     - **顶面（`FaceDir::PosY`）**：亮度系数 `1.00`
     - **左侧面（`FaceDir::PosZ` / Front）**：亮度系数 `0.82`
     - **右侧面（`FaceDir::PosX` / Right）**：亮度系数 `0.64`
   - 立方体 2D 投影顶点（居中于 `64×64`，留约 `4px` 外边距防裁切）：
     - 顶菱形 4 顶点 `(32, 6) → (56, 18) → (32, 30) → (8, 18)`
     - 左平行四边形 `(8, 18) → (32, 30) → (32, 58) → (8, 46)`
     - 右平行四边形 `(32, 30) → (56, 18) → (56, 46) → (32, 58)`
2. **光栅化与材质处理**：
   - 对三个面分别按仿射双线性参数 `(u, v) ∈ [0, 1]²` 逐像素最近邻采样对应 `faceLayers[dir]` 的 `16×16` 像素；
   - **半透明方块（Water / Ice / Glass）**：先按背到前顺序（或先绘背面内部弱化轮廓 + 再按 Alpha 混合绘前 3 面）保留晶莹通透感；
   - **自发光方块（Glowstone / Lava）**：3 面亮度抬高至 `(1.05, 0.96, 0.90)` 体现发光质感；
   - **边缘轮廓增强**：可选 1px 深色低透明外描边，使浅色方块（Snow / Calcite / Sand）在浅/深底色格子上都清晰可辨。
3. **2D 平面图标（`CrossQuad` 方块与 `Tool / Material` 物品）**：
   - 将 `16×16` 贴图最近邻整数倍放大 `3×`（`48×48`）居中贴入 `64×64` 槽位（留 `8px` 边距），透明背景保留 Alpha。

> **未来演进预留**：上层 UI 只依赖 `IconAtlas::uvRect(uint16_t slot)` 与 `ImTextureID`。将来若引入楼梯/家具等复杂非立方体网格方块，可将烘焙后端替换为一次性离屏 Vulkan RenderPass 写入同一张 `1024×1024` Atlas，UI 代码零修改。

---

## 3. Play / Edit 双模式与 Play 模式物理碰撞系统

### 3.1 模式划分与切换（`EngineMode`）

| 维度 | **Play 模式**（Minecraft 创造模式体验） | **Edit 模式**（Unreal Landscape 地形编辑） |
| :--- | :--- | :--- |
| **模式切换** | 顶部 HUD 按钮或 **`F2`** 快捷键随时切换 | 同左（自动同步相机位置与视角，无缝衔接） |
| **移动与物理** | **完整 AABB 碰撞 + 重力 + 跳跃 + 双击空格飞行 + 水中浮力** | **自由穿墙飞行相机**（支持滚轮/面板调高速巡航，视角不受地形阻挡） |
| **鼠标左/右键** | 锁定光标态：`LMB` 单格破坏、`RMB` 单格放置（仅方块物品）、`MMB` 吸管取方块 | 锁定光标或视口内按住：`LMB` 执行当前笔刷（Sculpt 抬升/Smooth/Flatten/Paint/Sphere 加球），`Shift + LMB` 反向笔刷（压低/挖洞），`RMB` 按住旋转视角（类似 Unreal 视口操作，也兼容 `Tab` 锁定） |
| **界面显示** | 准星 + 9 格 3D/2D Hotbar + `E` 键背包弹窗 | 顶部模式栏 + 右侧/左侧 `EditorUi` Landscape 笔刷面板 + 底部 Hotbar（选材质）+ `E` 键背包 |
| **3D 指示器** | 单格黑色方块选框 | **贴地双圆环笔刷圈**（或 3D 球体经纬线框） |

### 3.2 Play 模式物理控制器（`src/voxel/player_controller.h/.cpp`，严格 Vulkan-agnostic）

对齐 Minecraft 创造模式参数：
- **碰撞箱尺寸**：
  - `halfWidth = 0.30f`（总宽 `0.60` 格）
  - `height = 1.80f`
  - `eyeHeight = 1.62f`
  - 坐标基准为脚底中心 `feetPos`，相机位置即 `feetPos + vec3(0, eyeHeight, 0)`。
- **物理常数与手感调优**：
  - 重力：`gravity = -28.0f` m/s²，终端下落速度 `-52.0f` m/s；
  - 跳跃：`jumpSpeed = 8.9f` m/s（峰值约 `1.41` 格，轻松跨上单格方块）；
  - 移动速度：行走 `5.6` m/s、冲刺（`Ctrl`）`8.4` m/s、潜行（`Shift`）`2.6` m/s；飞行 `12.0` m/s（`Ctrl` 加速 `28.0` m/s）；
  - **双击空格切换飞行**：检测两次 `Space` 按下间隔 `< 0.28s`，在 `Walking/Airborne` 与 `Flying` 之间切换；飞行时 `Space` 上升、`Shift` 下降；落地触碰实心地面时可自动退出飞行（可选配置项，默认开启，完全还原 MC 创造模式）。
  - **水中状态**：查询玩家 AABB 内是否包含 `Block::Water`，在水中重力降为 `0.25×`、增加阻尼、按住 `Space` 稳定上浮。
- **分轴扫掠 AABB 碰撞解算（防穿墙、不卡角）**：
  - 单帧 `dt` 限幅 `<= 0.05s`，并以子步 `MAX_SUBSTEP = 1.0f / 120.0f` 迭代；
  - 体素实心判断回调 `isSolidVoxel(ivec3 p)` 查询 `BlockRegistry::get(world.getBlock(p)).isSolid`（跳过 `Air`、`Water`、`Lava` 与 `CrossQuad` 植物）；
  - 严格按 **Y → X → Z** 顺序分轴推进并夹紧（clamp）到碰撞面 `± 1e-4f` epsilon：
    - Y 轴向下触地 → `onGround = true, vel.y = 0`；向上顶头 → `vel.y = 0`；
    - X / Z 轴碰撞 → 清零对应轴速度，保持另一轴自由贴墙滑动；
  - **区块未加载保护**：若玩家脚下所在区块尚未加载/生成完成，临时暂停重力下落防止掉入未加载虚空！
- **精确放置防穿模**：
  - Play 模式放置实心方块时，检测目标方块 `[placePos, placePos + 1]` 是否与玩家 AABB `[feetPos - (0.3, 0, 0.3), feetPos + (0.3, 1.8, 0.3)]` 相交，彻底替代旧版相机点近似判断。

---

## 4. Edit 模式：Unreal Landscape 风格体素地形笔刷系统

### 4.1 核心数据流：批量写入 + Undo/Redo 事务（`World` 层）

现有 `World::setBlock()` 每次只改 1 格并立即触发 remesh，不适合一次改数千体素的地形笔刷。必须在 `src/voxel/world.h/.cpp` 补齐底层基建：

1. **批量体素写入 `World::applyBlockEditsBatch(span<const VoxelBlockEdit>)`**：
   ```cpp
   struct VoxelBlockEdit {
       glm::ivec3 pos;
       BlockId    newId = Block::Air;
   };

   struct VoxelBlockUndoEntry {
       glm::ivec3 pos;
       BlockId    oldId = Block::Air;
       BlockId    newId = Block::Air;
   };
   ```
   - 先按 `ChunkCoord` 对所有编辑分组；
   - 对每个受影响的 Chunk：**仅执行 1 次 CoW 拷贝**、一次性写入该块内全部体素、记录每个格子的 `oldId` 到可选输出（用于 Undo）、仅标记 1 次 `dirtyOnDisk` + `editedChunks`；
   - 收集所有受影响的 Chunk 及其跨越边界（`lx/ly/lz == 0 || 31`）的直接邻居去重集合，对每个唯一 Chunk **仅提交 1 次 urgent remesh**！
   - 性能收益：半径 16 格的大笔刷一帧修改 `2000+` 体素时，仅触发 `4–9` 次 remesh 而非 `2000` 次，流畅保持高帧率。

2. **多步撤销/重做栈（`src/voxel/edit_history.h/.cpp`）**：
   - 一笔完整操作（Play 模式单次破坏/放置，或 Edit 模式一次 `MouseDown → Drag → MouseUp` 完整 Stroke）聚合为一条 `VoxelEditTransaction`（同位置在一次 Stroke 内多次修改时保留最初的 `oldId` 与最终的 `newId`，避免内存膨胀！）；
   - 保留最近 `50` 步事务（总内存占用极低，或按总编辑条数上限 `500,000` 兜底）；
   - **`Ctrl+Z` 撤销**：逆序将 `pos` 恢复为 `oldId` 并调用 `applyBlockEditsBatch`；
   - **`Ctrl+Y` / `Ctrl+Shift+Z` 重做**：正序将 `pos` 恢复为 `newId` 并调用 `applyBlockEditsBatch`；
   - 自动与 `.vxr` 持久化、`editedChunks` 以及 MC/SC Patch 导出完全打通！

### 4.2 笔刷算法与浮点高度累加器（`src/voxel/landscape_editor.h/.cpp`）

#### 笔刷类型（`LandscapeTool`）
| 工具 | 主操作（`LMB`） | 反向操作（`Shift + LMB`） | 说明 |
| :--- | :--- | :--- | :--- |
| **Sculpt** | 平滑抬升地表 | 平滑压低地表 | 抬升时自动用表层方块（如草/选中方块）封顶、下层转土/石；压低时挖除顶部方块并将新暴露顶面转为表层材质 |
| **Smooth** | 高斯/均值平滑地表高度 | — | 按 `3×3` 或 `5×5` 邻域平均高度向内收敛，快速柔化锯齿悬崖 |
| **Flatten** | 按锁定高度 `targetY` 拉平 | 仅压低高于 `targetY`（或按住 `Alt` 吸取高度） | 鼠标按下瞬间自动采样命中点高度作为 `targetY`（也支持手动输入固定高度） |
| **Paint** | 将表层 `1..paintDepth` 格刷成 Hotbar 选中方块 | — | 不改变地形轮廓，仅替换非空气实心表层材质（可选“仅替换地表”或“球形涂装”） |
| **Sphere (3D)** | 3D 球体堆砌（使用 Hotbar 选中方块） | 3D 球体挖洞（雕洞穴/隧道/拱门） | 纯体素 3D 雕刻，突破 2.5D 高度图限制 |

#### 笔刷参数与衰减曲线（对齐 Unreal Landscape）
- **`radius`**：`1.0 .. 28.0` 格（支持 `[` / `]` 或 `Alt + 滚轮` 实时缩放）；
- **`falloff`**：`0.0 .. 1.0`（核心区半径 `rInner = radius * (1 - falloff)`，衰减区 `rInner .. radius`）；
- **`falloffShape`**：`Smoothstep`（默认）、`Linear`、`Spherical`、`Tip`（尖峰，适合造山峰）；
- **`strength`**：`0.05 .. 1.0`（控制每秒高度变化速率，配合 `dt` 帧率无关！）；
- **`paintDepth`**：`1 .. 5`（Paint 笔刷渗透厚度）；
- **`reachDistance`**：Edit 模式下射线拾取距离扩大至 **`160.0` 格**，方便高空俯瞰大尺度造景。

#### 关键：浮点高度场累加器（Sub-voxel Height Accumulator）
- 鼠标按下开始 Stroke 时清空 `std::unordered_map<int64_t, ColumnHeightState>`（键为打包 `(wx, wz)`）；
- 首次触及某列 `(wx, wz)` 时，从当前地表向下/向上扫描定位初始整数地表高度 `baseY`、表层方块 `surfaceBlock` 与次表层方块 `subBlock`，令 `floatHeight = static_cast<float>(baseY)`；
- 拖动期间每帧只对 `floatHeight` 做连续加减/滤波（例如 `floatHeight += delta * strength * weight * dt`）；
- 当 `targetIntY = std::lround(floatHeight)` 与 `currentIntY` 产生差值时，生成对应垂直柱增量 `VoxelBlockEdit` 并批量提交；
- 效果：**哪怕 `strength = 0.1` 慢速轻刷，地形也会像 Unreal Landscape 一样平滑连续地“长出来”，不会因整数截断而毫无反应！**

### 4.3 动态 3D 线段渲染与贴地笔刷预览（`Renderer` 扩展）

目前 `debug_line.vert/.frag` 已存在并用于渲染 1 个 `SelectionBox`。在 `Renderer` 中将其升级为轻量动态线段批处理（`DebugLineRenderer` / `std::vector<DebugLineVertex>`）：
- 每帧上传至 Frame-in-Flight 映射小缓冲区（例如上限 `4096` 个顶点 = `64 KB`，零分配开销）；
- **Play 模式**：提交 12 条线（当前命中方块选框）；
- **Edit 模式（2.5D 笔刷：Sculpt / Smooth / Flatten / Paint）**：
  - 沿圆周采样 `48` 个角度，对每个采样点查询地表高度 `surfaceY(wx, wz) + 0.08f`，绘制**两条贴合地形起伏的彩色圆环**：
    - **外圈（亮青/橙色）**：总影响半径 `radius`；
    - **内圈（半透明亮白色）**：核心满强度半径 `radius * (1 - falloff)`；
    - **中心十字准星**：标出射线精确命中点；
- **Edit 模式（3D Sphere 笔刷）**：绘制 X/Y/Z 三个正交大圆组成 3D 球框预览。

---

## 5. 新增与修改文件清单

### 5.1 新增文件
| 文件 | 阶段 | 说明 |
| :--- | :-: | :--- |
| `src/assets/item_registry.h` / `.cpp` | E0 | `ItemId` / `ItemDef` / `ItemCategory`（81 方块 + Quadral 2D 物品/工具注册） |
| `src/render/icon_atlas.h` / `.cpp` | E0 | CPU 3D 等轴测方块 + 2D 图标烘焙，生成单张 `1024×1024` Vulkan `VkImage` |
| `src/ui/hud_ui.h` / `.cpp` | E1 | 顶部模式切换栏、准星、3D/2D 图标 9 格快捷栏、`E` 键创造模式背包（分类/搜索/拖拽） |
| `src/voxel/player_controller.h` / `.cpp` | E2 | Play 模式 AABB 碰撞、重力、跳跃、水中浮力与双击空格创造飞行 |
| `src/voxel/edit_history.h` / `.cpp` | E3 | `VoxelEditTransaction` 事务聚合与 `Ctrl+Z / Ctrl+Y` 多步撤销/重做栈 |
| `src/voxel/landscape_editor.h` / `.cpp` | E4 | 仿 Unreal Landscape 笔刷（Sculpt / Smooth / Flatten / Paint / 3D Sphere）与浮点高度累加器 |
| `src/ui/editor_ui.h` / `.cpp` | E4 | Edit 模式专用 Landscape 笔刷参数面板与衰减曲线可视化 |

### 5.2 修改文件
| 文件 | 阶段 | 说明 |
| :--- | :-: | :--- |
| `CMakeLists.txt` | E0–E4 | 逐步纳入新增 `.cpp` 文件 |
| `src/render/renderer.h` / `.cpp` | E0, E3 | 持有/上传 `IconAtlas` 并暴露 `VkImageView`/`VkSampler`；升级 `debug_line` 为动态线段批处理 |
| `src/voxel/world.h` / `.cpp` | E3 | 新增 `applyBlockEditsBatch(...)` 批量 CoW 写入与单次去重 urgent remesh；新增 `sampleSurfaceY(wx, wz)` 辅助 |
| `src/ui/debug_ui.h` / `.cpp` | E1 | 移出旧版纯文字 Hotbar 到 `HudUi`，保留 `F1` 调试面板，暴露 `ImGui_ImplVulkan_AddTexture` 生命周期辅助 |
| `src/app/application.h` / `.cpp` | E0–E4 | 管理 `EngineMode (Play/Edit)`、`ItemRegistry`、`HudUi`、`EditorUi`、`PlayerController`、`EditHistory`、`LandscapeEditor` 及全部快捷键绑定 |

---

## 6. 分步实施路线（E0–E4）与验收标准

### Step E0：构建 `ItemRegistry` 与离线 3D/2D `IconAtlas`
1. 实现 `ItemRegistry`：从 `BlockRegistry` 生成 81 个方块物品 + 从 Quadral ZIP 加载 15+ 种 2D 工具/材料 PNG（含缺失兜底）。
2. 实现 `IconAtlas`：CPU 一次性将 `Cube` 方块烘焙为 `64×64` 等轴测 3D 立方体、`CrossQuad` 与 `Tool/Material` 烘焙为 `64×64` 居中 2D 图标，打包成单张 `1024×1024` RGBA8 `VkImage` 上传 GPU。
3. 在 `DebugUi` 初始化后调用 `ImGui_ImplVulkan_AddTexture` 注册 `ImTextureID`（并在 `shutdown()` 时安全注销）。
4. **验收**：Debug & Release `--clean-first` 0 警告；`--validation --smoke-frames 30` 0 Validation 错误/警告；可在 `DebugUi` 临时预览整张 `IconAtlas` 确认 3D 立体方块与 2D 图标清晰锐利。

### Step E1：实现 `HudUi`（3D/2D 图标快捷栏 + `E` 键创造模式背包）
1. 将旧版文字 Hotbar 与准星迁移至独立 `HudUi`，每个槽位渲染 `IconAtlas` 的 3D 立体方块 / 2D 物品图标 + 槽位序号 + 选中高亮框与物品提示条。
2. 实现 `E` 键（`ESC` 可关闭）打开的居中创造模式背包窗口：
   - 5 个分类标签页（`All` / `Terrain` / `Geology & Ores` / `Wood & Flora` / `Building` / `Tools & Items`）+ 实时搜索框；
   - 网格卡片展示每个物品的 3D/2D 图标与悬浮 Tooltip（名称 + `namespacedId`）；
   - 支持**左键点击直接放入当前快捷栏槽位**、**数字键 `1–9` 悬浮直赋槽位**以及 **ImGui 拖拽（Drag & Drop）到任意快捷栏格子 / 快捷栏内部互换**；
   - 打开背包时自动释放鼠标光标，关闭时平滑恢复。
3. **验收**：所有 81 方块呈 3D 立体模型、工具/材料呈 2D 图标；无任何 ImGui `Begin/End` 报错；快捷栏与背包交互流畅。

### Step E2：划分 `Play / Edit` 双模式 + 实现 Play 模式物理碰撞与创造飞行
1. 新增 `EngineMode { Play, Edit }`，顶部居中轻量模式切换条（支持 `F2` 快捷切换）。
2. 实现 `PlayerController`（`0.6 × 1.8` AABB，眼高 `1.62`）：
   - Y → X → Z 分轴扫掠碰撞 + `1/120s` 子步；
   - 重力、跳跃、地面摩擦、水中浮力、未加载区块防坠落保护；
   - **双击空格（`< 0.28s`）**切换行走与创造飞行；
   - Play 模式下放置方块采用完整玩家 AABB 防穿模检测；仅当手中 `ItemKind::Block` 时允许右键放置。
3. Edit 模式切换到自由穿墙飞行相机（无碰撞、不掉血/不受重力）。
4. **验收**：Play 模式落地稳、上 1 格台阶顺畅、贴墙滑动不卡角、双击空格飞行手感接近 MC 创造模式；`--validation --smoke-frames` 0 错误。

### Step E3：批量体素编辑、`Ctrl+Z / Ctrl+Y` Undo/Redo 与动态笔刷预览线框
1. 在 `World` 新增 `applyBlockEditsBatch(...)` 与快速地表高度查询 `findSurfaceY(wx, wz, hintY)`。
2. 实现 `EditHistory`（`Ctrl+Z` 撤销 / `Ctrl+Y` 重做），接入 Play 模式单格编辑并验证与 `.vxr` / `editedChunks` 同步。
3. 将 `Renderer` 的 `debug_line` 扩展为每帧动态线段缓冲区（支持最多 `4096` 顶点），支持同时渲染方块选框与贴地双圆环 / 3D 球框。
4. **验收**：自动化冒烟测试验证批量写入 2000 格体素 + 撤销 + 重做体素 100% 还原；0 Vulkan Validation 错误。

### Step E4：实现 Edit 模式 Landscape 笔刷与 `EditorUi` 工具面板
1. 实现 `LandscapeEditor`：
   - 5 种笔刷：`Sculpt`（抬升/压低）、`Smooth`（平滑）、`Flatten`（拍平）、`Paint`（表层材质刷）、`Sphere`（3D 球体增删）；
   - 浮点高度场累加器（Stroke 级连续浮点缓存）+ 4 种 Falloff 曲线（Smoothstep / Linear / Spherical / Tip）；
   - 每次 Stroke 自动打包为 1 条 `VoxelEditTransaction` 压入 `EditHistory`。
2. 实现 `EditorUi`：
   - Edit 模式下显示于屏幕右侧（与左侧 `F1` Debug 面板互不遮挡），提供工具按钮组、半径/衰减/强度滑条、衰减曲线实时小折线图、Flatten 目标高度锁定/吸取、材质预览（使用当前 Hotbar 选中的方块）以及 Undo/Redo 按钮与计数；
   - 支持 `[` / `]` 快速调半径、`Shift` 反转笔刷、`Ctrl+Z / Ctrl+Y` 撤销重做。
3. **验收**：在真实导入的 Minecraft / Survivalcraft 世界与程序化世界中，用 Sculpt/Smooth/Flatten/Paint/Sphere 流畅塑形并 `Ctrl+Z` 撤销，随后导出到 MC 1.20.1 / SC 2.4 真机验证编辑结果 100% 生效。

---

## 7. 关键避坑清单

1. **ImGui 纹理句柄生命周期**：`ImGui_ImplVulkan_AddTexture` 分配的 `VkDescriptorSet` 在 `DebugUi::shutdown()`（销毁 `ImGui` 上下文与描述符池）之前必须 `vkDeviceWaitIdle` 并调用 `ImGui_ImplVulkan_RemoveTexture`，否则关闭程序会报 Vulkan Validation 泄漏或悬空句柄。
2. **ImGui `BeginChild` 规范**：所有背包滚动网格与列表必须坚持 `if (ImGui::BeginChild(...)) { ... } ImGui::EndChild();`（`EndChild()` 永远在 `if` 外无条件调用）。
3. **Play 模式未加载区块防掉虚空**：切换新世界或长距离传送后首帧，脚下区块可能仍在后台线程生成/加载；`PlayerController` 在所在区块未就绪时必须冻结重力，直到脚下区块可用。
4. **Edit 模式笔刷性能**：严禁在笔刷循环里逐格调用 `World::setBlock()`；每帧拖拽只调用 **1 次** `applyBlockEditsBatch()`，且一个完整 Stroke 合并为 **1 条** Undo 事务。
5. **MSVC + Ninja 头文件追踪**：每次修改 `.h` 文件后务必使用 `cmake --build --preset ... --clean-first` 全量重编。
