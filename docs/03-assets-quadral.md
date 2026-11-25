# 03 - Quadral 材质包加载与方块注册表

本引擎 v1 临时使用本地材质包：
`C:\VD\CProjects\1.21.4-Quadral v.6.3.01.zip`

经检查，该压缩包包含 4,930 个条目，其中 `assets/minecraft/textures/block/` 下共有 **1,465 张 PNG 贴图**和 **54 个 `.mcmeta` 动画描述文件**。基础方块分辨率统一为 **`16×16`**。

---

## 1. 读取方案：运行时内存直读 ZIP

不建议在仓库中解压该材质包（既增加 4,930 个散碎小文件，也避免版权素材被误提交到 Git）。

实现流程：
1. `ZipReader` 使用 **miniz** (`mz_zip_reader_init_file`) 打开 `.zip` 文件。
2. 按 `BlockRegistry` 需要的贴图路径（如 `assets/minecraft/textures/block/stone.png`），用 `mz_zip_reader_extract_file_to_heap` 解压到内存缓冲。
3. 使用 **`stbi_load_from_memory(..., &w, &h, &channels, 4)`** 强制解码为 `RGBA8`。
4. 全部加载完成后立即关闭 zip 句柄并释放临时内存，整个过程仅需约 **10~20 ms**。
5. **Fallback 保护**：若某贴图找不到或 zip 路径无效，自动生成 `16×16` 紫黑棋盘格（Missing Texture）作为 Layer 0，保证引擎永不因缺贴图崩溃。

---

## 2. v1 方块注册表（全部贴图已验证存在）

v1 定义 `BlockId = uint16_t`（`0` 固定为 `Air`），先接入以下 16 种核心方块，覆盖地形、海洋、地下、矿石、树木与建筑调试：

| ID | 名称 | 渲染类型 | 顶面 (`+Y`) | 底面 (`-Y`) | 侧面 (`±X, ±Z`) | 特殊处理 |
| :-: | :--- | :--- | :--- | :--- | :--- | :--- |
| 0 | `Air` | None | - | - | - | 不可见、非实心 |
| 1 | `Bedrock` | Opaque | `bedrock.png` | 同顶 | 同顶 | 16×16 |
| 2 | `Stone` | Opaque | `stone.png` | 同顶 | 同顶 | 16×16 |
| 3 | `Dirt` | Opaque | `dirt.png` | 同顶 | 同顶 | 16×16 |
| 4 | `Grass` | Opaque | `grass_block_top.png` | `dirt.png` | `grass_block_side.png` + `grass_block_side_overlay.png` | **顶面灰度着色；侧面叠加层着色后与底图预合成** |
| 5 | `SnowGrass` | Opaque | `snow.png` | `dirt.png` | `grass_block_snow.png` | 16×16（雪地地表） |
| 6 | `Sand` | Opaque | `sand.png` | 同顶 | 同顶 | 16×16 |
| 7 | `Gravel` | Opaque | `gravel.png` | 同顶 | 同顶 | 16×16 |
| 8 | `Clay` | Opaque | `clay.png` | 同顶 | 同顶 | 16×16 |
| 9 | `Snow` | Opaque | `snow.png` | 同顶 | 同顶 | 16×16 |
| 10 | `Water` | Transparent | `water_still.png` | 同顶 | 同顶 | **原图 `16×256` 裁取顶部 `16×16` + 乘水体蓝着色 + 设半透明 Alpha** |
| 11 | `OakLog` | Opaque | `oak_log_top.png` | `oak_log_top.png` | `oak_log.png` | 16×16 |
| 12 | `OakLeaves` | AlphaTest | `oak_leaves.png` | 同顶 | 同顶 | **灰度着色 + `discard` 镂空** |
| 13 | `Cobblestone` | Opaque | `cobblestone.png` | 同顶 | 同顶 | 16×16 |
| 14 | `OakPlanks` | Opaque | `oak_planks.png` | 同顶 | 同顶 | 16×16 |
| 15 | `CoalOre` | Opaque | `coal_ore.png` | 同顶 | 同顶 | 16×16 |
| 16 | `IronOre` | Opaque | `iron_ore.png` | 同顶 | 同顶 | 16×16 |

> 以上所有 PNG 文件路径均已通过脚本在 `1.21.4-Quadral v.6.3.01.zip` 中逐一验证存在。

---

## 3. 四个必须处理的像素预处理规则

所有预处理均在 CPU 加载阶段完成，产出标准的 `16×16 RGBA8` 像素切片，按序写入 GPU `Texture2DArray`：

### 3.1 动画竖条图裁剪（Animated Strip）
- 例如 `water_still.png` 尺寸为 `16×256`（即 16 帧竖排，附带 `water_still.png.mcmeta`）。
- 加载器判定规则：若 `w == 16 && h > 16 && (h % 16 == 0)`，v1 直接拷贝前 `16 * 16 * 4` 字节（第 0 帧）。
- 若未来接入非 16×16 材质包（如 32×32），以 `tileSize = w` 作为统一瓦片尺寸，取 `w × w` 顶部第一帧。

### 3.2 灰度图生物群系着色（Tinting）
Minecraft 资源包中，草顶、草侧叠加层、树叶、水面均为灰度图，运行时由生态色乘算上色。v1 先采用固定默认生态色（在 sRGB 空间下按通道相乘并归一化）：
- 草地默认色：`RGB(121, 192, 90)`（Plains 草绿）
- 橡树叶默认色：`RGB(89, 174, 48)`（略深于草地以增加层次）
- 水体默认色：`RGB(63, 118, 228)`，同时覆盖 Alpha 为 `180`（约 0.70 不透明度）

```cpp
pixel.r = static_cast<uint8_t>((pixel.r * tint.r) / 255);
pixel.g = static_cast<uint8_t>((pixel.g * tint.g) / 255);
pixel.b = static_cast<uint8_t>((pixel.b * tint.b) / 255);
```

### 3.3 草方块侧面双层预合成（Overlay Compositing）
草方块侧面由两张图组成：
1. 底图：`grass_block_side.png`（泥土底色）
2. 叠加层：`grass_block_side_overlay.png`（灰度草边，带透明通道）

CPU 预合成步骤：
1. 先对 `grass_block_side_overlay.png` 应用草地默认着色；
2. 逐像素按 `srcAlpha` 混合到底图：`out.rgb = lerp(base.rgb, tintedOverlay.rgb, overlay.a / 255.0f)`，`out.a = 255`；
3. 将合成结果存入 `Texture2DArray` 单独一层。这样渲染草方块侧面只需要 **1 次采样、0 额外 Draw Call**。

### 3.4 Alpha-Test 树叶的 Mipmap Alpha 修正（防远处变秃）
- 像 `oak_leaves.png` 这类镂空贴图，在生成低级 Mipmap 时直接做均值滤波会导致 Alpha 普遍低于 `0.5`，远处树冠会出现明显变稀疏甚至消失。
- **简单有效解法**：生成树叶层的 Mipmap 时，保持 Alpha 覆盖率（统计原图 `a >= 128` 像素比例，适当缩放该层 mip 的 Alpha 或在 CPU 手动生成 box filter mip 时对 Alpha 做 `max` 倾向加权），或者先限制 `maxLod = 2.0f`。

---

## 4. `BlockRegistry` 数据结构示意

```cpp
enum class BlockRenderLayer : uint8_t {
    None = 0,
    Opaque,
    AlphaTest,
    Transparent
};

struct BlockDef {
    BlockId          id;
    std::string      name;
    BlockRenderLayer renderLayer;
    bool             isSolid;      // 影响邻居面是否被剔除
    bool             castsAO;      // 是否对邻近方块产生顶点 AO（水=false，树叶=true）
    uint16_t         faceLayer[6]; // +X, -X, +Y, -Y, +Z, -Z 对应的 Texture2DArray 层号
};
```

**面剔除通用规则**（由 `BlockDef` 驱动，零硬编码分支）：
- 若当前方块是 `Opaque`：当邻居是 `Opaque` 时剔除该面；当邻居是 `Air` / `AlphaTest` / `Transparent` 时**保留**该面。
- 若当前方块是 `AlphaTest`（树叶）：当邻居是 `Opaque` 时剔除；邻居为树叶时 v1 保留（Fancy 树叶效果，层次更自然）。
- 若当前方块是 `Transparent`（水）：当邻居是同种方块（水）或 `Opaque` 时剔除，避免水体内部出现多余网格面。
