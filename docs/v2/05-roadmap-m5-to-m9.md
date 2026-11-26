# v2 / 05 - 实施路线图与验收清单（M5–M9）

## 1. 分阶段实施计划与文件变更清单

### M5：方块扩容 + 高度对齐 `[-64, 319]` + 3D DDA 破坏/放置
- **核心改动**：
  - `src/assets/block_registry.h/.cpp`：扩容至 64+ 方块，加入 `namespacedId` 双向映射、`BlockShape::CrossQuad`、`selectable`、`emission`；
  - `src/assets/texture_pack.cpp`：加载全部 64+ 种已核验的 Quadral 贴图（含多种树叶着色、矮草/花草、熔岩首帧裁剪、玻璃、深板岩矿石等）；
  - `src/voxel/terrain_gen.h/.cpp`：高度扩展至 `chunkY ∈ [-2, 11]`（`y ∈ [-64, 319]`），新增地下深板岩层、岩脉、深层矿石、熔岩底池、地表花草植被与多树种（橡树/白桦/云杉）；
  - `src/voxel/chunk_mesher.cpp`：支持 `CrossQuad` 十字面与自发光标记；
  - `src/voxel/raycast.h/.cpp`（新增）：3D Amanatides-Woo DDA 射线步进；
  - `src/voxel/world.h/.cpp`：实现 `getBlock` / `setBlock`（CoW 64KB 拷贝 + `dirtyOnDisk` + 边界邻块标脏 + 0 帧延迟优先重建）；
  - `shaders/debug_line.vert/.frag`（新增）+ `src/render/renderer.h/.cpp`：绘制选中方块线框；
  - `src/ui/debug_ui.h/.cpp` + `src/app/application.cpp`：十字准星、快捷栏（1–9/滚轮）、方块选择器、左键破坏/右键放置/中键吸管。
- **验收标准**：
  - 自由挖掘/搭建无延迟、跨区块边界挖块无裂缝/AO 断层；
  - 深入地下 `y < 0` 可见深板岩与深层矿石，地表可见多树种与花草；
  - Debug 120 帧冒烟测试 Vulkan Validation **0 Error / 0 Warning**。

---

### M6：GPU Mega-Buffer + Compute 视锥剔除 + `vkCmdDrawIndexedIndirectCount`
- **核心改动**：
  - `src/render/vk_context.cpp`：启用 Vulkan 1.2/1.3 `shaderDrawParameters`、`drawIndirectCount`、`multiDrawIndirect`；
  - `src/render/gpu_chunk_pool.h/.cpp`（新增）：256 MB `DEVICE_LOCAL` Mega Vertex Buffer + `VmaVirtualBlock` 子分配 + 48/64B `ChunkGpuMeta` SSBO 与空闲槽位管理；
  - `shaders/cull_chunks.comp`（新增）：Compute 视锥剔除 + 原子写入 `VkDrawIndexedIndirectCommand`（支持 `Freeze Frustum`）；
  - `shaders/voxel.vert`：删除 per-chunk Push Constants，改由 `chunks[gl_BaseInstance]` 读取 `chunkOrigin`；
  - `src/render/renderer.h/.cpp`：集成 Compute 剔除通道、Sync2 屏障、`vkCmdDrawIndexedIndirectCount`（Opaque + Water 各 1 次）与非阻塞 8B 计数回读；
  - `src/ui/debug_ui.cpp`：展示 GPU 剔除前/后实时 Draw Count、Mega-Buffer 使用率与碎片情况。
- **验收标准**：
  - 全屏渲染 `Render Distance = 12` 时 Draw Calls 恒定 **≤ 5 次**（Sky + Opaque Indirect + Water Indirect + Selection Box + ImGui）；
  - 勾选 `Freeze Frustum` 侧飞可直观验证 GPU 剔除精准无误切；
  - 高速连续飞行 2 分钟，Mega-Buffer `VmaVirtualBlock` 占用稳定无泄漏、Validation **0 Error / 0 Warning**。

---

### M7：可扩展 Codec 架构（`IVoxelWorldCodec`）与原生 `.vxr` 区域持久化存档
- **核心改动**：
  - `src/io/block_codec.h`（新增）：`CanonicalBlock`、`BlockMapper`；
  - `src/io/world_codec.h`（新增）：`IVoxelWorldCodec`、`WorldCodecRegistry`、`WorldMetadata`；
  - `src/io/native_region_codec.h/.cpp`（新增）：`r.rx.rz.vxr` 区域文件读写（Palette + BitPack + `miniz` 压缩）、`world.meta` 原子保存；
  - `src/io/world_persistence.h/.cpp`（新增）：独立异步 I/O 线程、增量脏区块卸载保存/30s 自动保存/退出安全刷盘；
  - `src/voxel/world.h/.cpp`：流式加载优先查盘再走地形生成；
  - `src/ui/debug_ui.cpp`：新增 **World & Saves** 面板（新建/切换/保存存档、显示脏区块数与磁盘占用）。
- **验收标准**：
  - 破坏与建造后点击保存或直接关闭退出，重启进入同一存档建筑与地形改动 **100% 还原**；
  - 仅修改过的区块写盘，纯飞行探索不产生冗余磁盘膨胀；
  - 支持中文存档目录名正常读写。

---

### M8：Minecraft 1.20.1 Anvil 导入器（`NBT` + `.mca`）
- **核心改动**：
  - `src/io/nbt.h/.cpp`（新增）：纯 C++20 大端序 NBT 解析/序列化 + Gzip/Zlib（基于 `miniz`）封装；
  - `src/io/mc_anvil_codec.h/.cpp`（新增）：实现 `IVoxelWorldCodec` 读路径——解析 `level.dat`、`region/r.*.mca`、MC 1.16+ 非跨 64-bit `block_states.data` 解码、`16³×8 -> 32³` 转换与方块映射；
  - `src/ui/debug_ui.cpp`：扫描 `C:\VD\Software\PCL\.minecraft\versions\1.20.1-Fabric 0.19.5\saves`，展示世界列表（如 `新的世界`、`新的世界 (1)`），支持一键导入并显示映射统计报告。
- **验收标准**：
  - 成功导入本机 `新的世界` 存档并在引擎内自由飞行游览；
  - 中文目录路径无乱码、地形高度 `[-64, 319]` 与原版一致、贴图/矿石/树木/水面还原自然；
  - 附带 NBT 单元测试/冒烟校验（round-trip 编解码一致）。

---

### M9：Minecraft 1.20.1 存档导出（独立导出 + 非破坏性回写）
- **核心改动**：
  - `src/io/mc_anvil_codec.h/.cpp`：补全 `IVoxelWorldCodec` 写路径——`level.dat` 生成、`32³ -> 16³×8` 拆分、MC 1.16+ bit-pack 编码、`Heightmaps` 计算、`isLightOn = 0`、扇区对齐 `.mca` 写出；
  - 实现**非破坏性补丁导出（Patch Export）**：基于导入来源的原始存档拷贝并仅更新修改过的 Section NBT，保护实体/箱子/群系/未实现方块；
  - `src/ui/debug_ui.cpp`：提供“导出为新建 MC 1.20.1 存档”与“补丁回写导出为新副本”按钮及导出进度/结果反馈。
- **验收标准**：
  - 引擎生成的世界导出到 `C:\VD\Software\PCL\.minecraft\versions\1.20.1-Fabric 0.19.5\saves\<export_name>` 后，使用你的 **Minecraft 1.20.1 Fabric 客户端可直接加载进入且光照正常、无报错崩溃**；
  - 导入 `新的世界` -> 在引擎内挖/建一个地标建筑 -> 补丁导出副本 -> 在 MC 1.20.1 客户端打开副本，可见新建筑且原有物品/实体/未实现方块完好无损！

---

## 2. v2 关键避坑清单

1. **Windows 中文路径**：严禁 `path.string().c_str()` 传给 `fopen`；所有文件流一律用 `std::ifstream(path)` / `std::ofstream(path)` 或 `_wfopen(path.c_str(), ...)`。
2. **MC 1.16+ 位打包不跨 `int64_t` 边界**：`entriesPerLong = 64 / bitsPerEntry`，剩余高位填充 0；若误按 MC 1.15 跨边界算法写会导致导入/导出全图乱码。
3. **Mega-Buffer 虚拟块延迟释放**：替换区块网格时，旧 `VmaVirtualAllocation` 必须等 2 帧 Fence 后再 `vmaVirtualFree`，否则新上传的区块可能覆盖 GPU 正在绘制的顶点区间造成画面闪烁。
4. **`vkCmdDrawIndexedIndirectCount` 的 `vertexOffset` 符号**：`VkDrawIndexedIndirectCommand::vertexOffset` 为 `int32_t`（上限 `2,147,483,647` 顶点 = 16 GB），注意 `byteOffset / 8` 转 `int32_t` 时确保 8-byte 严格对齐。
5. **MC 导出光照**：导出区块必须设 `isLightOn = 0`（`TAG_Byte`），否则 MC 客户端会直接信任空光照数组导致整个导出世界漆黑一片。
