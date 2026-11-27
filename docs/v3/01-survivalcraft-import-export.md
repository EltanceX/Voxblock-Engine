# v3 / 01 - Survivalcraft 2.4 存档导入与导出规范（含 `.scworld`）

本文档定义本引擎接入 **Survivalcraft 2.4（API 1.9.5.1）** 存档导入、独立新建导出、非破坏性补丁回写与 `.scworld` 单文件打包/解包的完整技术方案与分步实施计划。

- **参考源码**：`C:\VD\Projects\SurvivalcraftApi1951`
- **本机 Debug 构建与默认存档目录**：`C:\VD\Projects\SurvivalcraftApi1951\Survivalcraft.Windows\bin\Debug\doc\Worlds`（内含现成真机测试存档 `World` 与可执行文件 `Survivalcraft.exe`）
- **核心设计约束**：
  - 复用 M7 已建成的 `IVoxelWorldCodec` + `WorldCodecRegistry` 抽象，零侵入 `src/voxel/` 核心；
  - **纯 C++20 零新增第三方库**：`Project.xml` 采用轻量无依赖 XML 读写器（方案 A），压缩/解压与 `.scworld` ZIP 复用已有 `miniz`；
  - Windows 中文路径全程 UTF-8 安全（`pathFromUtf8` / `pathToUtf8` + `std::ifstream`/`std::ofstream`）。

---

## 1. Survivalcraft 2.4 存档格式规范（源码核查基准）

以下规格均直接核查自 `SurvivalcraftApi1951` 的 [TerrainSerializer23.cs](file:///C:/VD/Projects/SurvivalcraftApi1951/Survivalcraft/Game/TerrainSerializer23.cs)、[Terrain.cs](file:///C:/VD/Projects/SurvivalcraftApi1951/Survivalcraft/Game/Terrain.cs)、[TerrainChunk.cs](file:///C:/VD/Projects/SurvivalcraftApi1951/Survivalcraft/Game/TerrainChunk.cs)、[WorldsManager.cs](file:///C:/VD/Projects/SurvivalcraftApi1951/Survivalcraft/Managers/WorldsManager.cs) 与 [WorldSettings.cs](file:///C:/VD/Projects/SurvivalcraftApi1951/Survivalcraft/Game/WorldSettings.cs)。

### 1.1 目录型存档与 `.scworld` 单文件结构

```text
<sc_world_dir>/                       # 目录型存档（位于 doc/Worlds/<Dir>/）
├── Project.xml                       # 纯文本 UTF-8 XML（世界设置、出生点、玩家、实体、家具、电路等）
├── Project.bak                       # 自动备份（可选）
└── Regions/
    ├── Region -1,2.dat               # 16×16 个 SC Chunk（覆盖 256×256 格）
    ├── Region -1,3.dat
    └── ...
```

**`.scworld` 单文件归档**（`WorldsManager.PackWorld` / `UnpackWorld`）：
- 本质是标准 **ZIP** 文件，无自定义头：
  - 根目录包含 `Project.xml`（及可选根目录辅助文件）；
  - 区域文件位于 ZIP 内 `Regions/Region {rx},{rz}.dat`（解包时兼容任意前缀中文件名以 `Region` 开头的情况，统一归位到 `Regions/`）；
  - 可选 `EmbeddedContent/*.scbtex` / `*.scskin`（外置贴图/皮肤，导入引擎体素世界时跳过，Patch 导出若源为 `.scworld` 可透传保留）。

### 1.2 `Region {rx},{rz}.dat` 二进制容器（`TerrainSerializer23::RegionFileStorage`）

所有整数字段均为 **小端序（Little-Endian）**：

| 偏移 | 大小 | 类型 | 说明 |
| :--- | :--- | :--- | :--- |
| `0` | 4 B | `uint32_t` | 文件头 Magic：`MakeFourCC("RGN1")` = `0x314E4752`（字节序列 `'R','G','N','1'`） |
| `4` | 2048 B | `DirectoryEntry[256]` | 256 项目录表，每项 `{ int32_t Offset; int32_t Size; }`（`Offset <= 0` 表示该 Chunk 不存在） |
| `2052+` | 变长 | Chunk Payload | 每个存在项在 `Offset` 处以 4B Magic `'C','H','K','1'`（`0x314B4843`）开头，紧跟 `Size` 字节 **Raw Deflate** 压缩数据 |

- **坐标换算**（注意 SC 中 `Point2(X, Y)` 的 `X = scChunkX`、`Y = scChunkZ`）：
  ```cpp
  const int rx     = scChunkX >> 4; // 算术右移（或 floorDiv(scChunkX, 16)）
  const int rz     = scChunkZ >> 4;
  const int localX = scChunkX & 0xF;
  const int localZ = scChunkZ & 0xF;
  const int entryIdx = localX + 16 * localZ; // 0..255
  // 文件名: "Region " + std::to_string(rx) + "," + std::to_string(rz) + ".dat"
  ```
- **写出安全约束**：
  - `Size` 必须在 `[0, 1048576]` 范围内（`RegionFileStorage::ReadDirectoryEntry` 硬校验）；
  - 单区域文件大小上限 `268435456` 字节（256 MB）；
  - 写出时按紧致布局从 `offset = 2052` 顺序写入所有有效 Chunk（每项可留 `ExtraSpaceBytes = 1024` 预留空隙或紧凑写出，推荐与原版保持 `size + 4 + 1024` 对齐以方便游戏后续原地更新），采用临时文件 + 原子重命名防损坏。
- **Raw Deflate 压缩/解压（复用 `miniz`）**：
  - Survivalcraft 使用 C# `System.IO.Compression.DeflateStream`（RFC 1951 **原始 Deflate 流，无 2B zlib 头、无 4B Adler-32 尾**）；
  - 解压：`tinfl_decompress_mem_to_mem(dst, dstCap, src, srcLen, 0)`（注意 flags 传 **`0`**，不传 `TINFL_FLAG_PARSE_ZLIB_HEADER`）；
  - 压缩：`tdefl_compress_mem_to_mem(dst, dstCap, src, srcLen, TDEFL_DEFAULT_MAX_PROBES)`（注意 flags **不传** `TDEFL_WRITE_ZLIB_HEADER`）。

### 1.3 Chunk 载荷与 RLE 编码（`16 × 256 × 16`）

解压后的字节缓冲区最大 `262400` 字节（`WorstCaseChunkDataSize`），布局分为两段：

1. **Shaft 温湿度表（前 256 字节）**：
   ```cpp
   // 顺序：for x in [0..15]: for z in [0..15]:
   uint8_t b    = buf[x * 16 + z];
   int     temp = (b >> 4) & 0xF; // 0..15（默认推荐 8 = 温和气候）
   int     hum  =  b       & 0xF; // 0..15（默认推荐 8）
   ```
2. **Cell 体素流（RLE 编码的 `int32_t` 序列，共 `16 × 256 × 16 = 65536` 个体素）**：
   - **32-bit Cell 位域**（`Terrain.cs`）：
     ```cpp
     constexpr uint32_t SC_CONTENTS_MASK = 0x000003FFu; // bits [0..9]   方块 ID (0..1023)
     constexpr uint32_t SC_LIGHT_MASK    = 0x00003C00u; // bits [10..13] 光照 (0..15)
     constexpr uint32_t SC_LIGHT_SHIFT   = 10;
     constexpr uint32_t SC_DATA_MASK     = 0xFFFFC000u; // bits [14..31] 方块附加数据 (18 bits)
     constexpr uint32_t SC_DATA_SHIFT    = 14;
     ```
   - **RLE 解码规则**（落盘时 `Light` 4 bit 被复用为游程计数，解码后必须将 `Light` 归零）：
     - 读小端 `uint32_t raw`；
     - `uint32_t runCode = (raw >> 10) & 0xFu;`
     - `uint32_t cellVal = raw & ~SC_LIGHT_MASK;`（清除 Light 位）
     - 若 `runCode < 15`：`count = runCode + 1`（1..15），消费 **4 字节**；
     - 若 `runCode == 15`：再读 1 字节 `uint8_t extra`，`count = static_cast<uint32_t>(extra) + 16`（16..271），消费 **5 字节**。
   - **RLE 编码规则**：相同 `cellVal`（`Light` 清零）连续合并，最大单段 `271` 个；`1..15` 写 4 字节（`runCode = count - 1`），`16..271` 写 5 字节（`runCode = 15`，第 5 字节为 `count - 16`）。
   - **体素遍历顺序（关键防坑！）**：
     `DecompressChunkData` 中内层先增 `x`、次增 `z`、最外层增 `y`（即 **Y 外层 → Z 中层 → X 内层**）：
     ```cpp
     // 解码顺序与索引公式：
     // for y in [0..255]:
     //   for z in [0..15]:
     //     for x in [0..15]:
     //       cells[y + x * 256 + z * 4096] = cellVal; // 与 TerrainChunk::Cells 一致
     ```
   - **光照与高度图**：Survivalcraft 在加载区块时由 `TerrainUpdater` 自动重算 `TopHeight`/`BottomHeight`/`SunlightHeight` 与全量光照，导出时**无需计算光照和高度图**，所有写出 Cell 的 `Light` 字段在 RLE 编码前清零即可。

### 1.4 坐标系与 `32³` 引擎区块对齐

- Survivalcraft 为右手 Y-up 坐标系，与本引擎完全一致；
- **高度区间对齐**：
  - SC：`y ∈ [0, 255]`（默认海平面 `64`）；
  - 本引擎：`y ∈ [-64, 319]`（默认海平面 `62`）；
  - **导入**：`engineY = scY`（1:1 原坐标无损对应，SC 玩家/出生点坐标直接使用）；`cy < 0` 或 `cy > 7` 的引擎块为空（若启用 `allowProceduralFallback = false` 则全空气）。
  - **导出（Standalone）**：默认 `yOffset = 0`（直接导出 `y ∈ [0, 255]`，并在 `y = 0` 强制兜底铺设 `BedrockBlock (1)` 防止坠落虚空；可选配置 `yOffset = +64` 以保留引擎深板岩负高度层）；
  - **导出（Patch）**：强制 `yOffset = 0`，与原 SC 存档坐标严格对齐。
- **水平对齐**：1 个引擎 `ChunkCoord(cx, cy, cz)`（`cy ∈ [0..7]`）精准对应 `2×2` 个 SC 16×16 列：
  - `scChunkX = cx * 2 + sx`（`sx ∈ {0, 1}`），`scChunkZ = cz * 2 + sz`（`sz ∈ {0, 1}`）；
  - 垂直切片为 `y ∈ [cy * 32, cy * 32 + 31]`。

---

## 2. 纯 C++20 轻量 `Project.xml` 方案（方案 A）

`Project.xml` 结构高度规整，所有元数据均以 `<Values Name="...">` 分组和 `<Value Name="..." Type="..." Value="..." />` 自闭合标签存放，无需引入完整 XML 库。

### 2.1 读取器（导入 / 扫描用）
实现约 150 行纯 C++20 状态机扫描器（`src/io/sc_project_xml.h/.cpp`）：
- 支持 XML 实体反转义（`&amp;` `&lt;` `&gt;` `&quot;` `&apos;`）；
- 维护轻量 `<Values Name="...">` / `<Entity Name="...">` 嵌套栈，按路径提取关键字段：
  - `Project@Version`、`Project@APIVersion`（用于版本检测与 UI 展示）
  - `Subsystems/GameInfo/WorldName` → `WorldMetadata::worldName`
  - `Subsystems/GameInfo/WorldSeed` → `WorldMetadata::terrainParams.seed`
  - `Subsystems/GameInfo/TerrainLevel` → `WorldMetadata::terrainParams.seaLevel`
  - `Subsystems/GameInfo/GameMode` → 展示信息
  - `Subsystems/Players/GlobalSpawnPosition`（格式 `"x,y,z"`）→ `WorldMetadata::spawnPos`
  - `Entities/MalePlayer`（或 `FemalePlayer`）下 `Body/Position`（`"x,y,z"`）与 `Body/Rotation`（四元数 `"x,y,z,w"` 转为 `yawDeg`）→ `WorldMetadata::playerPos` / `playerYawDeg`；若不存在则回退到 `GlobalSpawnPosition`。

### 2.2 Standalone 导出模板（新建世界用）
完全对齐 `WorldsManager.CreateWorld`（`WorldsManager.cs:247-265`），写出极简、100% 原生合法的 `Project.xml`：
```xml
<Project Guid="9e9a67f8-79df-4d05-8cfa-61bd8095661e" Name="GameProject" Version="2.4" APIVersion="1.9.5.1">
  <Subsystems>
    <Values Name="GameInfo">
      <Value Name="WorldName" Type="string" Value="{escapedName}" />
      <Value Name="OriginalSerializationVersion" Type="string" Value="2.4" />
      <Value Name="GameMode" Type="Game.GameMode" Value="Creative" />
      <Value Name="EnvironmentBehaviorMode" Type="Game.EnvironmentBehaviorMode" Value="Living" />
      <Value Name="TimeOfDayMode" Type="Game.TimeOfDayMode" Value="Changing" />
      <Value Name="AreSeasonsChanging" Type="bool" Value="True" />
      <Value Name="YearDays" Type="float" Value="24" />
      <Value Name="TimeOfYear" Type="float" Value="0.125" />
      <Value Name="AreWeatherEffectsEnabled" Type="bool" Value="True" />
      <Value Name="IsAdventureRespawnAllowed" Type="bool" Value="True" />
      <Value Name="AreAdventureSurvivalMechanicsEnabled" Type="bool" Value="True" />
      <Value Name="AreSupernaturalCreaturesEnabled" Type="bool" Value="True" />
      <Value Name="IsFriendlyFireEnabled" Type="bool" Value="True" />
      <Value Name="WorldSeedString" Type="string" Value="" />
      <Value Name="TerrainGenerationMode" Type="Game.TerrainGenerationMode" Value="Continent" />
      <Value Name="IslandSize" Type="Vector2" Value="400,400" />
      <Value Name="TerrainLevel" Type="int" Value="{seaLevel}" />
      <Value Name="ShoreRoughness" Type="float" Value="0.5" />
      <Value Name="TerrainBlockIndex" Type="int" Value="8" />
      <Value Name="TerrainOceanBlockIndex" Type="int" Value="18" />
      <Value Name="TemperatureOffset" Type="float" Value="0" />
      <Value Name="HumidityOffset" Type="float" Value="0" />
      <Value Name="SeaLevelOffset" Type="int" Value="0" />
      <Value Name="BiomeSize" Type="float" Value="1" />
      <Value Name="StartingPositionMode" Type="Game.StartingPositionMode" Value="Easy" />
      <Value Name="BlockTextureName" Type="string" Value="" />
      <Values Name="Palette">
        <Value Name="Colors" Type="string" Value=";;;;;;;;;;;;;;;" />
        <Value Name="Names" Type="string" Value="White;Light Cyan;Pink;Light Blue;Yellow;Light Green;Salmon;Light Gray;Gray;Cyan;Purple;Blue;Brown;Green;Red;Black" />
      </Values>
      <Value Name="WorldSeed" Type="int" Value="{seed}" />
    </Values>
    <Values Name="Players">
      <Value Name="GlobalSpawnPosition" Type="Vector3" Value="{spawnX},{spawnY},{spawnZ}" />
      <Values Name="Players" />
    </Values>
  </Subsystems>
</Project>
```
- 默认写出 `GameMode="Creative"`（可在导出选项切换 `Creative`/`Survival`），进游戏即可直接飞行巡检导出地形；
- `GlobalSpawnPosition` 自动定位到导出区块中心柱最高非空气方块上方 `+2` 格，避免卡墙或坠落。

### 2.3 Patch 导出策略（非破坏性回写）
- 完整保留原 `Project.xml`（生物、物品栏、电路、家具、时间、天气等 100% 不丢失）；
- 仅在纯文本层面精确替换 `<Values Name="GameInfo">` 中的 `WorldName` 属性为新导出名称（避免误改玩家名或实体名），同步删除陈旧 `Project.bak`（或一同更新）防止游戏触发恢复逻辑。

---

## 3. Survivalcraft ↔ Voxel Engine 双向方块映射与 `Data` 位域处理

在 `src/io/sc_block_map.h/.cpp` 中建立 O(1) 查表：
- 导入表：`std::array<BlockId, 1024>`（按 `scContents = cell & 0x3FF` 直接索引）+ `std::array<const char*, 1024>` 名称表（用于输出未映射方块 Top-N 统计报告）；
- 导出表：`std::array<ScExportBlock, Block::Count>`，每项包含 `{ uint16_t contents; uint32_t defaultData; }`。

### 3.1 核心映射表（已对照 `Survivalcraft/Block/*.cs` 精确核查）

| SC ID | SC 方块名 | 导入 → 引擎 `BlockId` | 导出 ← 引擎 `BlockId` | 备注 / `Data` 位域 |
| :-: | :--- | :--- | :--- | :--- |
| `0` | `AirBlock` | `Air` | `Air` | |
| `1` | `BedrockBlock` | `Bedrock` | `Bedrock` | Standalone 导出 `y=0` 兜底 |
| `2` | `DirtBlock` | `Dirt` | `Dirt`, `Mud`, `Podzol`, `Mycelium` | |
| `3` | `GraniteBlock` | `Stone` | `Stone`, `Granite`, `Andesite`, `Tuff` | SC 主岩层为 Granite |
| `4` | `SandstoneBlock` | `Sandstone` | `Sandstone` | |
| `5` | `CobblestoneBlock` | `Cobblestone` | `Cobblestone` | |
| `6` | `GravelBlock` | `Gravel` | `Gravel` | |
| `7` | `SandBlock` | `Sand` | `Sand`, `RedSand` | |
| `8` | `GrassBlock` | `Grass` | `Grass`, `SnowGrass`, `MossBlock` | |
| `9` | `OakWoodBlock` | `OakLog` | `OakLog`, `JungleLog`, `DarkOakLog` | 导出 `data=0`（竖直树干） |
| `10` | `BirchWoodBlock` | `BirchLog` | `BirchLog` | 导出 `data=0` |
| `11` | `SpruceWoodBlock` | `SpruceLog` | `SpruceLog` | 导出 `data=0` |
| `12` | `OakLeavesBlock` | `OakLeaves` | `OakLeaves`, `JungleLeaves`, `DarkOakLeaves` | |
| `13` | `BirchLeavesBlock` | `BirchLeaves` | `BirchLeaves` | |
| `14` | `SpruceLeavesBlock` | `SpruceLeaves` | `SpruceLeaves` | |
| `15` | `GlassBlock` | `Glass` | `Glass` | 44(`FramedGlass`)/60(`Window`) 导入也映至 `Glass` |
| `16` | `CoalOreBlock` | `CoalOre` | `CoalOre`, `DeepslateCoalOre` | |
| `17` | `WickerLampBlock` | `Glowstone` | `Glowstone` | |
| `18` | `WaterBlock` | `Water` | `Water` | **关键**：导出时若上方非水设 `data = 0x10`（`IsTop=true, Level=0`），否则 `data = 0` |
| `19` | `TallGrassBlock` | `ShortGrass` | `ShortGrass`, `SugarCane` | |
| `20` | `RedFlowerBlock` | `Poppy` | `Poppy` | |
| `21` | `PlanksBlock` | `OakPlanks` | `*Planks`（6 种木板） | |
| `24` | `PurpleFlowerBlock` | `BlueOrchid` | `BlueOrchid` | |
| `25` | `WhiteFlowerBlock` | `OxeyeDaisy` | `OxeyeDaisy`, `Dandelion` | |
| `26` | `StoneBrickBlock` | `StoneBricks` | `StoneBricks` | |
| `27` | `CraftingTableBlock` | `CraftingTable` | `CraftingTable` | |
| `28` | `DryBushBlock` | `ShortGrass` | — | 99(`LargeDryBush`) 同 |
| `31` | `TorchBlock` | `Torch` | `Torch` | **关键**：导出落地火把设 **`data = 4`**（`+Y` 地面插立） |
| `39` | `IronOreBlock` | `IronOre` | `IronOre`, `DeepslateIronOre` | |
| `41` | `CopperOreBlock` | `CopperOre` | `CopperOre`, `DeepslateCopperOre`, `GoldOre` | 71(`MalachiteBlock`) 导入也映至 `CopperOre` |
| `61` | `SnowBlock` | `Snow` | `Snow` | |
| `62` | `IceBlock` | `Ice` | `Ice`, `PackedIce` | |
| `64` | `FurnaceBlock` | `Furnace` | `Furnace` | |
| `66` | `LimestoneBlock` | `Diorite` | `Diorite`, `Calcite` | 浅色石灰岩 |
| `67` | `BasaltBlock` | `Deepslate` | `Deepslate`, `CobbledDeepslate`, `Obsidian` | 深色玄武岩 |
| `68` | `MarbleBlock` | `Calcite` | — | |
| `72` | `ClayBlock` | `Clay` | `Clay`, `Terracotta` | |
| `73` | `BricksBlock` | `Bricks` | `Bricks`, `Netherrack` | |
| `92` | `MagmaBlock` | `Lava` | `Lava` | **关键**：同水，`IsTop = (above != Lava) ? 0x10 : 0` |
| `100`/`101` | `SaltpeterOre`/`SulphurOre` | `LapisOre`/`GoldOre` | `LapisOre`, `EmeraldOre` | 矿石视觉区分 |
| `106` | `MediumGunpowderKegBlock` | `TNT` | `TNT` | 105/107 导入同 |
| `112` | `DiamondOreBlock` | `DiamondOre` | `DiamondOre`, `DeepslateDiamondOre` | |
| `127` | `CactusBlock` | `Cactus` | `Cactus` | |
| `148` | `GermaniumOreBlock` | `RedstoneOre` | `RedstoneOre`, `DeepslateRedstoneOre` | |
| `168` | `SoilBlock` | `Dirt` | — | |
| `225` | `TallSpruceLeavesBlock` | `SpruceLeaves` | — | |
| `255`/`256` | `MimosaWood`/`MimosaLeaves` | `AcaciaLog`/`AcaciaLeaves` | `AcaciaLog`/`AcaciaLeaves` | |
| `261` | `FallenLeavesBlock` | `ShortGrass` | — | |
| `262`/`263` | `PoplarWood`/`PoplarLeaves` | `BirchLog`/`BirchLeaves` | — | |

- **非整方块（楼梯/半砖/栅栏/门/家具/电路等）**：
  - 导入时按所属石/木材质近似映射到对应方块（或对细小电路/杂物映射为 `Air`），保证建筑轮廓完整；
  - **Patch 导出时采用体素 Diff**：仅当某个体素相对导入时的引擎 `BlockId` 真正发生过编辑才覆写 SC Cell，未编辑格 **100% 保留原始 32-bit `CellValue`**（包括楼梯朝向、染色、家具 ID、电路连线、光照触发前的原始数据）。

---

## 4. 模块划分与文件清单

### 4.1 新增文件（`src/io/`）

| 文件 | 职责 |
| :--- | :--- |
| `src/io/sc_project_xml.h` / `.cpp` | 纯 C++20 零依赖 `Project.xml` 读写器：解析世界名/种子/海平面/出生点/玩家位置与朝向；生成 Standalone `Project.xml`；无损修改 Patch `WorldName` |
| `src/io/sc_region.h` / `.cpp` | `RegionFileStorage`（`"RGN1"` + 256 DirectoryEntry + `"CHK1"` + `miniz` raw Deflate + RLE）线程安全读写器；支持单 Region 读写与整列 `ScChunk16` 编解码；顺带支持 `.scworld` ZIP 解包/打包（复用 `miniz` `mz_zip_reader` / `mz_zip_writer`） |
| `src/io/sc_block_map.h` / `.cpp` | 1024 项 O(1) SC↔Engine 双向映射表、SC 方块名称表与导出 `Data` 位域计算（Fluid `IsTop`、Torch 落地朝向、Wood 竖干） |
| `src/io/sc_world_codec.h` / `.cpp` | `SurvivalcraftCodec : public IVoxelWorldCodec`（`formatId = "survivalcraft_23"`）：目录与 `.scworld` 双形态 `probePath`、Direct RO 实时读取、8 线程全量导入到 `.vxr`、Mode A 独立导出（目录或 `.scworld`）、Mode B 非破坏性 Patch 回写（目录或 `.scworld`） |

### 4.2 修改文件

| 文件 | 改动说明 |
| :--- | :--- |
| `CMakeLists.txt` | 将 4 组 `src/io/sc_*.cpp` 加入构建目标 |
| `src/app/application.h` / `.cpp` | 注册 `SurvivalcraftCodec` 到 `WorldCodecRegistry`；新增 SC 存档扫描（同时扫描 `doc/Worlds/<Dir>` 与 `*.scworld`）、导入、Direct RO、Standalone 导出（目录 & `.scworld`）与 Patch 导出流程；支持 `--sc-saves-dir`、`--import-sc`、`--export-sc`、`--patch-sc`、`--scworld` CLI 参数 |
| `src/ui/debug_ui.h` / `.cpp` | 在 `World, Saves & Import/Export` 区域使用 `ImGui::BeginTabBar` 将外部游戏拆分为 **`Minecraft 1.20.1`** 与 **`Survivalcraft 2.4`** 两个清晰页签（均包含扫描列表、Import/Direct RO、Standalone/Patch 导出按钮与 `.scworld` 勾选框、映射率报告）；根据当前世界 `sourceFormat` 自动启用对应的 Patch 导出按钮 |

---

## 5. 分步实施路线（S0–S5）

### Step S0：构建 `sc_project_xml` 与 `sc_block_map`
1. 实现 `ScProjectMeta` 解析器，针对本机真实存档 `doc/Worlds/World/Project.xml` 做解析单测（验证读取 `WorldName = "Moland Beandu"`、`WorldSeed = 6933`、`GlobalSpawnPosition = (-107.49, 65, 770)`、`MalePlayer Position = (-107.5, 65, 770.5)`）。
2. 实现 Standalone `Project.xml` 模板写出与 Patch `WorldName` 原位替换（保留原 XML 其余全部字节）。
3. 实现 `ScBlockMap` 1024 项 O(1) 双向映射表与 Fluid/Torch/Wood `Data` 规则。

### Step S1：构建 `sc_region`（`RGN1`/`CHK1` + Raw Deflate + RLE + `.scworld` ZIP）
1. 实现 `ScRegionFile` 读路径：校验 `"RGN1"`、读取 256 目录表、校验 `"CHK1"`、`tinfl_decompress_mem_to_mem(..., 0)` 解压、读取 256B Shaft 与 RLE 解码到 `ScChunk16`（按 Y-Z-X 顺序填充 `cells[65536]`）。
2. 实现 `ScRegionFile` 写路径：RLE 编码（单段上限 271，`Light` 复用计数字段）、`tdefl_compress_mem_to_mem(..., TDEFL_DEFAULT_MAX_PROBES)` 压缩、按 `"RGN1"` + 256 目录表 + `"CHK1"` 原子写出。
3. 实现 `.scworld` 辅助函数：
   - `unpackScWorldZip(zipPath, tempDir)`：UTF-8 读入内存 → `mz_zip_reader_init_mem` → 解出 `Project.xml` 与 `Regions/Region *.dat`（防目录穿越）；
   - `packScWorldZip(worldDir, outZipPath)`：`mz_zip_writer_init_heap` → 打包 `Project.xml` 与 `Regions/*.dat` → UTF-8 `std::ofstream` 原子落盘（与 `WorldsManager.PackWorld` 生成的 ZIP 结构 100% 兼容）。

### Step S2：实现 `SurvivalcraftCodec`（`IVoxelWorldCodec` + 批量导入 + 双模式导出）
1. 实现 `IVoxelWorldCodec` 接口：
   - `probePath`：目录含 `Project.xml`（且含 `Regions/` 或 `Chunks32fs.dat`）**或**单文件后缀为 `.scworld` 均返回 `true`；
   - `open`：若路径是 `.scworld`，自动解包到临时工作目录（析构/关闭时清理）或直接从内存 ZIP 缓存读取；扫描 `Regions/Region {rx},{rz}.dat` 构建可用 SC 列索引，读出 `Project.xml` 填入 `WorldMetadata`（`sourceFormat = "survivalcraft_23"`、`allowProceduralFallback = false`）；
   - `readChunk32`：加锁 LRU 缓存已解压 `ScChunk16`，将 `2×2` SC 列的 `[cy*32 .. cy*32+31]` 切片映射写入 `ChunkVoxelData`。
2. 实现 8 线程 `importToNativeVxr`：遍历全部可用 `32³` 区块批量导入 `.vxr`，记录 `sourceArchiveDir`（支持源目录或 `.scworld` 文件路径）与映射率 / Top-10 未映射方块报告。
3. 实现 **Mode A 独立导出（`exportStandalone`）**：
   - 将当前世界快照（支持引擎程序化世界、原生 `.vxr`、乃至从 **Minecraft 导入的世界**！）按 `16×256×16` 列聚合，计算水/岩浆 `IsTop` 位域、`y=0` 基岩兜底、写入温和默认 Shaft（`0x88`）与 `Region {rx},{rz}.dat`，写出极简 `Project.xml`；
   - 若用户勾选导出为 `.scworld`，自动将生成目录打包为 `<ExportName>.scworld`。
4. 实现 **Mode B 非破坏性 Patch 导出（`exportPatch`）**：
   - 仅当 `meta.sourceFormat == "survivalcraft_23"` 且 `sourceArchiveDir` 存在时激活；
   - 完整拷贝原始 SC 存档（若源是 `.scworld` 则先解包到目标目录），更新 `Project.xml` 中的 `WorldName`；
   - 收集 `editedChunks` 命中的 SC `(scX, scZ)` 列，加载原 `ScChunk16`，仅对「当前引擎 `BlockId` ≠ 原 SC 映射 `BlockId`」的体素覆写新 Cell（并刷新邻格水/岩浆 `IsTop`），保留全部未修改格的原始 32-bit 值与 Shaft 温湿度；
   - 将变更的 Region 文件原子写回；若目标为 `.scworld` 则额外打包输出。

### Step S3：集成 `Application`、CLI 与 ImGui 页签 UI
1. 在 `Application` 初始化时向 `WorldCodecRegistry` 注册 `SurvivalcraftCodec`。
2. 重构 `DebugUi` 的外部导入/导出面板为双 Tab（`Minecraft 1.20.1` | `Survivalcraft 2.4`），默认扫描 `C:\VD\Projects\SurvivalcraftApi1951\Survivalcraft.Windows\bin\Debug\doc\Worlds` 下的所有存档目录与 `.scworld` 文件。
3. 增加 CLI 自动化参数：`--import-sc <path>`、`--export-sc <name>`、`--patch-sc <name>`、`--scworld`（导出为 `.scworld` 单文件）。

### Step S4：编译与自动化验证
- 按项目规范在修改头文件后执行 `--clean-first` 编译 Debug & Release，确保 **0 编译警告**；
- 运行 `--validation --smoke-frames` 确认 **0 Vulkan Validation 错误与警告**；
- 执行无头/冒烟导入导出测试：
  1. 导入 `doc\Worlds\World` → 验证映射率 > 98%、出生点对齐、零异常；
  2. Standalone 导出当前世界到目录与 `.scworld` → 回读自检体素一致性；
  3. 修改体素后 Patch 导出 → 验证未编辑格原始 `Data` 位域 100% 保留、`Project.xml` 实体完整。

### Step S5：Survivalcraft 真机联调验证
1. 启动 `C:\VD\Projects\SurvivalcraftApi1951\Survivalcraft.Windows\bin\Debug\Survivalcraft.exe`：
   - 直接在世界列表打开 **Patch 导出**的目录存档，验证玩家背包、海鸥/船只实体均完好，引擎中所做的方块破坏/建造精准生效；
   - 直接在世界列表打开 **Standalone 导出**的目录存档，验证光照重算正常、水体表面平整、火把竖立、无崩溃；
   - 通过游戏内 **Import World** 导入本引擎生成的 **`.scworld`** 文件，验证一键解包加载正常。
2. 跨游戏彩蛋验证：在本引擎导入 Minecraft 1.20.1 存档 → Standalone 导出为 Survivalcraft 2.4 存档 → 在 `Survivalcraft.exe` 中漫游 Minecraft 地形！

---

## 6. 关键避坑清单

1. **Raw Deflate vs Zlib（最容易踩坑）**：Survivalcraft `DeflateStream` 是无头的 raw Deflate，`miniz` 解压必须传 flags = `0`，压缩不得传 `TDEFL_WRITE_ZLIB_HEADER`，否则游戏加载必报 `Corrupt chunk data` / `InvalidDataException`。
2. **体素遍历顺序**：RLE 流是 **Y 外层 → Z 中层 → X 内层**（`DecompressChunkData` 中 `num2=x` 先满、`num4=z` 次满、`num3=y` 最后满），切勿误按 X-Z-Y 或 Y-X-Z 解码，否则每个 16×16 区块内部会转置错位。
3. **负数坐标移位**：C++ 中对负整数使用 `floorDiv(scChunkX, 16)` 和 `floorMod(scChunkX, 16)`（与我们 `core/types.h` 一致），避免依赖带符号右移的平台行为差异（例如 `Region -1,2.dat` 中 `rx = -1`）。
4. **Fluid `IsTop` 与 Torch 朝向**：导出水(18)/岩浆(92) 时必须根据 `(x, y+1, z)` 是否为同类流体设置 `data = 0x10`（顶部水面），火把(31) 必须设 `data = 4`（地面插立），否则水面高度异常或火把悬空歪斜。
5. **`WorldsManager.MaxAllowedWorlds = 30`**：Survivalcraft 列表最多展示 30 个世界，测试导出时避免在 `doc\Worlds` 下堆积过多临时目录。
6. **MSVC + Ninja 头文件追踪**：修改 `.h` 文件后务必使用 `cmake --build --preset ... --clean-first` 全量重编。
