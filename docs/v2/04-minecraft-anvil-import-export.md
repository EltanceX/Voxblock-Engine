# v2 / 04 - Minecraft 1.20.1 Anvil 存档导入与导出规范（M8–M9）

已核查本机目标目录：`C:\VD\Software\PCL\.minecraft\versions\1.20.1-Fabric 0.19.5\saves`
当前存在两个真实存档：`新的世界`（4 个 `.mca`）与 `新的世界 (1)`（4 个 `.mca`）。

---

## 1. Minecraft 1.20.1 存档结构与版本号

- **目标版本**：Minecraft Java Edition **1.20.1**（`DataVersion = 3465`，Anvil 格式号 `version = 19133`）；
- **标准目录结构**：
  ```text
  <mc_save_dir>/
  ├── level.dat            # Gzip 压缩的 NBT（种子、出生点、世界名、DataVersion 等）
  └── region/
      ├── r.0.0.mca        # 512×512 格（32×32 个 16×384×16 列）
      ├── r.-1.0.mca
      └── ...
  ```

---

## 2. 轻量自研 NBT 编解码器（`src/io/nbt.h` / `nbt.cpp`）

NBT 是极简的二进制树结构，所有整数字段均为 **大端序（Big-Endian）**，约 350 行标准 C++20 即可实现完整读写（零第三方依赖）：

| Tag ID | 类型 | 载荷格式 |
| :-: | :--- | :--- |
| 0 | `TAG_End` | 无（Compound 结束符） |
| 1 | `TAG_Byte` | `int8_t` |
| 2 | `TAG_Short` | `int16_t` (BE) |
| 3 | `TAG_Int` | `int32_t` (BE) |
| 4 | `TAG_Long` | `int64_t` (BE) |
| 5 | `TAG_Float` | `float` (IEEE-754 BE) |
| 6 | `TAG_Double` | `double` (IEEE-754 BE) |
| 7 | `TAG_Byte_Array` | `int32_t len` + `len` bytes |
| 8 | `TAG_String` | `uint16_t len` + modified UTF-8 bytes |
| 9 | `TAG_List` | `uint8_t elemTagType` + `int32_t count` + `count` elements |
| 10 | `TAG_Compound` | 循环读 `(tagType, name, payload)` 直到 `TAG_End` |
| 11 | `TAG_Int_Array` | `int32_t len` + `len × int32_t` (BE) |
| 12 | `TAG_Long_Array` | `int32_t len` + `len × int64_t` (BE) |

### Gzip / Zlib 解压与压缩（复用 `miniz`）
- **`.mca` 区块压缩类型**：
  - `compressionType == 1`：Gzip（跳过 10B+ header，用 `miniz` raw inflate `tinfl_decompress` 解压）；
  - `compressionType == 2`（MC 默认）：Zlib（直接调用 `mz_uncompress` / `mz_compress2`）；
  - `compressionType == 3`：未压缩（直接读取）。
- **`level.dat`**：标准 Gzip 封装的 Root `TAG_Compound`（含 `Data` 子复合标签：`LevelName`、`SpawnX/Y/Z`、`WorldGenSettings.seed`、`DataVersion`）。导出时写入合法 10B Gzip Header + raw deflate (`tdefl_compress_mem_to_heap` 无 zlib 头) + 8B CRC32/ISIZE Trailer（`mz_crc32` 直接可用）。

---

## 3. Anvil `.mca` 文件与 `32³` 区块精确换算

### 3.1 `.mca` 二进制结构
- **0..4095 字节（Locations Table）**：1024 个大端 `uint32_t`，索引 `idx = (mcChunkX & 31) + (mcChunkZ & 31) * 32`：
  - 高 24 bit = 起始扇区号 `sectorOffset`（每扇区 4096 字节，0 表示该列未生成）；
  - 低 8 bit = 占用扇区数 `sectorCount`；
- **4096..8191 字节（Timestamps Table）**：1024 个大端 `uint32_t` Unix 时间戳；
- **扇区载荷（位于 `sectorOffset * 4096`）**：
  - `uint32_t length` (BE，包含后 1 字节压缩类型)；
  - `uint8_t compressionType`（通常为 `2` = Zlib）；
  - `uint8_t compressedNbt[length - 1]`。

### 3.2 `16³ × 8 = 32³` 精准对齐映射
- 引擎的 1 个 `ChunkCoord(cx, cy, cz)` 精确对应：
  - MC 列坐标：`mcX ∈ [cx * 2, cx * 2 + 1]`，`mcZ ∈ [cz * 2, cz * 2 + 1]`（共 `2×2 = 4` 列）；
  - MC Section 垂直索引：`secY ∈ [cy * 2, cy * 2 + 1]`（共 `2` 层，因为 `y ∈ [-64, 319]` 对应 `cy ∈ [-2, 11]`、`secY ∈ [-4, 19]`）；
  - 局部体素索引对齐：
    - MC Section 内索引：`mcIdx = (ly16 << 8) | (lz16 << 4) | lx16`（**注意顺序是 Y-Z-X**，与我们引擎一致！）；
    - 写入引擎 `ChunkVoxelData` 的 `(sx * 16 + lx16, sy * 16 + ly16, sz * 16 + lz16)`（`sx, sy, sz ∈ {0, 1}`）。

### 3.3 MC 1.16+ Section `block_states.data` 位打包算法（关键防坑！）
MC 1.18–1.21 的每个 Section 复合标签包含 `Y (TAG_Byte)` 与 `block_states (TAG_Compound)`：
- `block_states.palette`（`TAG_List<Compound>`）：每项有 `Name (TAG_String)` 与可选 `Properties (TAG_Compound)`；
- 若 `palette.size() == 1`：**不存在 `data` 数组**，整块 `16×16×16` 全部为 `palette[0]`；
- 若 `palette.size() > 1`：
  - `bitsPerEntry = std::max(4, ceilLog2(palette.size()))`；
  - **MC 1.16+ 不跨 64-bit `int64_t` 边界**：
    ```cpp
    const int entriesPerLong = 64 / bitsPerEntry;
    const uint64_t mask      = (1ULL << bitsPerEntry) - 1ULL;

    // 解码第 i 个体素（i in 0..4095）
    const size_t longIdx  = static_cast<size_t>(i / entriesPerLong);
    const int    bitShift = (i % entriesPerLong) * bitsPerEntry;
    const uint32_t palIdx = static_cast<uint32_t>((static_cast<uint64_t>(data[longIdx]) >> bitShift) & mask);
    ```
  - 编码时完全逆向：`longCount = (4096 + entriesPerLong - 1) / entriesPerLong`，逐个左移按位或写入即可。

---

## 4. 双向方块映射与未知方块处理

- **直接命中**：引擎 `BlockRegistry` 已注册的 64+ 种 `minecraft:*` 方块 1:1 映射；
- **智能别名归一化（提高实景还原度）**：
  - `minecraft:cave_air` / `minecraft:void_air` → `Block::Air`；
  - `minecraft:grass`（MC 1.20.1 矮草旧名）与 `minecraft:short_grass`（1.20.3+ 新名）→ `Block::ShortGrass`；
  - `minecraft:tall_grass` / `minecraft:fern` → `Block::ShortGrass`；
  - `minecraft:snow`（薄雪层）→ `Block::Snow` 或 `Block::Air`（按厚度属性可选）；
  - `minecraft:grass_block[snowy=true]` → `Block::SnowGrass`；
  - 常见岩石台阶/楼梯/墙类（如 `*_planks`/`*_stairs`/`*_slab`）在导入时可映射到最接近的基础材质方块，让 MC 村庄/房屋建筑保留轮廓而非变成空洞；
- **导入报告**：导入完成后在 ImGui 弹窗与日志展示总导入区块数、方块映射命中率、前 10 个未映射方块名及出现次数，方便按需继续扩充 `BlockRegistry`。

---

## 5. 导入与导出工作流设计

### 5.1 导入流程（M8）
1. 在 ImGui **World & Saves** 面板提供“扫描 Minecraft 存档目录”功能（默认路径指向 `C:\VD\Software\PCL\.minecraft\versions\1.20.1-Fabric 0.19.5\saves`，也支持手动输入任意 MC 存档路径）；
2. 用户选择一个 MC 存档（如 `新的世界`）点击 **Import / Open MC Save**：
   - **方案 A（推荐，直接导入为引擎原生存档）**：后台线程扫描所有 `region/r.*.mca` 并行转换写入引擎自己的 `saves/<mc_name>_imported/`（`.vxr`），同时记录 `sourceArchiveDir` 路径，转换完立刻加载出生点（读取 `level.dat` 的 `SpawnX/Y/Z`）开始游览！转换 4 个 `.mca`（通常几百个已生成区块）在 10 线程下仅需 **1~3 秒**；
   - 同时支持“只读直连模式”测试单个 `.mca` 区域，零磁盘拷贝。

### 5.2 导出为 Minecraft 1.20.1 存档（M9）
支持两种导出模式，均直接输出到用户指定目录（默认可一键导出到 `C:\VD\Software\PCL\.minecraft\versions\1.20.1-Fabric 0.19.5\saves\<export_name>`）：

1. **模式 A — 独立新建 MC 1.20.1 存档导出**（适用于引擎自己生成或建造的世界）：
   - 生成合法的 `level.dat`（Gzip NBT：`DataVersion = 3465`, `version = 19133`, `LevelName`, `SpawnX/Y/Z`, `GameType = 1 (Creative)`, `allowCommands = 1`, `WorldGenSettings` 种子与标准主世界维度配置）；
   - 将引擎内所有已保存/已加载的 `32³` 区块按 `2×2` 柱拼回 MC `16×384×16` 列并写出 `region/r.rx.rz.mca`：
     - 每个区块写 `DataVersion = 3465`、`xPos`、`zPos`、`yPos = -4`、`Status = "minecraft:full"`、**`isLightOn = 0`**（让 MC 首次进入时自动重算全部天空光与方块光，避免黑影！）；
     - 每个 Section 写合法 `Y`、`block_states`（按 MC 1.16+ 非跨 64-bit 打包）与默认 `biomes`（单元素 palette `["minecraft:plains"]`）；
     - 自动计算基础 `Heightmaps`（`WORLD_SURFACE`、`MOTION_BLOCKING`，按 MC 1.16+ 9-bit 打包）以确保出生点落地安全。
2. **模式 B — 非破坏性补丁导出（Patch Export）**（适用于导入 MC 存档后在引擎里编辑并回写）：
   - 先完整拷贝原 MC 存档目录到目标导出目录（绝不覆盖破坏用户原存档！）；
   - 仅遍历引擎中被修改过（`dirtyOnDisk == true`）的 `32³` 区块，读取对应原 `.mca` 区块的完整 NBT，只更新改动过的 Section 的 `block_states` 并置 `isLightOn = 0`，**原样保留原有的实体、村民、箱子 NBT、生物群系、未实现装饰方块**；
   - 在 MC 1.20.1 客户端中打开该导出世界即可无缝继续游玩！
