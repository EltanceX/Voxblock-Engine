# v2 / 03 - 区块持久化存档与可扩展多体素游戏编解码架构（M7）

## 1. 面向多体素游戏的可扩展架构（`src/io/`）

除 Minecraft 1.20.1 外，v2 明确要求**为未来导入/导出更多体素游戏存档（如 Luanti/Minetest、MagicaVoxel `.vox`、Litematica `.litematic`、Vintage Story 等）预留干净架构**。

核心思想是把“体素世界 I/O”解耦为 **3 层**：

```mermaid
flowchart LR
    Engine["引擎核心 World (32×32×32 BlockId)"] <--> Persistence["WorldPersistence (异步I/O + 脏区块队列)"]
    Persistence <--> Codec["IVoxelWorldCodec 统一抽象接口"]
    Codec --> Native["NativeRegionCodec (.vxr 原生区域格式)"]
    Codec --> MC["MinecraftAnvilCodec (MC 1.18–1.21 .mca + NBT)"]
    Codec -.v3 预留.-> Vox["MagicaVoxelCodec (.vox)"]
    Codec -.v3 预留.-> Minetest["LuantiCodec (SQLite/MapBlock)"]
    Codec -.v3 预留.-> Schem["LitematicaCodec (.litematic)"]
```

### 1.1 规范化方块抽象与映射器（`src/io/block_codec.h`）
不同体素游戏的方块 ID 命名体系不同（如 MC 用 `minecraft:oak_planks`，Minetest 用 `default:wood`，MagicaVoxel 用调色板 RGB）。统一通过 `BlockMapper` 桥接：
- 每个外部格式提供一份独立的 `BlockMappingTable`（`externalName <-> engineNamespacedId` + 未知方块回退策略）；
- 引擎内部 `NativeRegionCodec` 直接存储 `engineNamespacedId` 调色板，不依赖硬编码枚举整数，未来增删方块永不破坏旧存档兼容性！

### 1.2 统一编解码接口（`src/io/world_codec.h`）

```cpp
struct WorldMetadata {
    std::string           worldName    = "New World";
    std::string           sourceFormat = "voxel_native"; // 标识来源格式
    int                   seed         = 1337;
    int                   minChunkY    = -2;  // y = -64
    int                   maxChunkY    = 9;   // y = 319 (12 layers x 32 = 384)
    glm::vec3             spawnPos     = { 16.0f, 96.0f, 16.0f };
    int64_t               lastPlayedTs = 0;
    // 可选：记录原外部存档根目录，支持非破坏性回写导出
    std::filesystem::path sourceArchiveDir;
};

struct CodecCapabilities {
    bool canRead       = true;
    bool canWrite      = true;
    bool supportsPatch = false; // 是否支持在原存档基础上增量回写
};

struct ImportExportStats {
    uint32_t chunksProcessed  = 0;
    uint32_t chunksSkipped    = 0;
    uint64_t blocksMapped     = 0;
    uint64_t blocksUnmapped   = 0;
    float    elapsedMs        = 0.0f;
    std::vector<std::pair<std::string, uint64_t>> topUnmappedNames;
};

class IVoxelWorldCodec {
public:
    virtual ~IVoxelWorldCodec() = default;

    virtual std::string       formatId() const = 0;
    virtual std::string       displayName() const = 0;
    virtual CodecCapabilities capabilities() const = 0;

    // 自动探测某目录/文件是否属于该格式（方便未来的通用“导入存档”入口）
    virtual bool probePath(const std::filesystem::path& path) const = 0;

    virtual bool open(const std::filesystem::path& path,
                      const BlockRegistry&         registry,
                      WorldMetadata&               ioMeta,
                      bool                         createIfMissing) = 0;
    virtual void close() = 0;

    // 统一按引擎 32x32x32 区块坐标读写（内部由具体 Codec 自行换算坐标与切分）
    virtual bool hasChunk32(const ChunkCoord& coord) const = 0;
    virtual bool readChunk32(const ChunkCoord& coord, ChunkVoxelData& outChunk) = 0;
    virtual bool writeChunk32(const ChunkCoord& coord, const ChunkVoxelData& chunk) = 0;
    virtual void flush() = 0;
};
```

配合 `WorldCodecRegistry` 注册工厂，未来扩展任何新体素游戏只需注册一个新的 `IVoxelWorldCodec` 子类即可在 ImGui 导入/导出列表中自动出现。

---

## 2. 引擎原生持久化格式：`NativeRegionCodec`（`.vxr`）

### 2.1 存档目录布局
默认保存在工作目录 `saves/<world_name>/`（已加入 `.gitignore` 避免误提交玩家存档）：

```text
saves/<world_name>/
├── world.meta              # UTF-8 JSON/KV：元数据（seed, min/maxY, spawnPos, terrainParams, sourceFormat）
└── regions/
    ├── r.0.0.vxr           # 区域文件：每个区域覆盖 16×16 个水平 32³ 区块列（512×512 格！）
    ├── r.-1.0.vxr
    └── ...
```

> **为什么选 `16×16` 水平区块列 = `512×512` 格？**
> 1. 避免在 NTFS 上产生上万个碎片小文件；
> 2. 与 Minecraft Anvil 的 `r.rx.rz.mca`（`32×32` 个 `16×16` 列 = `512×512` 格）**空间范围完全一致**！区域坐标换算：`rx = floorDiv(cx, 16)`，`rz = floorDiv(cz, 16)`。

### 2.2 `.vxr` 区域文件二进制格式（V1）

每个区域内最多存储 `16 (X) × 16 (Z) × 16 (Y, 支持 cy ∈ [-2..13]) = 4,096` 个 `32³` 区块槽位：

```text
[File Header: 64 Bytes]
  magic[4]        = "VXR1"
  version         = uint32_t (1)
  minChunkY       = int32_t  (-2)
  layerCountY     = uint32_t (16)
  reserved[48]

[Slot Index Table: 4096 × 16 Bytes = 64 KB]
  slotIndex = ((cy - minChunkY) * 256) + (localZ * 16) + localX
  struct SlotEntry {
      uint64_t fileOffset;       // 0 表示该区块未保存在磁盘（仍用程序生成）
      uint32_t compressedSize;   // 压缩载荷字节数
      uint32_t uncompressedSize; // 校验用
  };

[Chunk Payload Stream] (每个载荷经 miniz mz_compress2 压缩)
  解压后格式：
    uint16_t paletteCount;
    for i in 0..paletteCount-1:
        uint16_t strLen;
        char     namespacedId[strLen]; // 如 "minecraft:stone"
    uint8_t  bitsPerVoxel;             // 0 (全块单一材质!), 1, 2, 4, 8, 或 16
    uint8_t  packedIndices[...];       // 32768 个调色板索引按 bitsPerVoxel 紧凑打包
```

**存储效率估算**：
- 纯空气或纯石头区块：`bitsPerVoxel = 0`，压缩后 **< 40 Bytes**；
- 常规地表区块（8~12 种方块）：`bitsPerVoxel = 4`（16 KB）经 `miniz` deflate 压缩后仅 **1.5 ~ 3.5 KB**；
- 1,000 个修改过的区块总磁盘占用仅约 **2~4 MB**，读写速度极快。

---

## 3. 增量脏保存与异步 I/O 集成

### 3.1 Windows 中文路径安全规范（重要）
你的 MC 目录存在 `新的世界` 等中文文件夹名。所有文件操作统一遵循：
- 函数参数全程使用 `std::filesystem::path`；
- 在 Windows 上打开文件统一使用 `std::ifstream(path, std::ios::binary)` / `std::ofstream(path, std::ios::binary)` 或 `_wfopen(path.c_str(), L"rb")`，**绝不调用 `path.string().c_str()` 传给 `fopen`**！

### 3.2 流式加载与异步刷盘流程
1. **读路径（加载优先查盘）**：
   - `World` 派发 `TerrainGen` 任务时，Worker 先询问 `WorldPersistence::tryLoadChunk(coord, *voxels)`（内部对对应区域文件读缓存加细粒度互斥锁）；
   - 若磁盘存在该区块 → 直接反序列化返回，**跳过噪声计算**；
   - 若不存在 → 走 `TerrainGenerator::generateChunk(...)`。
2. **写路径（增量脏区块异步刷盘）**：
   - 仅当区块发生 `World::setBlock(...)` 或由外部导入写入时，标记 `slot.dirtyOnDisk = true`；
   - **触发写盘时机**：
     1. 脏区块因远离摄像机被卸载时，把它的 `std::shared_ptr<const ChunkVoxelData>` 快照投递给 `WorldPersistence` 写队列，再从 `m_slots` 移除；
     2. 每隔 30 秒自动保存（或点击 ImGui `Save World Now`），扫描所有 `dirtyOnDisk == true` 的区块，拷贝只读 `shared_ptr` 推入后台 I/O 线程写入磁盘并清零 `dirtyOnDisk`；
     3. 程序正常关闭（`Application::shutdown()`）时同步 flush 全部剩余脏区块和 `world.meta`（含玩家最后位置与视角），保证**零数据丢失**。
3. **原子落盘保护**：`world.meta` 写到 `world.meta.tmp` 后再 `std::filesystem::rename` 覆盖，防止异常断电损坏元数据；区域文件采用追加写新块 + 覆写头表（碎片过多时启动或手动触发 Compact 整理）。
