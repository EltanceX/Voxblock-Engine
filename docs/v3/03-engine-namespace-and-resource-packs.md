# v3 / 03 - `engine:*` 命名空间统一、规范化资源包格式与运行时热切换规范（P0–P3）

本文档定义本引擎将内置方块与物品命名空间统一为 `engine:*`、制定面向自制风格化材质包的原生资源包规范（**Engine Pack v1**）、保留 Minecraft 资源包兼容适配器，并实现运行时 GPU 热切换与模板一键导出的完整技术方案与分步实施路线。

---

## 1. 设计目标与核心原则

1. **引擎内部命名空间彻底独立**：所有内置方块（81 种）与物品/工具（16+ 种）统一采用 `engine:<key>`（如 `engine:stone`、`engine:grass_block`、`engine:diamond_pickaxe`），不再在引擎核心数据结构、UI 展示与新建原生 `.vxr` 存档中硬编码 `minecraft:`。
2. **零破坏向后兼容**：
   - 旧 `.vxr` 存档（chunk palette 中存有 `minecraft:*`）可直接读取；
   - Minecraft 1.20.1 导入与 Standalone / Patch 导出 100% 保持合法 `minecraft:*` 协议；
   - Survivalcraft 2.4 导入与导出完全不受影响。
3. **面向风格化美术创作的原生资源包格式（Engine Pack v1）**：
   - 同时支持**文件夹**（美术边画边按热重载实时预览）与 **`.zip` / `.vxpack`** 压缩包；
   - 突破 `16×16` 限制，支持 **`16 / 32 / 64 / 128`** 多分辨率贴图与 **`nearest` / `linear`** 采样模式；
   - 支持 **`tintMode`**（允许风格化手绘贴图直接带色彩，不再强制按 MC 灰度贴图乘色）；
   - **约定优于配置 + 三级回退链**：仅需极简 `pack.json` + 替换想改的 PNG 即可生效，缺失贴图自动回退；
   - **一键导出模板包**：直接将当前 81 方块 + 16 物品按规范结构导出为可编辑模板目录，方便制作全新风格化资源包。
4. **运行时零重启 GPU 热切换**：在 ImGui 界面一键切换或热重载资源包，安全重建 Vulkan `TextureArray`、`IconAtlas` 与 ImGui 纹理句柄，保持当前世界区块与快捷栏状态不丢失，且满足 **0 Vulkan Validation 错误/警告**。

---

## 2. 命名空间统一方案（`engine:*`）

### 2.1 规范 ID 定义

| 类别 | 原 ID 示例 | 统一后规范 ID | 说明 |
| :--- | :--- | :--- | :--- |
| 内置方块（81 种） | `minecraft:stone` / `minecraft:grass_block` / `minecraft:short_grass` | `engine:stone` / `engine:grass_block` / `engine:short_grass` | `BlockDef::namespacedId` 全部以 `engine:` 为前缀 |
| 内置 2D 工具/材料（16+ 种） | `minecraft:brush` / `minecraft:diamond_pickaxe` / `minecraft:apple` | `engine:brush` / `engine:diamond_pickaxe` / `engine:apple` | `ItemDef::namespacedId` 全部以 `engine:` 为前缀 |

### 2.2 兼容性保障机制

1. **读取侧自动别名（[block_registry.cpp](file:///c:/VD/CProjects/voxel_engine/src/assets/block_registry.cpp)）**：
   - `BlockRegistry::registerBlock(def)` 注册 `"engine:<key>"` 时，自动派生并注册只读兼容别名 `"minecraft:<key>"`；
   - 保留必要的历史兼容别名（如 `minecraft:cave_air` / `minecraft:void_air` → `Block::Air`，`minecraft:grass` / `minecraft:tall_grass` / `minecraft:fern` → `Block::ShortGrass`，`minecraft:snow` → `Block::Snow`，`engine:grass` → `Block::ShortGrass`）；
   - `ItemRegistry::registerItem(def)` 同样为 `"engine:<key>"` 自动注册 `"minecraft:<key>"` 查找别名，避免历史配置失效。
2. **MC 1.20.1 导出协议转换（[mc_anvil_codec.cpp](file:///c:/VD/CProjects/voxel_engine/src/io/mc_anvil_codec.cpp)）**：
   - 新增辅助函数 `toMinecraftBlockName(BlockId id, const BlockRegistry& registry)`：
     - 显式处理 MC 1.20.1（DataVersion 3465）特例：`Block::ShortGrass` → `"minecraft:grass"`，`Block::SnowGrass` → `"minecraft:grass_block"`（附 `snowy="true"`）；
     - 通用规则：将 `"engine:<key>"` 前缀转换为 `"minecraft:<key>"` 后写入 `.mca` NBT `palette[].Name`；
   - `makeMcBlockStateNbt()` 不再直接透传 `registry.get(id).namespacedId`，确保 MC 1.20.1 真机读取 100% 合法。
3. **原生 `.vxr` 持久化（[native_region_codec.cpp](file:///c:/VD/CProjects/voxel_engine/src/io/native_region_codec.cpp)）**：
   - 写入新 chunk palette 时自然输出 `engine:*`；
   - 读取旧 `.vxr` 存档中的 `minecraft:*` 字符串时，通过 `BlockRegistry::findByNamespace()` 的自动别名无缝解析为同一 `BlockId`。

---

## 3. 规范化资源包格式：`Engine Pack v1`

所有资源包默认存放于引擎根目录 `packs/`（可通过配置或 UI 指定扫描目录），单个资源包可以是**普通文件夹**，也可以是 **`.zip` / `.vxpack`** 压缩包（ZIP 根目录直接放 `pack.json`，或允许包含单层顶层包装目录）。

### 3.1 标准目录结构

```text
packs/
├── my_stylized_pack/               # 裸目录（推荐开发期使用，支持热重载）或 .zip / .vxpack
│   ├── pack.json                   # [必填] 资源包元数据与全局渲染参数
│   ├── pack_icon.png               # [可选] 预览图标（任意正方形 PNG）
│   ├── blocks.json                 # [可选] 逐方块覆写（各面贴图、染色、透明、发光）
│   └── textures/
│       ├── blocks/                 # [按约定自动匹配] PNG 文件名对应标准贴图 key
│       │   ├── stone.png
│       │   ├── dirt.png
│       │   ├── grass_block_top.png
│       │   ├── grass_block_side.png
│       │   ├── oak_log.png
│       │   ├── oak_log_top.png
│       │   ├── water_still.png
│       │   └── ...
│       └── items/                  # [按约定自动匹配] 2D 工具与材料图标
│           ├── brush.png
│           ├── diamond_pickaxe.png
│           ├── apple.png
│           └── ...
└── 1.21.4-Quadral v.6.3.01.zip     # [外部兼容] 标准 Minecraft 资源包（自动识别 pack.mcmeta）
```

### 3.2 `pack.json` 规范（Format v1）

```json
{
  "format": 1,
  "id": "stylized_painterly",
  "name": "Stylized Painterly",
  "author": "YourName",
  "version": "1.0.0",
  "description": "32x hand-painted stylized voxel pack",
  "tileSize": 32,
  "filter": "nearest",
  "tintMode": "none",
  "fallbackPack": ""
}
```

| 字段 | 类型 | 默认值 | 说明 |
| :--- | :--- | :--- | :--- |
| `format` | int | `1` | 资源包格式版本号（当前固定为 `1`） |
| `id` | string | 文件夹名 | 唯一短标识（ASCII 小写字母、数字、下划线） |
| `name` | string | `id` | UI 显示名称（支持 UTF-8 中文） |
| `author` | string | `""` | 作者信息 |
| `version` | string | `"1.0.0"` | 语义化版本号 |
| `description` | string | `""` | 简介，展示在资源包列表 Tooltip / 详情中 |
| `tileSize` | int | `0`（自动） | 单块贴图分辨率，支持 `16 / 32 / 64 / 128`；设为 `0` 时自动按首张有效方块贴图宽度对齐到最近的合法值（默认 `16`）；单张贴图尺寸与 `tileSize` 不同时自动缩放适配 |
| `filter` | string | `"nearest"` | GPU 放大滤镜：`"nearest"`（锐利像素风）或 `"linear"`（平滑手绘/油画/卡通风格化）；缩小统一使用三线性 Mipmap |
| `tintMode` | string | `"none"` | 群系/流体染色策略：<br>- `"none"`：原生风格化包默认，PNG 直接画最终颜色，引擎不额外乘色；<br>- `"mc_grayscale"`：MC 灰度贴图模式，自动对草地/树叶/水/冰应用群系乘色与草侧叠加合成；<br>- `"auto"`：若存在 `grass_block_side_overlay.png` 则按 MC 模式合成，否则按直出色彩 |
| `fallbackPack` | string | `""` | 可选基础回退包（`packs/` 内相对路径或包 `id`），当前包缺失某张贴图时优先从回退包加载 |

### 3.3 `blocks.json` 可选覆写规范

不需要为 81 个方块逐一写配置——引擎内置完整默认贴图约定；仅当需要自定义某个方块的贴图布局、色彩染色或材质效果时，在 `blocks.json` 中覆写对应 `engine:*` 条目即可：

```json
{
  "blocks": {
    "engine:grass_block": {
      "top": "grass_block_top.png",
      "bottom": "dirt.png",
      "side": "grass_block_side.png",
      "sideOverlay": "grass_block_side_overlay.png",
      "topTint": "#82D25F",
      "sideOverlayTint": "#82D25F"
    },
    "engine:water": {
      "all": "water_still.png",
      "tint": "#5FAFFFB2"
    },
    "engine:glowstone": {
      "all": "glowstone.png",
      "emission": 15
    }
  }
}
```

- **面键缩写**：支持 `"all"`、`"top"` / `"bottom"` / `"side"`、`"front"`，以及 6 面独立键 `"pos_x"` / `"neg_x"` / `"pos_y"` / `"neg_y"` / `"pos_z"` / `"neg_z"`（具体面覆盖通用键）；
- **颜色十六进制**：支持 `#RRGGBB`（不改 Alpha）与 `#RRGGBBAA`（同时覆写 Alpha，适合自定义水/冰透明度）；
- **垂直帧动画条带**：若某张 PNG 高是宽的整数倍（如 `32×512` 的 `water_still.png`），自动截取顶部首帧正方形。

### 3.4 三级贴图回退链（Fallback Chain）

加载每一张方块/物品贴图时严格按以下顺序查找，避免创作者仅替换部分方块时满屏紫黑格：
1. **当前激活资源包**（`textures/blocks/<name>` 或 MC 包的 `assets/minecraft/textures/block/<name>`）；
2. **回退资源包**（`pack.json` 指定的 `fallbackPack`，或全局配置的默认基础包如 Quadral）；
3. **引擎程序化兜底**：方块使用紫黑棋盘缺失块（或可辨识纯色占位），2D 物品使用现有程序化图标生成器。

---

## 4. 架构与模块设计

### 4.1 统一只读资产接口 `IPackArchive`（`src/assets/pack_archive.h/.cpp`）

将“目录”与“ZIP”完全抽象统一，支持 UTF-8 路径（中文目录名/包名安全）：
- `DirectoryPackArchive`：基于 `std::filesystem::path` 直接读盘（支持开发期随时修改 PNG 后热重载）；
- `ZipPackArchive`：封装现有 `ZipReader`（自动处理 ZIP 内可选单层顶层文件夹前缀，兼容部分打包带根目录的 ZIP）；
- 统一接口：`bool open(const std::filesystem::path& path)`、`bool hasFile(std::string_view relPath) const`、`bool readFile(std::string_view relPath, std::vector<uint8_t>& outBytes) const`、`bool isDirectory() const`。

### 4.2 纯 C++20 轻量 JSON 解析器（`src/assets/mini_json.h/.cpp`）

延续本引擎 `nbt` 与 `sc_project_xml` 的零重依赖风格：
- 支持完整 RFC 8259 JSON（Object / Array / String 含 `\uXXXX` 与常见转义 / Number / Bool / Null）+ 允许 `//` 行注释（方便美术手写 `pack.json` / `blocks.json`）；
- 代码精简（约 250–350 行）、严格 `/W4` 0 警告、独立单测覆盖。

### 4.3 资源包管理器与模板导出器（`src/assets/resource_pack_manager.h/.cpp`）

```cpp
enum class ResourcePackFormat : uint8_t {
    EngineNativeV1 = 0, // pack.json + textures/blocks|items/
    MinecraftLegacy     // pack.mcmeta + assets/minecraft/textures/block|item/
};

enum class TextureFilterMode : uint8_t {
    Nearest = 0, // Crisp pixel-art magnification
    Linear  = 1  // Smooth stylized / hand-painted magnification
};

struct ResourcePackInfo {
    std::string           id;
    std::string           name;
    std::string           author;
    std::string           version;
    std::string           description;
    ResourcePackFormat    format       = ResourcePackFormat::EngineNativeV1;
    uint32_t              tileSize     = 16;
    TextureFilterMode     filter       = TextureFilterMode::Nearest;
    std::filesystem::path path;
    bool                  isDirectory  = false;
};
```

核心能力：
- `scanPacks(packsRootDir, extraExternalPaths)`：扫描 `packs/` 下所有目录与 `.zip` / `.vxpack`（以及 CLI `--pack` 或默认外部路径），自动识别 `EngineNativeV1` 或 `MinecraftLegacy`；
- `loadPack(packPath, fallbackPackPath, outRegistry, outTextures, outItemRegistry, outActiveInfo)`：
  - 统一加载 81 个 `engine:*` 方块与 16 个 `engine:*` 物品；
  - 保证 `BlockId (0..80)` 与 `ItemId (0..96)` 编号严格稳定，热切换时内存体素与 9 格 Hotbar 零错位；
- `exportTemplatePack(dstDir, sourceTextures, sourceRegistry, sourceItems, packName, targetTileSize)`：
  - 一键将当前已加载的 81 方块贴图 + 16 物品图标按 `Engine Pack v1` 规范导出至 `packs/<name>/`（生成带注释/规范格式的 `pack.json`、`blocks.json` 样例、`textures/blocks/*.png`、`textures/items/*.png`），PNG 写入直接复用 `stb_image_write.h`（vcpkg 的 `stb` 包已自带！）。

### 4.4 GPU 多分辨率与热切换管线

1. **`TextureArray`（[texture_array.h](file:///c:/VD/CProjects/voxel_engine/src/render/texture_array.h) / [texture_array.cpp](file:///c:/VD/CProjects/voxel_engine/src/render/texture_array.cpp)）**：
   - `TexturePackData` 新增 `TextureFilterMode filter = TextureFilterMode::Nearest;`；
   - 根据 `packData.tileSize`（`16/32/64/128`）动态计算 mip 层级，根据 `packData.filter` 设置 `VkSamplerCreateInfo::magFilter`（`VK_FILTER_NEAREST` 或 `VK_FILTER_LINEAR`）；
   - `TextureArray::init()` 在重建前自动先调用 `shutdown()` 释放旧 `VkImage` / `VmaAllocation` / `VkImageView` / `VkSampler`。
2. **`IconAtlas`（[icon_atlas.cpp](file:///c:/VD/CProjects/voxel_engine/src/render/icon_atlas.cpp)）**：
   - 确认 3D 等轴测方块采样与 2D 图标缩放完全基于 `packData.tileSize` 及 `ItemRegistry` 实际图标尺寸（支持 `16/32/64/128` 风格化图标清晰缩放到 `64×64` Atlas 槽位，避免写死 `16`）。
3. **ImGui 纹理安全刷新（[debug_ui.h](file:///c:/VD/CProjects/voxel_engine/src/ui/debug_ui.h) / [debug_ui.cpp](file:///c:/VD/CProjects/voxel_engine/src/ui/debug_ui.cpp)）**：
   - 新增 `DebugUi::refreshIconAtlasTexture(const Renderer& renderer)`：
     - 调用方已 `vkDeviceWaitIdle`；
     - 若旧 `m_iconAtlasDescSet != VK_NULL_HANDLE`，先调用 `ImGui_ImplVulkan_RemoveTexture(m_iconAtlasDescSet)`；
     - 再调用 `ImGui_ImplVulkan_AddTexture(sampler, imageView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)` 注册新句柄；
   - `HudUi` 与 `EditorUi` 每帧通过 `m_debugUi.iconAtlasTextureId()` 读取最新句柄，热切换后 Hotbar / 背包 / 笔刷材质预览立即同步更新，**0 悬空描述符、0 Validation 错误**。
4. **`Application::switchResourcePack(const std::filesystem::path& packPath)`**：
   - 暂停/等待在途 GPU 帧（`m_renderer.context().waitIdle()`）；
   - 保留当前 Hotbar 的 `ItemId` 数组；
   - 调用 `ResourcePackManager::loadPack(...)` 更新 `m_blockRegistry`、`m_texturePack`、`m_itemRegistry`；
   - `m_renderer.uploadTexturePack(m_texturePack)` → `m_renderer.uploadIconAtlas(...)` → `m_debugUi.refreshIconAtlasTexture(m_renderer)`；
   - 调用 `m_world.rebuildAllMeshes()` 异步重建网格（处理可能变化的 `faceLayers` / `emission` / `renderLayer`）。

---

## 5. 新增与修改文件清单

### 5.1 新增文件
| 文件 | 阶段 | 说明 |
| :--- | :-: | :--- |
| `src/assets/mini_json.h` / `.cpp` | P1 | 纯 C++20 轻量 JSON 解析器（支持 `//` 注释） |
| `src/assets/pack_archive.h` / `.cpp` | P1 | 统一目录与 ZIP 只读资产读取抽象（`IPackArchive`） |
| `src/assets/resource_pack_manager.h` / `.cpp` | P1, P3 | 资源包扫描、`Engine Pack v1` / MC 双格式加载与模板导出器 |
| `packs/engine_stylized_demo/` | P3 | 随仓库附带的轻量原生 `Engine Pack v1` 示例风格化测试包（用于热切换回归验证与创作参考） |

### 5.2 修改文件
| 文件 | 阶段 | 说明 |
| :--- | :-: | :--- |
| `CMakeLists.txt` | P1 | 纳入 `mini_json.cpp`、`pack_archive.cpp`、`resource_pack_manager.cpp` |
| `src/assets/block_registry.h` / `.cpp` | P0 | 切换 `engine:air` 及 `engine:*` → `minecraft:*` 自动兼容别名 |
| `src/assets/texture_pack.h` / `.cpp` | P0, P1 | 81 方块规范 ID 改为 `engine:*`；支持动态 `tileSize`、`TextureFilterMode`、`tintMode`、`blocks.json` 与三级回退 |
| `src/assets/item_registry.h` / `.cpp` | P0, P1 | 16 物品规范 ID 改为 `engine:*`；通过 `IPackArchive` 同时支持 `textures/items/*.png` 与 MC 路径，支持多分辨率图标 |
| `src/io/mc_anvil_codec.cpp` | P0 | 新增 `toMinecraftBlockName()`，保证 MC 1.20.1 导出写入合法 `minecraft:*` |
| `src/ui/debug_ui.h` / `.cpp` | P0, P2, P3 | Hotbar 默认查 `engine:*`；新增 `refreshIconAtlasTexture()` 与 `Resource Packs` 扫描/热切换/热重载/模板导出面板 |
| `src/render/texture_array.cpp` | P2 | 按 `TexturePackData::filter` 设置 `magFilter` 并支持热切换重建 |
| `src/render/icon_atlas.cpp` | P2 | 适配任意 `tileSize`（16/32/64/128）方块与 2D 物品图标烘焙 |
| `src/core/config.h` & `src/main.cpp` | P2 | 新增 `packsRootDir`（默认 `"packs"`）与 `--packs-dir` CLI 参数 |
| `src/app/application.h` / `.cpp` | P2, P3 | 接入 `ResourcePackManager`、运行时 `switchResourcePack()` / `reloadCurrentResourcePack()`（支持 `F3+T` 或按钮热重载）与模板导出 |

---

## 6. 分步实施路线（P0–P3）与验收标准

### Step P0：命名空间全面迁移 `engine:*` + MC / `.vxr` 双向兼容层
1. 将 `BlockRegistry` 全部 81 种方块与 `ItemRegistry` 全部 16 种物品的规范 `namespacedId` 统一改为 `engine:*`。
2. 在 `BlockRegistry::registerBlock` 与 `ItemRegistry::registerItem` 中自动为 `engine:<key>` 注册 `minecraft:<key>` 读取别名，确保旧 `.vxr` 存档与 MC 1.20.1 导入无缝解析。
3. 在 `MinecraftAnvilCodec` 导出路径引入 `toMinecraftBlockName()`，确保导出的 `.mca` NBT 严格使用 MC 1.20.1 `minecraft:*` 名称。
4. 更新 `InteractionState::initDefaultHotbar` 与 UI 搜索提示等处对 `minecraft:` 的硬编码引用。
5. **验收**：
   - 独立单测验证全部 81 方块与 16 物品均以 `engine:` 开头、`minecraft:*` 别名 100% 命中、MC 1.20.1 导出逆映射 100% 合法；
   - Debug & Release `--clean-first` 0 警告；`--validation --smoke-frames 30` 0 Validation 错误/警告；现有 `.vxr` 与 MC 导出冒烟测试通过。

### Step P1：`IPackArchive`、纯 C++20 JSON 与 `Engine Pack v1` 双格式加载器
1. 实现 `mini_json`（RFC 8259 + `//` 注释）与 `IPackArchive`（统一目录与 ZIP 压缩包读取，兼容顶层单目录包裹）。
2. 实现 `ResourcePackManager` 扫描器与 `Engine Pack v1` 加载器：
   - 解析 `pack.json`（`format` / `tileSize` / `filter` / `tintMode` / `fallbackPack`）与可选 `blocks.json`；
   - 支持 `16 / 32 / 64 / 128` 分辨率自动缩放与垂直动画条带裁剪；
   - 支持 `tintMode: none / mc_grayscale / auto`；
   - 实现“当前包 → 回退包 → 程序化兜底”三级回退链；
   - 保留 MC 资源包兼容适配器（自动识别 `pack.mcmeta` + `assets/minecraft/textures/`），Quadral 1.21.4 继续开箱即用。
3. **验收**：
   - 独立单元测试覆盖 `mini_json`、`DirectoryPackArchive` / `ZipPackArchive`、32×32 `Engine Pack v1` 目录包解析、`blocks.json` 面覆写与三级回退；
   - Debug & Release `--clean-first` 0 警告，启动加载 Quadral 行为与之前完全一致。

### Step P2：运行时 GPU 热切换、`IconAtlas` 多分辨率适配与 ImGui 资源包面板
1. 升级 `TextureArray` 支持 `nearest` / `linear` 采样滤镜与任意合法 `tileSize` 重建；升级 `IconAtlas` 正确采样任意 `tileSize`（16/32/64/128）的 3D 立方体与 2D 物品图标。
2. 在 `DebugUi` 实现 `refreshIconAtlasTexture()` 安全注销并重注册 ImGui Vulkan 纹理描述符，并将 `Quadral Resource Pack` 面板升级为完整的 **`Resource Packs`** 管理器界面（目录扫描、包列表、`Apply` 热切换、`Reload Current Pack` 热重载、`IconAtlas` 预览）。
3. 在 `Application` 实现 `switchResourcePack()` 与 `reloadCurrentResourcePack()`，支持 `packs/` 扫描目录与 `--packs-dir` / `--pack` 参数。
4. **验收**：
   - 启动时与运行时多次在多分辨率资源包之间反复热切换，`--validation` 全程 **0 Vulkan Validation 错误/警告**；
   - 切换后世界方块、水面、底部 Hotbar 3D/2D 图标、背包与 Edit 笔刷材质预览全部实时刷新且无槽位错乱。

### Step P3：一键导出 `Engine Pack v1` 模板 + 示例风格化包端到端验证
1. 使用 vcpkg 已自带的 `stb_image_write.h` 实现 `ResourcePackManager::exportTemplatePack()`：一键在 `packs/<name>/` 下生成完整 `pack.json`、`blocks.json` 示例、`textures/blocks/*.png` 与 `textures/items/*.png`（支持指定导出分辨率）。
2. 在 `DebugUi` 的 `Resource Packs` 面板接入 `Export Template Pack` 按钮与名称输入框，并附带一个轻量可运行的 `packs/engine_stylized_demo/` 原生风格化示例包（高对比度 32×32 风格化测试包，供直接测试热切换与作为美术参考模板）。
3. **验收**：
   - 验证“导出模板 → 扫描识别为 `[Engine v1]` → 运行时热切换到新包 → 切回 Quadral MC 包 → 修改目录内 PNG 后点 Reload 实时生效”全链路跑通；
   - Debug & Release `--clean-first` 0 警告，Vulkan Validation 0 错误/警告。

---

## 7. 关键避坑清单

1. **热切换 ImGui 纹理句柄顺序**：重建 `IconAtlas` 前必须 `vkDeviceWaitIdle`，并先 `ImGui_ImplVulkan_RemoveTexture(oldSet)` 再销毁旧 `VkImageView`/`VkSampler`，最后 `ImGui_ImplVulkan_AddTexture(newSampler, newView, ...)`，否则 Vulkan Validation 必报悬空描述符或销毁使用中资源。
2. **保持 `BlockId` / `ItemId` 索引严格不变**：热切换资源包只允许更新贴图数据、`faceLayers` 与渲染属性，严禁重排 `BlockId` 或 `ItemId`，否则内存中已加载的区块体素、Undo 历史与 Hotbar 会全部错乱。
3. **MC 1.20.1 导出严禁泄漏 `engine:` 前缀**：导出 `.mca` 前必须经过 `toMinecraftBlockName()` 映射，并补充单元测试确保所有 81 种方块导出名均以 `minecraft:` 开头。
4. **非灰度风格化包防误染色**：`Engine Pack v1` 默认 `tintMode = "none"`，避免把美术画好的绿色草地/蓝色水面再乘一次草绿/浅蓝导致色彩发暗偏色。
5. **MSVC + Ninja 头文件依赖**：修改任何 `.h` 后务必执行 `cmake --build --preset ... --clean-first`。
