# Voxel Engine v3 — Minecraft 批量方块扩展与 BlockState 体系设计（B0–B3）

本文档记录在完成 Axiom 风格编辑器（A0–A4）之后，将引擎升级为支持 **Minecraft 风格多方块状态（BlockState）+ 子体素（1/16 像素级）几何模型 + 300–450 种 Quadral 材质方块 + 全链路 `.litematic` / `.schem` / `.mca` 状态互通** 的完整技术设计与分阶段文件清单。

---

## 1. 核心架构决策

### 1.1 扁平化全局 `BlockStateId`（零区块内存增长）
- 沿用现有 `BlockId = uint16_t`（容量 `0..65,535`）作为 **扁平化 `BlockStateId`**，`ChunkVoxelData::blocks` 维持 `std::array<uint16_t, 32768>`（`64 KB / Chunk`），`World`、`EditHistory`、`VoxelBuffer`、`RegionOps`、异步 CoW 快照与持久化管线无需增加第二套元数据数组。
- 区分逻辑基础类型与具体状态：
  - **默认状态（`def.id == def.baseStateId`）**：代表一个方块家族的逻辑主 ID（如 `Block::OakStairs`、`Block::Torch`、`Block::OakLog`）。`ItemRegistry`（创造背包 / 快捷栏）与基础分类仅展示默认状态，避免状态爆炸污染 UI。
  - **状态变体（`registerStateVariant(baseId, variantDef)`）**：按需扁平展开，例如：
    - `Log / Pillar`：`axis ∈ {Y, X, Z}`（3 状态）
    - `Torch`：`standing` + `wall_torch[facing ∈ {N, E, S, W}]`（5 状态）
    - `Slab`：`type ∈ {bottom, top, double}`（3 状态）
    - `Stairs`：`facing ∈ {N, E, S, W} × half ∈ {bottom, top}`（8 基础状态，转角可在网格期自动咬合或保留显式 `shape`）
    - `Lantern`：`hanging ∈ {false, true}`（2 状态）
    - `Trapdoor / Door / FenceGate`：`facing × half × open`
  - **网格期动态连接（不占静态状态位）**：`Fence` 栅栏横杆、`Wall` 石墙立柱与连接翼、`GlassPane / IronBars` 面板连接均在 `ChunkMesher` 的 `34³` 邻居网格中动态判定，将 400+ 种方块的总状态数控制在 ~3,000–5,000 个（< `uint16_t` 容量的 8%）。

### 1.2 16 字节子体素 `PackedVoxelVertex`（`8B → 16B`）
为支撑 1/16 像素级建筑模型（楼梯、半砖、栅栏、石墙、灯笼、铁栏杆）以及 22.5° 斜插墙火把、子区域 UV 裁剪与 90° 纹理旋转，将顶点格式升级为自然 16B 对齐结构：

| Word | 位分配 | 含义 |
| :--- | :--- | :--- |
| `word0` | `[0..15]` `posX`, `[16..31]` `posY` | 定点子体素局部坐标：`raw = round(x * 64) + 64`，精度 `1/64` 格，覆盖 `[-1.0 .. +33.0]` |
| `word1` | `[0..15]` `posZ`, `[16..18]` `faceDir`, `[19..20]` `ao`, `[21..24]` `flags`, `[25..28]` `light`, `[29..31]` `reserved` | Z 坐标 + 朝向法线 + 4 级 AO + 标志位（AlphaTest / Water / Emissive） + 光照 |
| `word2` | `[0..15]` `uvU`, `[16..31]` `uvV` | 定点精细 UV：`raw = round(u * 256)`，精度 `1/256` 贴图，同时兼容 `0..32` 格 Greedy 平铺与 `1/16` 像素裁剪/旋转 |
| `word3` | `[0..11]` `texLayer`, `[12..17]` `quadW`, `[18..23]` `quadH`, `[24..31]` `tintIdx` | 贴图层（上限 4096）+ Greedy 调试尺寸 + 8-bit 染色预留位 |

- **渲染与性能**：整块实心方块（含横置 `axis=X/Z` 原木）完整保留 2D Greedy Meshing 合并（按 `(texLayer, flags, uvRot, ao)` 合并）；非满块模型经统一 `BlockModel` 盒元生成器输出 `16B` 顶点，同时对外齐平实心邻面执行剔除。
- **显存评估**：640 MB `MegaVertexBuffer` 下单帧仅增约 15 MB（总占用 < 5%），并保持 GPU Indirect Draw 零改动。

### 1.3 统一盒元几何引擎（`BlockModel`）与 `IconAtlas` 扩容
- 新增严格与 Vulkan / GLFW 解耦的 `src/voxel/block_model.h/.cpp`，以类似 Minecraft `models/block/*.json` 的 `{from[0..16], to[0..16], uvCrop, uvRot, tiltAngle}` 盒元描述生成 `ModelQuad` 列表。
- **四处复用，单一真源**：
  1. `ChunkMesher`（主世界 16B 顶点生成 + 贴边面剔除 + 顶点 AO）；
  2. `VoxelBuffer::buildGhostMesh`（全息预览精确呈现楼梯/半砖/墙火把/横原木）；
  3. `HeldItemMesh`（Play 模式右手持有楼梯/半砖显示真实 3D 模型）；
  4. `IconAtlas`（从 `1024×1024 / 256槽` 扩容至 **`2048×2048 / 1024槽`**，按盒元烘焙 3D 缩略图）。

### 1.4 交互、对称、蓝图与 MC 互通
- `BlockRegistry` 原生提供 `rotateStateY90(id, turns)`、`mirrorState(id, axis)`、`findStateVariant(baseId, props)`、`formatStateString(id)` 与 `findByStateString(str)`。
- 剪贴板旋转/镜像（A2）、全局对称系统（A4）以及 `.vxstruct` / `.schem` / `.litematic` / `.mca` 编解码统一调用上述接口，确保旋转或导入复杂建筑时每个楼梯、火把与横梁朝向全部精确保真。

---

## 2. 分阶段实施路线（B0–B3）

### Phase B0：BlockState 底座 + 16B 子体素网格管线 + IconAtlas 扩容
- **核心目标**：打通端到端 BlockState 存储、16B 子体素渲染、统一 `BlockModel`、2048px 图标图集及首批真实状态方块。
- **交付内容**：
  1. `PackedVoxelVertex`（16B）+ `shaders/voxel.vert` + `Renderer` 顶点输入升级；
  2. `BlockRegistry` 扁平状态系统（`BlockStateProps`、`baseStateId`、`faceUvRot`、`registerStateVariant`、`findStateVariant`、`rotateStateY90`、`mirrorState`、`formatStateString`/`findByStateString`）；
  3. `src/voxel/block_model.h/.cpp` 盒元几何生成器（`Slab`、`Stairs`、`Torch` 直立与 22.5° 墙插）；
  4. `ChunkMesher`、`VoxelBuffer::buildGhostMesh`、`HeldItemMesh`、`IconAtlas`（`2048×2048`, `1024` 槽 + 3D 盒元烘焙）全量接入；
  5. 首批实装状态方块：6 种原木 `axis=Y/X/Z`、`Torch` 直立+四向斜插墙火把、4 组建筑楼梯与半砖（`Oak` / `Spruce` / `Cobblestone` / `StoneBrick`）；
  6. Play 模式智能放置方向（原木贴面定轴、火把贴墙斜插、半砖上下半与双半砖合并、楼梯按视线与上下半正倒放置）；
  7. `VoxelBuffer` 旋转/镜像、`SymmetryState` 对称展开、`BlueprintCodec` 与 `MinecraftAnvilCodec` / `SchematicCodec` 接入首批状态映射。

### Phase B1：完整建筑形态 + 动态邻居连接 + 子体素碰撞
- **核心目标**：补齐古建/现代建筑核心非满块形态与顺滑物理手感。
- **交付内容**：
  1. `BlockModel` 与 `ChunkMesher` 扩展：楼梯内外转角自动咬合（`InnerLeft/Right`、`OuterLeft/Right`）、`Fence` 栅栏、`Wall` 石墙、`GlassPane / IronBars`、`Trapdoor` 活板门、`Door` 门、`FenceGate`、`Lantern / SoulLantern`（直立/吊挂）、`Chain`（3 轴）、`Carpet`、`Ladder`（4 向）；
  2. Play 模式右键切换门/活板门/栅栏门开关；
  3. `PlayerController` 子体素碰撞盒（支持无跳跃顺滑走上楼梯与下半砖，避免栅栏/石墙卡顿）；
  4. `raycastVoxelDDA` 子体素精确定位（`hitFrac` 精确命中小碰撞体）。

### Phase B2：材质家族生成器批量扩充 300–450 种 Minecraft 方块（Quadral 自动贴图）
- **核心目标**：以数据化/家族模板方式低冗余批量扩展方块库，自动绑定 Quadral 资源包贴图。
- **交付内容**：
  1. 新增 `src/assets/mc_block_catalog.h/.cpp` 材质家族生成器：
     - **9 大木系家族**（Oak / Spruce / Birch / Jungle / Acacia / DarkOak / Mangrove / Cherry / Bamboo）：`Log` / `StrippedLog` / `Wood` / `Planks` / `Stairs` / `Slab` / `Fence` / `FenceGate` / `Trapdoor` / `Door`；
     - **18+ 石材砖瓦家族**（Stone / Cobble / MossyCobble / StoneBricks / MossyStoneBricks / Cracked / SmoothStone / PolishedGranite/Diorite/Andesite / DeepslateBricks/Tiles / Bricks / MudBricks / Sandstone / RedSandstone / Quartz / Prismarine / Blackstone / NetherBricks / CutCopper）：`Block` / `Stairs` / `Slab` / `Wall`；
     - **16 色装饰家族**：`Wool` / `Carpet` / `Concrete` / `Terracotta` / `StainedGlass` / `StainedGlassPane`；
     - **照明与古建装饰件**：`Lantern` / `SoulLantern` / `Chain` / `IronBars` / `SeaLantern` / `Shroomlight` / `Ladder` / `HayBale` / `Barrel` / `Chiseled` 等；
  2. 创造背包扩展分类标签（`Building / Stairs & Slabs / Fences & Walls / Wood & Flora / Colors / Lighting & Decor`）与中文/英文关键词搜索。

### Phase B3：完整 MC 1.20.1 状态双向互通与古建 `.litematic` 无损闭环（已完成）
- **核心目标**：实现复杂 Minecraft `.litematic` / `.schem` / `.mca` 建筑的高保真导入导出。
- **交付内容**：
  1. `MinecraftAnvilCodec` 全量属性解析与反写（`facing`、`half`、`type`、`axis`、`shape`、`open`、`in_wall`、`hanging`、`north/east/south/west`、`up`、`persistent`/`distance`、`level`、`lit`、`snowy`、`waterlogged`、`wall_torch` 等），支持基于 6 邻居的动态属性导出与跨 32³ 区块边界缓存采样（`CachedExportWorldSampler`）；
  2. `SchematicCodec`（`.schem` v2/v3 与 `.litematic` v6）完整邻居感知 `Properties` 导出、去重与导入统计修复；
  3. `.vxstruct` 状态串全量兼容与旧存档无损迁移；
  4. 全量校验 **1,378 / 1,378 BlockState 1:1 MC 往返**，以及实测古建 `湖中建筑2亭1阁楼.litematic`（`73×37×132`, `15,920` 方块, `99.11%` 映射率）经 `.litematic` / `.schem` / `.vxstruct` / 90° 旋转 / X 镜像 / 多区块 `.mca` 导出与重导入全部 **0 偏差无损闭环**。

---

## 3. 完整文件清单（B0–B3）

### 新增文件
| 阶段 | 文件路径 | 核心职责 |
| :--- | :--- | :--- |
| **B0** | `src/voxel/block_model.h/.cpp` | 统一 1/16 盒元几何生成器（Slab / Stairs / Torch / WallTorch 及后续扩展） |
| **B2** | `src/assets/mc_block_catalog.h/.cpp` | Minecraft 材质家族批量方块注册与 Quadral 贴图自动绑定表 |

### 修改既有文件
| 阶段 | 文件路径 | 修改要点 |
| :--- | :--- | :--- |
| **B0** | `src/core/types.h` | `PackedVoxelVertex` 从 8B 升级为 16B 定点子体素 + 精细 UV 格式 |
| **B0** | `shaders/voxel.vert` | 解包 16B `inWord0..3` 子体素坐标与精细 UV |
| **B0** | `src/render/renderer.cpp` | `createVoxelPipelines` 绑定 4 个 `R32_UINT` 顶点属性 |
| **B0** | `src/assets/block_registry.h/.cpp` | 扁平 `BlockStateProps`、变体注册、状态旋转/镜像、状态串解析与格式化 |
| **B0** | `src/assets/texture_pack.cpp` | 注册首批状态方块（横置原木、斜插墙火把、4 组楼梯与半砖）并自动派生变体 |
| **B0** | `src/assets/item_registry.cpp` | 仅将 `isDefaultState()` 纳入创造背包与快捷栏，支持 `1024` 槽图标映射 |
| **B0** | `src/render/icon_atlas.h/.cpp` | 扩容至 `2048×2048 (1024 槽)`，支持按 `BlockModel` 烘焙 3D 楼梯/半砖缩略图 |
| **B0** | `src/render/held_item_mesh.cpp` | 支持按 `BlockModel` 构建手持 3D 楼梯/半砖模型 |
| **B0** | `src/voxel/chunk_mesher.cpp` | 接入 16B 顶点、`faceUvRot` Greedy 合并与 `BlockModel` 非满块网格化 |
| **B0** | `src/voxel/editor/voxel_buffer.cpp` | `buildGhostMesh` 接入 `BlockModel`；`rotateY90`/`flipAxis` 同步变换方块状态 |
| **B0** | `src/voxel/editor/symmetry.cpp` | 镜像 / 4x 旋转对称同步翻转 `BlockState` 朝向 |
| **B0** | `src/io/blueprint_codec.cpp` | `.vxstruct` 调色板支持完整状态串读写（向后兼容旧文件） |
| **B0** | `src/io/mc_anvil_codec.h/.cpp` | `mapMinecraftBlockState` / `toMinecraftBlockName` 支持 B0 首批完整状态映射 |
| **B0** | `src/app/application.cpp` | Play 模式智能放置方向（原木轴向、墙火把、上下/双半砖、正倒楼梯） |
| **B1** | `src/voxel/player_controller.cpp`、`src/voxel/raycast.h/.cpp` | 子体素 AABB 碰撞与楼梯/半砖平滑攀爬 |
| **B2** | `src/ui/hud_ui.cpp` | 创造背包分类页签扩充与快速检索 |
| **B3** | `src/io/schematic_codec.cpp`、`src/io/mc_anvil_codec.cpp` | 全量 MC 1.20.1 方块状态 `Properties` 双向序列化 |

---

## 4. 各阶段验收标准
1. **架构约束**：`src/voxel/` 与 `src/assets/` 严格保持零 Vulkan / GLFW 依赖。
2. **编译质量**：Windows Debug & Release（`/W4 /permissive- /source-charset:utf-8`）经 `--clean-first` 全量重编满足 **0 警告**。
3. **运行时稳定性**：`--validation --no-save --smoke-frames 30` 满足 **`validationErrors=0, validationWarnings=0`**。
4. **单元测试覆盖**：每阶段均配套独立 CPU 单元测试（B0 覆盖 16B 顶点定点编解码、状态注册/查询/旋转/镜像/状态串解析、`BlockModel` 盒元生成、`ChunkMesher` + `GhostMesh` 子体素输出与 `.vxstruct`/`.schem`/`.litematic` 状态无损往返）。
