# 04 - 多线程区块系统与基础地形生成

## 1. 区块尺寸与内存布局

采用 **`32 × 32 × 32`** 立方体区块（`CHUNK_SIZE = 32`，`CHUNK_VOLUME = 32768`）：

```cpp
constexpr int CHUNK_SIZE   = 32;
constexpr int CHUNK_VOLUME = CHUNK_SIZE * CHUNK_SIZE * CHUNK_SIZE; // 32768

// 线性索引采用 Y-Z-X 或 X-Z-Y 均可；推荐 X 最内层方便水平扫描：
// index(x, y, z) = x + (z << 5) + (y << 10)
struct ChunkVoxelData {
    std::array<BlockId, CHUNK_VOLUME> blocks{}; // 64 KB (uint16_t * 32768)
    uint32_t nonAirCount = 0;                   // == 0 时整块跳过 Meshing 和绘制！
};
```

**选择 `32×32×32` 的核心收益**：
1. 单块体素数据恰好 **64 KB**，遍历建网格时极度缓存友好；
2. 垂直方向也分块（例如世界高度 `y ∈ [-64, 192]` 即 8 层 Chunk），高空纯空气区块 `nonAirCount == 0`，建网格耗时接近 **0 µs**，也不会占用 GPU 显存；
3. 视锥剔除粒度更细，地下被山体遮挡或高空不在视野内的区块直接剔除。

---

## 2. 区块生命周期状态机

每个 `ChunkSlot` 由主线程在 `World` 中统一管理其状态迁移（Worker 不直接修改 `World` 容器）：

```mermaid
stateDiagram-v2
    [*] --> QueuedGen : 进入加载半径
    QueuedGen --> Generating : 线程池领取任务
    Generating --> Generated : 地形结果回传主线程
    Generated --> QueuedMesh : 6个直接邻居均 >= Generated
    QueuedMesh --> Meshing : 线程池领取快照任务
    Meshing --> PendingUpload : CPU顶点流回传主线程
    PendingUpload --> Ready : 主线程分帧上传至GPU
    Ready --> Dirty : 方块修改 / 邻居刚完成生成
    Dirty --> QueuedMesh : 下一帧重新派发网格任务
    Ready --> [*] : 超出卸载半径（GPU缓冲延迟回收）
```

> **边界细节**：只有当一个区块和它的 **6 个正交邻居**（`±X, ±Y, ±Z`）都至少处于 `Generated` 状态时，才允许进入 `QueuedMesh`。这保证区块边界的邻面剔除和顶点 AO 一次性算准，不会出现区块接缝处的破面或黑边。
> （对于世界最顶层或最底层的垂直边界，超出世界高度范围视为 `Air` / `Bedrock`，直接视作邻居已就绪。）

---

## 3. 线程池与零锁并发架构

### 3.1 优先级任务队列（`jobs/ThreadPool`）
- Worker 线程数：`std::max(1u, std::thread::hardware_concurrency() - 2)`（为主线程与驱动留出 2 个逻辑核，避免抢占帧提交导致掉帧）。
- 任务带优先级 `int32_t priority`：
  - **高优先级**：`Meshing`（尤其是靠近摄像机或玩家刚改动方块的区块），越近优先级越高；
  - **普通优先级**：`TerrainGen`，按到摄像机的切比雪夫/欧氏距离平方升序排列。
- 支持**世代号（Generation / Ticket）丢弃**：若玩家快速飞行离开，区块已被卸载，Worker 算完回传时主线程检查区块是否仍在活跃表中且版本号匹配，不匹配则直接丢弃结果。

### 3.2 零锁邻居快照（`34 × 34 × 34` Padding Volume）
这是避免多线程死锁与锁争用的关键设计：
- 每个区块的 `ChunkVoxelData` 用 `std::shared_ptr<const ChunkVoxelData>` 存储（地形生成完即不可变；未来玩家挖方块时采用 Copy-on-Write 或仅在主线程独占修改后再重新分享快照）。
- 主线程派发 Meshing 任务时，把中心块与 6 个邻居的 `shared_ptr`（共 7 个指针）打包进 `MeshJobInput`（对于顶点 AO，还需要 12 条边和 8 个角的邻居共最多 26 个邻居；或者为了极致简洁，打包 `3×3×3` 共 27 个 `shared_ptr`，拷贝 27 个指针只需几十纳秒！）。
- Worker 拿到后，在线程本地复用一块 `thread_local std::array<BlockId, 34*34*34>` 缓冲，把中心 `32³` 和四周 1 格边界填入，随后整个 Meshing 过程**零哈希查找、零指针跳转、零互斥锁**，全在连续数组上顺序跑完。

### 3.3 主线程分帧上传预算（防止卡顿）
Worker 线程完成后将 `MeshJobOutput`（包含 `opaqueVertices`、`waterVertices`）推入并发完成队列。主线程每帧执行：
1. 限制每帧 GPU 上传上限：`MAX_UPLOADS_PER_FRAME = 12` 且累计拷贝耗时 `< 2.5 ms`。
2. 使用预分配的环形 **Staging Buffer**（例如 16~32 MB，持久映射 `VMA_ALLOCATION_CREATE_MAPPED_BIT`），将顶点数据 `memcpy` 进去，录制 `vkCmdCopyBuffer` 到每个区块专属的 `DEVICE_LOCAL` 顶点缓冲。
3. 当某区块被重新网格化或卸载时，旧的 `VkBuffer` 不立即 `vkDestroyBuffer`，而是推入当前 `FrameData::pendingDestroys`，等待 `MAX_FRAMES_IN_FLIGHT` 帧后 GPU 执行完毕再安全释放。

---

## 4. 网格构建算法（Meshing）

### 4.1 v1 第一阶段：邻面剔除 + 4 级顶点 AO
对 `x, y, z ∈ [0, 31]` 中的每个非空体素，检查 6 个方向：
1. 根据 `BlockRegistry` 规则判断该面是否可见；
2. 若可见，计算该面 4 个顶点的 AO 值（`0..3`）：
   对于面上的每个顶点，检查该顶点所在平面外侧的 3 个邻居方块（`side1`, `side2`, `corner`，判断 `castsAO`）：
   ```cpp
   uint8_t computeVertexAO(bool side1, bool side2, bool corner) {
       if (side1 && side2) return 0; // 两边都被挡住，角落完全遮蔽
       return static_cast<uint8_t>(3 - (side1 + side2 + corner));
   }
   ```
3. **关键：解决 AO 插值各向异性（Quad 对角线翻转）**：
   一个 Quad 的 4 个顶点 `v0, v1, v2, v3` 有两种三角剖分方式：`(0,1,2, 2,3,0)` 或 `(1,2,3, 3,0,1)`。
   - 若 `ao0 + ao2 > ao1 + ao3`：按正常顺序 `(v0, v1, v2, v3)` 写入顶点；
   - 否则：旋转一格按 `(v1, v2, v3, v0)` 写入顶点！
   - 这样做既**完全消除 AO 暗角锯齿失真**，又能继续复用**同一份静态 Index Buffer**（无需改变索引模式）。

### 4.2 v1 进阶优化（M4 可选）：Greedy Meshing
在面剔除和 AO 稳定后，按 6 个面方向分别对 `32×32` 切片执行 2D 贪心合并：
- 合并条件：相邻单元格具有相同的 `(texLayer, flags, ao0, ao1, ao2, ao3)`；
- 生成的矩形直接将宽、高写入 `PackedVoxelVertex::word1` 的 `quadWidth` / `quadHeight`，Shader 无需改动即可平铺贴图。
- 实测在普通起伏地形中，可将面数减少 **60%–80%**。

---

## 5. 基础地形生成（`FastNoiseLite`）

纯函数设计：`generateChunk(ChunkCoord coord, const TerrainParams& params)`，完全无状态、可任意并发。

### 5.1 垂直世界范围（v1）
- 世界高度：`y ∈ [0, 191]`（即 `chunkY ∈ [0, 5]`，共 6 层垂直区块，加载半径 8 时水平 `17×17×6 ≈ 1734` 个区块，实际大部分高空为空块）。
- 海平面：`SEA_LEVEL = 62`。

### 5.2 噪声层叠加方案
每列 `(worldX, worldZ)` 先计算 2D 表面高度与群系（每个区块只算 `32×32 = 1024` 次，极快）：
1. **大陆度（Continentalness）**：低频 OpenSimplex2 FBM（`freq = 0.0018, octaves = 4`），映射到基准高度 `36..118`，并用分段样条/平滑曲线拉出海洋盆地、平坦平原与陡峭山脉。
2. **地表细节（Detail）**：中频 FBM（`freq = 0.008, octaves = 3`），叠加上下 `±10` 格起伏。
3. **温度 & 湿度（Biome）**：两组超低频 Simplex 噪声（`freq = 0.0012`）：
   - `temp > 0.45 && moisture < -0.1` → **沙漠（Desert）**（表层 4 格 Sand）
   - `temp < -0.35 || surfaceY > 105` → **雪地/高山（Snowy）**（表层 SnowGrass / 高处 Snow）
   - 其余 → **平原/森林（Plains / Forest）**（表层 Grass + 3 格 Dirt）
4. **地表与地下分层填充**：
   - `y == 0`：`Bedrock`；`y ∈ [1, 3]` 按确定性哈希随机混入 `Bedrock`；
   - `y < surfaceY - 3`：`Stone`（利用 3D 噪声在低海拔点缀 `CoalOre` / `IronOre`）；
   - `surfaceY - 3 <= y < surfaceY`：`Dirt`（沙漠为 `Sand`，水下为 `Sand/Gravel/Clay`）；
   - `y == surfaceY`：高于海平面 `SEA_LEVEL + 2` 用群系表层，海平面附近 `SEA_LEVEL - 2 .. SEA_LEVEL + 2` 生成沙滩 `Sand`；
   - `surfaceY < y <= SEA_LEVEL`：填充 `Water`。
5. **可选 3D 洞穴雕刻**：在 `y ∈ [8, surfaceY - 4]` 区间采样 3D OpenSimplex2（或双噪声 Spaghetti Caves `n1*n1 + n2*n2 < threshold`），满足阈值则挖空为 `Air`（海平面附近避开防止海水灌洞，v1 保持干净）。
6. **确定性简易橡树（v1 不跨区块版）**：
   - 仅在 `x, z ∈ [2, 29]`（留 2 格树冠安全边距，避免跨区块截断）且为草地/森林群系时，用 `(worldX, worldZ, seed)` 哈希 + 局部最大值检验决定是否生成一棵 4–6 格高的橡树（`OakLog` 树干 + `5×5×2` 和 `3×3×2` 的 `OakLeaves` 树冠）。
   - 因为检查了局部边距，整个树完全落在本区块内，多线程零依赖；v2 再引入跨区块的 `Decorating` 阶段支持大树与建筑。

---

## 6. 流式加载与卸载策略

- 配置参数：`renderDistance`（水平半径，默认 `8`，可在 ImGui 调 `4..24`）、`unloadMargin = 2`（防止玩家在区块边界来回走动导致频繁加载/卸载抖动）。
- 每帧主线程检测摄像机所在 `ChunkCoord`：
  - 将距离 ≤ `renderDistance` 且未加载的区块加入生成队列；
  - 将距离 > `renderDistance + unloadMargin` 的区块从世界表移除，并将其 GPU 缓冲推入 `pendingDestroys`；
  - 对未开始执行的队列任务定期重算优先级（当玩家移动超过 1 个区块时）。
