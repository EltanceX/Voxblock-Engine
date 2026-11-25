# 05 - ImGui 调试菜单与分阶段里程碑 (M0–M4)

## 1. ImGui 调试菜单规划

默认按 **`F1`** 切换显示/隐藏调试菜单，按 **`Tab` 或右键** 切换摄像机鼠标锁定（锁定状态下 WASD + Space/Shift 自由飞行，解锁状态下可操作 ImGui 界面）。

### 面板模块清单

1. **Performance（性能监控）**
   - FPS、Frame Time (ms) 与最近 120 帧滚动折线图；
   - 本帧 Draw Calls、渲染的区块数 / 视锥剔除掉的区块数、总三角形数（Opaque / Water 分开统计）；
   - VMA 显存占用（Device Local 已用 / 总预算，调用 `vmaGetHeapBudgets`）。
2. **Camera & World（摄像机与位置）**
   - 世界坐标 `(x, y, z)`、当前 `ChunkCoord (cx, cy, cz)`、朝向 Yaw/Pitch；
   - 飞行速度滑块（10–150 blocks/s）、FOV 滑块（45°–110°）；
   - 快捷传送（输入 XYZ 点击 Teleport）。
3. **Chunk System（多线程区块状态）**
   - 实时计数：`Loaded` / `Generating` / `Meshing` / `PendingUpload` / `Ready` / `EmptySkipped`；
   - 线程池活跃 Worker 数与任务队列积压量；
   - `Render Distance` 滑块（4–20）、每帧 GPU 上传上限滑块（1–32）；
   - 按钮：`Rebuild All Meshes`、`Regenerate World`（修改地形种子后重载）。
4. **Render Debug（渲染调试）**
   - 复选框：`Wireframe`、`Enable AO`、`Frustum Culling`、`Freeze Frustum`（冻结裁剪视锥检查剔除效果）、`Render Water`、`Enable Fog`；
   - 滑块：太阳方位角/仰角、AO 强度、雾起始/终止距离、天空颜色选择器；
   - Mipmap / 采样器模式快速信息展示。
5. **Terrain Params（地形热调）**
   - `Seed` 输入框、海平面、地形高度缩放、洞穴开关、树木密度（改动后点 Apply 重新生成）。
6. **Texture Inspector（材质数组检视，可选）**
   - 列出 `BlockRegistry` 已加载的所有方块与对应的 `Texture2DArray` 层号，方便第一时间核对 Quadral 贴图着色与合成效果。

---

## 2. 分阶段实施路线图（M0 → M4）

每个里程碑都对应一次**可独立编译运行、肉眼可验收、Validation Layer 0 Error** 的完整闭环。

### M0：工程脚手架 + Vulkan 1.3 最小渲染 + ImGui 窗口
- **交付物**：
  - `CMakeLists.txt`、`CMakePresets.json`、`vcpkg.json`、GLSL 自动编译规则；
  - `vk-bootstrap` + `VMA` + Dynamic Rendering + Sync2 跑通；
  - 窗口 Resize 安全重建 Swapchain，无崩溃、无 Validation 报错；
  - 屏幕上能渲染一个背景渐变色 + 可拖拽的 **Dear ImGui Debug 窗口**（显示 FPS 与设备名）。
- **验收标准**：Debug 构建下启动、拉伸窗口、最小化、关闭退出，Vulkan Validation Layer 输出 **0 Error / 0 Warning**。

### M1：Quadral 材质包接入 + 单个测试区块渲染
- **交付物**：
  - `ZipReader` + `TexturePackLoader` + `BlockRegistry`，成功直读 `1.21.4-Quadral v.6.3.01.zip` 并生成 `16×16×N` 的 `Texture2DArray`（带 Mipmap）；
  - 实现自由飞行摄像机（WASD + 鼠标视角）与 Depth Buffer；
  - 实现 8-byte `PackedVoxelVertex`、共享 Index Buffer、`voxel_opaque.vert/frag`；
  - 用简单代码填出一个 `32×32×32` 演示区块（包含石头、泥土、草方块、树干、树叶、沙子、水），运行基础邻面剔除 + 4 级顶点 AO（含对角线翻转）。
- **验收标准**：能够绕着测试区块自由飞行；草方块顶面和侧面绿边显示自然、无灰度发白、无黑边；树叶正确镂空；方块凹角有清晰柔和的 AO 阴影。

### M2：基础地形生成系统（单线程/静态多区块验证）
- **交付物**：
  - 接入 `FastNoiseLite`，实现大陆度、细节高度、群系（草原/沙漠/雪山）、海平面、地下分层、矿石、简单橡树；
  - 一次性生成 `5×5×6`（150 个区块）静态世界，验证跨区块边界的面剔除与 AO 拼接完全无缝；
  - ImGui 加入摄像机位置、渲染开关（线框/AO/太阳方向）与地形种子切换。
- **验收标准**：跨区块接缝处无多余内部面、无裂缝、无 AO 断层；可以看到连贯的山脉、海滩、湖泊与树木。

### M3：多线程流式区块系统
- **交付物**：
  - 实现 `jobs/ThreadPool` 优先级队列（按到玩家距离排序）；
  - 实现完整的 `Chunk` 状态机与 `34×34×34` 零锁邻居快照 Meshing；
  - 实现主线程预算制 Staging Buffer 分帧上传与 `FrameData::pendingDestroys` 安全显存回收；
  - 实现基于 `renderDistance` 与 `unloadMargin` 的无限世界动态加载与卸载；
  - ImGui 接入区块状态实时监控面板与 `Render Distance` 动态滑块。
- **验收标准**：在 `renderDistance = 10` 下高速连续飞行 2 分钟：
  - 无数据竞争、无崩溃、无 Validation Error；
  - 显存占用随飞行保持稳定（证明远距卸载与延迟释放无泄漏）；
  - 区块陆续平滑涌现，主线程无明显大卡顿（帧时间尖峰可控）。

### M4：渲染完整度与性能优化（v1 收尾）
- **交付物**：
  - **独立半透明水体通道**：水面半透明混合、关闭深度写入，与水下沙地层次清晰；
  - **CPU 视锥剔除（Frustum Culling）** + ImGui `Freeze Frustum` 验证开关；
  - **距离雾效 + 天空渐变**，柔和隐藏远处区块加载边界；
  - **Greedy Meshing（贪心合面）** 升级，并在 ImGui 对比开启前后的顶点数与三角形数。
- **验收标准**：`RelWithDebInfo`/`Release` 构建下，`renderDistance = 12` 稳定 **120+ FPS**（主流独显），画面观感完整、接近原版 Minecraft 风格。

---

## 3. v1 关键避坑清单（开发时对照自查）

1. **GLM 深度与 Y 轴翻转**：务必开启 `GLM_FORCE_DEPTH_ZERO_TO_ONE`，并对投影矩阵 `proj[1][1] *= -1.0f`，否则背面剔除和深度精度都会错乱。
2. **Swapchain 最小化保护**：窗口最小化时 `glfwGetFramebufferSize` 返回 `(0, 0)`，重建 Swapchain 前必须循环 `glfwWaitEvents()` 直到宽高均大于 0。
3. **动态更新 GPU 缓冲不能立刻销毁**：旧 Chunk 重建 Mesh 或卸载时，旧 `VkBuffer` 可能仍在上一帧的 CommandBuffer 中被 GPU 读取，必须进入 `pendingDestroys` 等该帧 Fence 信号后再销毁。
4. **切勿在 Worker 中接触 Vulkan Device/Queue**：所有 Vulkan API（尤其是缓冲创建、提交、销毁）集中在主线程或专门的渲染线程，Worker 只操作纯 CPU 内存，复杂度直接下降一个数量级。
5. **Mipmap 别开全 5 级且注意线性空间**：16×16 贴图到 mip 4 只剩 `1×1`，远处画面会发灰发糊；限制 `maxLod = 3.0f` 且使用 `SRGB` 格式，像素质感会好很多。
