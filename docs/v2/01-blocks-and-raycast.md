# v2 / 01 - 方块系统扩容、高度对齐与 3D DDA 射线交互（M5）

## 1. 世界高度对齐至 Minecraft 1.18+（`y ∈ [-64, 319]`）

v1 中世界高度为 `chunkY ∈ [0, 5]`（`y ∈ [0, 191]`）。为实现与 Minecraft 1.20.1 主世界 **1:1 垂直无缝对齐**，M5 将世界高度升级为：

- `minChunkY = -2`，`maxChunkY = 11`（共 **14 层** `32³` 区块，世界高度 `y ∈ [-64, 319]` = **384 格**）；
- **垂直稀疏优化**：由于 `World` 在 `nonAirCount == 0` 时自动跳过高空区块，且 `TerrainGenerator::generateChunk` 有 `baseY > maxColumnTop + 10` 快速返回路径，扩展至 384 格高度对高空纯空气层的 CPU/显存开销几乎为 0；
- **地下深板岩层（`y < 0`）**：
  - `y == -64`：`Bedrock`；`y ∈ [-63, -60]`：随机混入 `Bedrock`；
  - `y ∈ [-59, -1]`：主体岩石由 `Stone` 过渡为 `Deepslate`（`y ∈ [-4, 4]` 之间按确定性噪声平滑混合），点缀 `Tuff`、深板岩矿石（`DeepslateCoalOre / DeepslateIronOre / DeepslateGoldOre / DeepslateDiamondOre / DeepslateRedstoneOre / DeepslateLapisOre`）及低海拔熔岩湖（`y <= -54` 的洞穴底部填充 `Lava`）；
  - `y >= 0`：保持 `Stone` 并混入 `Granite / Diorite / Andesite` 岩脉与 `Coal / Iron / Copper / Gold` 矿石。

---

## 2. 扩容后的方块注册表（`BlockRegistry`）

### 2.1 数据结构升级

为支持跨游戏导入/导出与非立方体植被（花草/火把），升级 `BlockDef`：

```cpp
enum class BlockShape : uint8_t {
    Cube = 0,   // 标准 1x1x1 立方体（参与 Greedy Meshing）
    CrossQuad   // 两条 45° 对角交叉面（矮草、花朵、甘蔗、火把；不参与邻面遮挡与 Greedy 合面）
};

struct BlockDef {
    BlockId                 id          = Block::Air;
    std::string             name;           // 人类可读显示名，如 "Oak Planks"
    std::string             namespacedId;   // 规范化 ID，如 "minecraft:oak_planks"（用于存档与 MC 映射）
    BlockRenderLayer        renderLayer = BlockRenderLayer::None;
    BlockShape              shape       = BlockShape::Cube;
    bool                    isSolid     = false; // 阻挡相邻实心面
    bool                    castsAO     = false; // 对周边顶点产生 AO 遮蔽
    bool                    selectable  = true;  // 是否可被 DDA 射线选中（Air/Water/Lava 默认为 false）
    uint8_t                 emission    = 0;     // 预留自发光等级（Glowstone/Lava/Torch = 15，着色器提亮）
    std::array<uint16_t, 6> faceLayers{};        // +X, -X, +Y, -Y, +Z, -Z 对应的 Texture2DArray 层号
};
```

- `BlockRegistry` 内部维护 `std::unordered_map<std::string, BlockId> m_idByNamespace` 实现 `O(1)` 双向查找：
  - `findByNamespace("minecraft:deepslate") -> std::optional<BlockId>`
  - `get(id).namespacedId -> "minecraft:deepslate"`

### 2.2 v2 核心方块清单（64+ 种，全部贴图已在 Quadral ZIP 中核验存在）

| 分组 | 方块列表（`namespacedId` 均以 `minecraft:` 为前缀） | Quadral 贴图与特殊处理说明 |
| :--- | :--- | :--- |
| **基础地形 (10)** | `air`, `bedrock`, `stone`, `dirt`, `grass_block`, `podzol`, `mycelium`, `sand`, `red_sand`, `gravel` | `grass_block` 沿用 v1 着色合成；`podzol` 用 `podzol_top/side`；`mycelium` 用 `mycelium_top/side` |
| **岩石与地质 (10)** | `deepslate`, `cobbled_deepslate`, `granite`, `diorite`, `andesite`, `tuff`, `calcite`, `clay`, `mud`, `moss_block` | 均已验证 `16×16` 存在（`deepslate` 6 面统一用 `deepslate.png`） |
| **冰雪与流体 (5)** | `snow_block`, `grass_block_snow`(雪草), `ice`, `packed_ice`, `water`, `lava` | `water_still.png`/`lava_still.png` 竖条裁首帧；`ice`/`water` 为 `Transparent`；`lava` 设 `emission=15` |
| **矿石 (12)** | `coal_ore`, `iron_ore`, `copper_ore`, `gold_ore`, `redstone_ore`, `lapis_ore`, `diamond_ore`, `emerald_ore` 及对应 `deepslate_*_ore` | 全部 14 张矿石 PNG 均已核验存在 |
| **木材与树叶 (18)** | 6 树种（`oak`, `birch`, `spruce`, `jungle`, `acacia`, `dark_oak`）各自的 `*_log`、`*_leaves`、`*_planks` | 树叶全部按群系色做灰度着色（桦树/云杉/丛林略作色差区分），`AlphaTest` 渲染 |
| **建筑与功能 (11)** | `cobblestone`, `stone_bricks`, `bricks`, `sandstone`, `terracotta`, `obsidian`, `netherrack`, `glass`, `glowstone`, `bookshelf`, `crafting_table`, `furnace`, `tnt`, `cactus` | `glass` 用 `AlphaTest`（透明镂空、不遮挡邻居实心面）；`crafting_table / furnace / tnt / sandstone / cactus` 均按顶/底/侧面分别映射 |
| **十字植被 (`CrossQuad`, 7)** | `short_grass`, `poppy`, `dandelion`, `blue_orchid`, `oxeye_daisy`, `sugar_cane`, `torch` | `short_grass` / `sugar_cane` 乘草地绿着色；渲染时输出 4 张双面交叉斜 Quad（或关闭背面剔除输出 2 张），`AlphaTest` 裁剪 |

### 2.3 `CrossQuad` 网格与着色支持

- 在 `ChunkMesher` 中，遇到 `BlockShape::CrossQuad` 时不走 `32×32` 贪心合面，直接向 `opaqueVertices` 输出两条对角斜穿方块中心的双面矩形（4 个 Quad，共 16 顶点，UV 固定 `0..1`，法线给 `PosY` 获得明亮均匀受光，AO 给 `3`）；
- 为防斜向顶点被 6-bit 整数局部坐标卡死在方块角点，直接用方块对角顶点 `(x, y, z) -> (x+1, y+1, z+1)` 和 `(x+1, y, z) -> (x, y+1, z+1)` 即可完全复用现有 8-byte `PackedVoxelVertex`（无需任何顶点格式改动！）。
- 自发光块（`Lava / Glowstone / Torch`）：利用 `PackedVoxelVertex::word1` 预留的 `[28..31] lightLevel` 或 `flags bit2 (VERTEX_FLAG_EMISSIVE)`，在 `voxel.vert` 中对自发光面强制 `outShade = 1.0`。

---

## 3. 3D Amanatides & Woo DDA 射线拾取

新建 `src/voxel/raycast.h` / `src/voxel/raycast.cpp`：

```cpp
struct RaycastHit {
    bool       hit        = false;
    glm::ivec3 blockPos   = { 0, 0, 0 }; // 命中的方块世界整数坐标
    glm::ivec3 faceNormal = { 0, 0, 0 }; // 命中的面法线（放置方块位置 = blockPos + faceNormal）
    BlockId    blockId    = Block::Air;
    float      distance   = 0.0f;
};

using BlockQueryFn = std::function<BlockId(const glm::ivec3&)>;

RaycastHit raycastVoxelDDA(const glm::vec3&     origin,
                           const glm::vec3&     direction,
                           float                maxDistance,
                           const BlockQueryFn&  getBlock,
                           const BlockRegistry& registry,
                           bool                 includeFluids = false);
```

### 算法步骤（零漏检、精确法线）
1. 归一化 `dir`，初始化当前整数体素 `voxel = floor(origin)`；
2. 计算步进方向 `step = sign(dir)`（`±1`），以及沿各轴穿越一个完整单位格的距离 `tDelta = abs(1.0f / dir)`（若某分量 `|dir| < 1e-7` 则 `tDelta = +INF`）；
3. 计算到第一个体素边界的参数距离 `tMax`：
   - 若 `dir.x > 0`：`tMax.x = (floor(origin.x) + 1.0f - origin.x) * tDelta.x`
   - 若 `dir.x < 0`：`tMax.x = (origin.x - floor(origin.x)) * tDelta.x`
4. 循环直到 `t > maxDistance`：
   - 比较 `tMax.x`, `tMax.y`, `tMax.z` 取最小者对应轴推进 1 格：`voxel[axis] += step[axis]`，`t = tMax[axis]`，`tMax[axis] += tDelta[axis]`，记录 `lastNormal = -step[axis]`；
   - 查询 `BlockId id = getBlock(voxel)`，若命中 `id != Air` 且满足 `selectable`（或 `includeFluids`），立即返回 `RaycastHit`！

---

## 4. 方块实时破坏 / 放置与零延迟重建

### 4.1 Copy-on-Write 线程安全修改（`World::setBlock`）
由于 Worker 线程只持有 `std::shared_ptr<const ChunkVoxelData>` 的只读快照：
1. `World::getBlock(ivec3 worldPos)`：`floorDiv(worldPos, 32)` 查 `m_slots`，命中则返回体素值，否则返回 `Block::Air`；
2. `World::setBlock(ivec3 worldPos, BlockId newId)`（仅在主线程调用）：
   - 定位目标区块 `coord` 与局部坐标 `(lx, ly, lz)`；若区块尚未生成完成则返回 `false`；
   - 若旧值等于 `newId` 直接返回 `false`；
   - **Copy-on-Write**：`auto next = std::make_shared<ChunkVoxelData>(*slot.voxels);`（64 KB 拷贝约 3 µs），调用 `next->set(lx, ly, lz, newId)`，将 `slot.voxels = std::move(next)` 并置 `slot.dirtyOnDisk = true`；
   - 收集需要重建的区块列表：必定包含 `coord`；若 `lx == 0` 加入 `coord + (-1,0,0)`，`lx == 31` 加入 `coord + (+1,0,0)`，Y/Z 轴同理；若位于棱/角边界（两个或三个轴同时为 `0` 或 `31`），同时把对应的对角邻块加入以刷新 AO；
   - **0 帧延迟策略**：对本次交互直接命中的区块（`coord` 以及最多 3 个正交面邻块），若当前帧同步耗时允许（Release 下每个仅 ~0.2 ms），可直接在主线程用最新快照立即 `buildChunkMesh` 并塞入当帧 Staging Buffer 上传（保证左键敲下去的**同一帧**方块立刻消失！）；或者推入 `PRIORITY_URGENT = 2'000'000` 优先级队列下一帧瞬间刷新。推荐**主线程即时重建当前块 + 异步最高优先级重建邻块**。

### 4.2 选中框线框、准星与操作映射
- **选中框渲染管线**：新增 `shaders/debug_line.vert` + `shaders/debug_line.frag`（`VK_PRIMITIVE_TOPOLOGY_LINE_LIST`、深度测试 ON 深度写入 OFF、Push Constant 传 `vec4 blockMin + vec4 color`），围绕 `hit.blockPos` 绘制 12 条边（24 顶点，略向外扩 `0.004f` 避免与方块表面 Z-fighting）；
- **操作映射**：
  - **`Tab` 锁定鼠标（游玩态）**：左键破坏、右键放置（放置前做简单防卡死校验：不允许放在摄像机自身半径 `0.35` 格包围盒内）、中键吸管、滚轮或数字键 `1–9` 切换快捷栏；
  - **鼠标解锁（调试态）**：保持右键拖动旋转视角与操作 ImGui 面板，不误触破坏/放置；
- **轻量 HUD**：屏幕中央用 `ImGui::GetForegroundDrawList()` 绘制简洁白色十字准星，屏幕底部绘制半透明快捷栏（显示槽位 1–9 的方块名与当前选中高亮，并支持在 ImGui 方块选择器中自定义任意已注册方块进快捷栏）。
