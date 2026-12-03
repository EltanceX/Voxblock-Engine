# Vulkan 1.3 顺序无关透明管线设计（Minecraft 26.3 同款 Depth-Bounds + Depth-Bin OIT）

> **文档状态**：实施中（接续 `docs/v3/05-blockstates-and-mc-catalog.md` Phase B2）  
> **目标**：彻底消除染色玻璃、染色玻璃板、冰、史莱姆块与水面之间的区块间帧闪烁、多层前后遮挡错乱、相邻异色玻璃 Z-fighting 及玻璃板内部接缝，同时 **100% 保留 GPU Compute 视锥剔除 + Indirect Draw 架构（无需 CPU 排序）**。

---

## 1. 问题根因复盘

在 Phase B2 批量加入 16 色染色玻璃、16 色染色玻璃板、遮光玻璃与史莱姆块后，原有单 Pass 半透明管线暴露出三类问题：

1. **跨区块绘制顺序每帧随机抖动（水面在玻璃后闪烁）**  
   `shaders/cull_chunks.comp` 通过并发 `atomicAdd(drawCounts[1], 1u)` 将所有含半透明面的 Chunk 写入 `waterIndirectBuf`，不同 GPU 线程完成次序非确定性，导致同一帧“先水后玻璃”、下一帧“先玻璃后水”。
2. **同区块内几何静态排序 + `VK_CULL_MODE_NONE` 导致双面叠加与顺序错误**  
   - `m_voxelWaterPipeline` 全局禁用背面剔除，导致单个染色玻璃立方体同时绘制正面和背面（单块玻璃双层偏暗、且背面盖住内部相邻玻璃板）。
   - 相邻两块不同颜色的染色玻璃在共享面上同时存在正向面与反向面，造成 Z-fighting。
   - `BlockShape::Pane` 中心柱与四向连接臂在接合处存在共面内部封口，且相邻同类玻璃板未互相剔除端面，形成内部竖直/水平接缝。
3. **传统排序与 GPU-Driven 架构冲突**  
   若改用 CPU 按距离排序 Chunk 并在相机移动时实时重排近处 Chunk 索引，不仅要打断 `vkCmdDrawIndexedIndirectCount`，也无法根本解决相交半透明面（水、玻璃板、未来粒子/特效）的排序难题。

---

## 2. 参考架构：Minecraft Java Edition 26.3+ 原生 OIT

从 Minecraft Java Edition **26.3 Snapshot 2** 起，Mojang 移除了旧版多层分离的 `Improved Transparency`，转而采用基于**每像素透射率函数 $T(z)$ 重建**的原生 **Order-Independent Transparency（OIT）**（由 `osor.io` 与 Flywheel 的 Wavelet Transparency 研究演进而来，在 26.3 后续快照中优化为 `OIT_NUMBER_OF_DEPTH_BINS` 深度分桶透射率累积，并提供 `F3 + X` 实时对比开关）。

### 核心数学原理

给定像素处位于不透明深度之前的 $K$ 个半透明片元（任意绘制顺序），设片元 $i$ 的吸光度（光学厚度）为：

$$
\sigma_i = -\ln\bigl(\max(1 - \alpha_i,\ \varepsilon)\bigr) \ge 0,\quad \varepsilon = 10^{-4}
$$

则深度 $z$ 之前所有片元的累计透射率为：

$$
T(z) = \prod_{z_j < z} (1 - \alpha_j) = \exp\Bigl(-\sum_{z_j < z} \sigma_j\Bigr) = \exp\bigl(-A(z)\bigr)
$$

因为累计吸光度 $A(z)$ 是**纯加法**（满足交换律），可以在完全无序的绘制过程中累积；随后再次着色时每个片元从 $A(z)$ 读取自己前方已遮挡的透射率 $T(z)$，并以加法累加预乘颜色。

---

## 3. 引擎落地设计

### 3.1 半透明几何与背面剔除修正（OIT 与 Fallback 共用）

在进入 OIT 之前先统一几何正确性，使所有半透明 Pass 均可开启硬件 `VK_CULL_MODE_BACK_BIT`（省去 50% 无效片元光栅化）：

1. **实心半透明立方体（染色玻璃、遮光玻璃、冰、史莱姆块）**：  
   保持标准 CCW 外向面；开启 `VK_CULL_MODE_BACK_BIT` 后每块玻璃仅渲染面向相机一侧，消除单块双层叠加及相邻异色玻璃接触面 Z-fighting。
2. **水面（`Block::Water`）双侧可见性**：  
   在 `src/voxel/chunk_mesher.cpp`（Greedy 与 Naive 两条路径）中，仅当水面暴露给非实体且非半透明邻块（如空气）时，同步输出一个反向绕序的内侧面（保持朝向相机时为 CCW 正面）：
   - 水面上方俯视：硬件剔除内侧面，仅绘制顶面。
   - 水下仰视或从水内看瀑布侧面：硬件剔除顶面，仅绘制内侧面。
   - 水与染色玻璃紧贴（水族馆玻璃墙）：不生成重复内侧面，避免与玻璃内壁共面 Z-fighting。
3. **玻璃板（`BlockShape::Pane`）无缝化**：
   - `src/voxel/block_model.cpp`：`appendElementBox` 增加 `skipFaceMask`；东西直连或南北直连时合并为单盒，其余 T/L/+ 字形跳过中心柱与连接臂之间的内部重合封口。
   - `src/voxel/chunk_mesher.cpp`：`emitAllNonCubeModels` 对 `BlockShape::Pane` 的可剔除面，在水平邻块为同类玻璃板时剔除端面；在上下邻块为同类且 `connectMask` 一致时剔除上下接缝面。

---

### 3.2 对数紧致深度范围 + 16 深度分桶（4×MRT）OIT 管线

为了在“近处多层玻璃 + 远处大面积水面”并存的场景下依然拥有极高的近距分辨率，采用**对数视角深度键**：

$$
d(z_{\text{view}}) = \log_2\bigl(\max(1 / \text{gl\_FragCoord.w},\ 0.0625)\bigr)
$$

例如 2m 绿玻璃、3m 青玻璃与 80m 远处湖面落在同一像素时，线性分桶会把 2m 与 3m 压进同一个桶，而对数分桶将两者清晰分离到不同桶中；若背后无远处水面，每像素紧致区间 $[d_{\min}, d_{\max}]$ 会把全部 16 个桶自动聚焦到近处几米内。

#### 离屏资源（与 Swapchain 同分辨率，resize 时重建）

| 资源 | 格式 | 用途 | 1080p 显存 |
| :--- | :--- | :--- | ---: |
| `m_oitDepthBounds` | `VK_FORMAT_R32G32_SFLOAT`（若不支持 Blend 自动回退 `R16G16_SFLOAT`） | Pass 1 存 `(-d_min, +d_max)` | ~16.6 MB |
| `m_oitTransBins[0..3]` | 4 × `VK_FORMAT_R16G16B16A16_SFLOAT`（16 个分桶） | Pass 2 MRT 累加各深度桶吸光度 $\sigma$ | ~66.4 MB |
| `m_oitColorAccum` | `VK_FORMAT_R16G16B16A16_SFLOAT` | Pass 3 累加 `vec4(rgb * alpha * Tfront, alpha * Tfront)` | ~16.6 MB |

> 注：4 个 MRT 附件全部使用相同的加法混合状态（`ONE, ONE, ADD`），**无需启用 `independentBlend` 特性**，符合 Vulkan 1.0–1.3 最小强制特性集（`maxColorAttachments >= 4`，`RGBA16F` 强制支持 Blend 与 Sample）。

#### 4 个 OIT 渲染阶段（Vulkan 1.3 Dynamic Rendering）

在 **Main Pass A**（Sky + Opaque Voxels）结束后，保留 `m_swapchain.depthImage()`（`storeOp = VK_ATTACHMENT_STORE_OP_STORE`），依次执行：

1. **OIT Pass 1 — Depth Bounds（`voxel_oit_alpha.vert` + `oit_depth_bounds.frag`）**
   - 附件：Color = `m_oitDepthBounds`（Clear `(-1000, -1000, 0, 0)`），Depth = Swapchain Depth（`LOAD`, 只读 `depthWrite = false`, `LESS`）。
   - 混合：`VK_BLEND_OP_MAX`。片元丢弃 `alpha < 0.004`，输出 `vec2(-depthKey, depthKey)`。
   - 绘制：直接复用 `waterIndirectBuf`（或 CPU fallback 循环）。
   - 屏障：`m_oitDepthBounds` 转 `SHADER_READ_ONLY_OPTIMAL`。
2. **OIT Pass 2 — Depth-Bin Transmittance（`voxel_oit_alpha.vert` + `oit_transmittance.frag`）**
   - 附件：4×Color = `m_oitTransBins[0..3]`（Clear `0`），Depth = Swapchain Depth（`LOAD`, 只读）。
   - 混合：纯加法（`ONE, ONE, ADD`）。
   - 描述符 Set 1：`m_oitPass2Set`（仅绑定 `uOitDepthBounds`，绝不引用正在写入的 `Bins` 避免 Validation 布局冲突）。
   - 计算归一化坐标 $u \in [0, 1]$ 与桶号 `bin = clamp(int(floor(min(u * 16.0, 15.9999))), 0, 15)`，通过无分支 SIMD 向量掩码将 $\sigma = -\ln(\max(1 - \alpha, 10^{-4}))$ 写入对应分量。
   - 屏障：`m_oitTransBins[0..3]` 转 `SHADER_READ_ONLY_OPTIMAL`。
3. **OIT Pass 3 — Color Accumulation（`voxel.vert` + `oit_accumulate.frag`）**
   - 附件：Color = `m_oitColorAccum`（Clear `0`），Depth = Swapchain Depth（`LOAD`, 只读）。
   - 混合：纯加法（`ONE, ONE, ADD`）。
   - 描述符 Set 1：`m_oitPass3Set`（绑定 `uOitDepthBounds` + `uOitTransBins[0..3]`）。
   - 使用与 Pass 1/2 完全一致的 `invariant gl_Position` 与分桶公式：
     - `absorbBefore` = 所有索引 `< bin` 的桶之和（4 条 SIMD `dot` 无分支完成）；
     - **自吸收剔除（同 MC-310757 修复）**：`otherInSameBin = max(sameBinTotal - sigma, 0.0)`，单层或每桶仅 1 片元时严格为 `0`，确保单层结果与标准 Alpha 混合 100% 数学一致；
     - 同桶多片元回退估计：`localFrac = (span > 1e-5) ? clamp(pos - float(bin), 0.0, 1.0) : 0.5`，使同桶内更近的片元依然保持更高透射权重；
     - 输出 `w = alpha * exp(-(absorbBefore + otherInSameBin * localFrac))`，写入 `vec4(finalRgb * w, w)`。
   - 屏障：`m_oitColorAccum` 转 `SHADER_READ_ONLY_OPTIMAL`。
4. **Main Pass B — Fullscreen Composite + Ghost + DebugLines + HeldItem + ImGui**
   - 附件：Color = `m_swapchain.imageView(imageIndex)`（`LOAD -> STORE`），Depth = Swapchain Depth（`LOAD -> DONT_CARE`）。
   - **Pass 4（`oit_composite.vert` + `oit_composite.frag`）**：
     - 描述符 Set 0：`m_oitPass4Set`（绑定 `uOitTransBins[0..3]` + `uOitColorAccum`）。
     - 若 `accum.a <= 1e-5` 直接 `discard`，纯不透明像素零改写；
     - 计算精确总透射率 $T_{\text{total}} = \exp(-\sum_{b=0}^{15} B_b)$ 与精确总覆盖率 $cov = 1 - T_{\text{total}}$；
     - **能量守恒归一化**：`fgPremul = accum.rgb * (cov / max(accum.a, 1e-5))`；
     - 输出 `vec4(fgPremul, cov)`，利用 Swapchain (`B8G8R8A8_SRGB`) 硬件预乘混合（`ONE, ONE_MINUS_SRC_ALPHA`）在线性空间完成 $C_{\text{final}} = C_{\text{fg}} + T_{\text{total}} \cdot C_{\text{bg}}$，**无需额外的离屏不透明场景拷贝**。
   - 紧接其后在同一 Dynamic Rendering Pass 内绘制 Ghost 全息预览、3D 调试线/Gizmo、手持物品与 ImGui。

---

## 4. 交互控制与验证标准

- **UI 与快捷键**：
  - `RenderSettings::enableOIT`（默认 `true`），在 F1 `Render Debug` 面板提供 `Order-Independent Transparency (OIT)` 勾选框，并显示当前 OIT 模式与深度边界格式。
  - 支持 **`F3 + X`** 快捷键实时切换 OIT 开/关（与 Minecraft 26.3 保持一致），方便即时 A/B 对比。
- **验证清单**：
  1. Debug & Release `--clean-first` 零警告（`/W4`）。
  2. Vulkan 1.3 Validation Layer 启动、渲染 30 帧、窗口缩放及运行时资源包切换 **0 Error / 0 Warning**。
  3. 架构边界审计：`src/voxel/` 与 `src/assets/` 不引入任何 Vulkan / GLFW / ImGui 头文件。
  4. 单元测试覆盖：水体暴露空气双面生成、水邻接染色玻璃不生成内侧面、玻璃板无缝合并与邻接端面剔除、Depth-Bin OIT 数学模型单层/多层/同桶能量守恒与顺序无关性断言。
