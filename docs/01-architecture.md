# 01 - 总体架构与构建系统

## 1. 设计原则

1. **现代 Vulkan 1.3，不写历史包袱**：使用 `VK_KHR_dynamic_rendering`（1.3 core）和 `VK_KHR_synchronization2`（1.3 core），彻底省去 `VkRenderPass` / `VkFramebuffer` / 旧式 barrier 样板。
2. **渲染与世界解耦**：`voxel/` 层完全不知道 Vulkan 对象的存在，只产出纯 CPU 顶点/索引字节流与包围盒；`render/` 层只负责 GPU 缓冲分配、上传与绘制。
3. **显式所有权与单向数据流**：主线程是世界表（`ChunkMap`）和所有 GPU 资源的唯一写者；Worker 线程只做纯计算（地形生成、网格构建），通过线程安全队列回传结果。
4. **首版克制范围，预留扩展点**：v1 聚焦“跑得快、画得正、可调试”，不急于引入完整实体 ECS、红石逻辑、方块模型 JSON 解析器或动态区块光源传播，但在数据结构中为这些能力留好扩展位。

---

## 2. 推荐项目目录结构

```text
voxel_engine/
├── CMakeLists.txt                # 顶层构建脚本 + GLSL 着色器自动编译宏
├── CMakePresets.json             # windows-debug / windows-relwithdebinfo / windows-release
├── vcpkg.json                    # vcpkg manifest 依赖清单
├── README.md
├── docs/                         # 设计与实现文档
├── external/                     # 极少数单头文件库（如 FastNoiseLite.h, miniz.h, stb_image.h）
├── shaders/                      # GLSL 460 源码（.vert / .frag）
│   ├── voxel_opaque.vert
│   ├── voxel_opaque.frag
│   ├── voxel_water.vert
│   ├── voxel_water.frag
│   └── sky.vert / sky.frag       # 可选全屏三角形天空渐变
└── src/
    ├── main.cpp                  # CLI 参数解析与入口
    ├── core/
    │   ├── types.h               # 强类型别名、ChunkCoord、Vec3/IVec3、哈希
    │   ├── log.h                 # 轻量线程安全日志（含级别与文件行号）
    │   ├── timer.h               # 高精度计时与帧时间统计
    │   └── config.h              # 运行时可调配置（材质包路径、渲染距离、种子等）
    ├── app/
    │   ├── application.h/.cpp    # 顶层生命周期与主循环编排
    │   ├── window.h/.cpp         # GLFW 窗口与输入状态封装
    │   └── camera.h/.cpp         # 自由飞行摄像机 + Frustum 平面提取
    ├── jobs/
    │   └── thread_pool.h/.cpp    # 固定 Worker 线程池 + 优先级调度队列
    ├── assets/
    │   ├── block_registry.h/.cpp # 方块定义表（名称、6面贴图映射、透明/裁剪属性）
    │   ├── zip_reader.h/.cpp     # 基于 miniz 的只读 ZIP 内存解包封装
    │   └── texture_pack.h/.cpp   # 解析 Quadral zip，执行裁剪/着色/预合成，产出 RGBA8 层数组
    ├── voxel/
    │   ├── chunk.h/.cpp          # 32×32×32 体素存储、状态机、脏标记
    │   ├── terrain_gen.h/.cpp    # FastNoiseLite 地形、生物群系、海平面、树木
    │   ├── chunk_mesher.h/.cpp   # 34×34×34 邻居快照 + 面剔除 + 4级 AO（后续可扩展 Greedy）
    │   └── world.h/.cpp          # Chunk 流式加载/卸载、任务派发、结果回收
    ├── render/
    │   ├── vk_context.h/.cpp     # Instance/Device/Queue/VMA 初始化（基于 vk-bootstrap）
    │   ├── vk_swapchain.h/.cpp   # Swapchain、深度附件、Resize 重建
    │   ├── vk_buffer.h/.cpp      # VMA Buffer/Image RAII 封装与 Staging Uploader
    │   ├── vk_pipeline.h/.cpp    # Graphics Pipeline Builder（适配 Dynamic Rendering）
    │   ├── texture_array.h/.cpp  # VK_IMAGE_VIEW_TYPE_2D_ARRAY 上传与 Mipmap 生成
    │   ├── chunk_mesh_gpu.h/.cpp # 单区块 GPU 缓冲句柄与延迟销毁队列（按 Frame-in-Flight 回收）
    │   └── renderer.h/.cpp       # 帧调度、Frustum Culling、Opaque/Water/ImGui 通道绘制
    └── ui/
        └── debug_ui.h/.cpp       # ImGui Vulkan 初始化与调试面板绘制
```

---

## 3. 模块依赖关系

```mermaid
flowchart TD
    App[app: Application / Window / Camera] --> World[voxel: World / Terrain / Mesher]
    App --> Renderer[render: Vulkan 1.3 Renderer]
    App --> UI[ui: ImGui Debug Panel]
    App --> Assets[assets: Quadral Zip & BlockRegistry]

    World --> Jobs[jobs: Priority ThreadPool]
    World --> Assets
    Renderer --> Assets
    Renderer -.读取只读 Mesh/GPU 句柄.-> World
    UI -.读取统计 & 修改配置.-> App
    UI -.读取统计 & 修改配置.-> World
    UI -.读取统计 & 修改配置.-> Renderer
```

**关键边界约束**：
- `voxel/` 不 `#include <vulkan/vulkan.h>`，不持有 `VkBuffer`。区块 GPU 缓冲保存在 `render/ChunkMeshGpu` 表中（按 `ChunkCoord` 索引），`World` 通过回调或队列通知 `Renderer` 上传/删除某个 `ChunkCoord` 的网格。
- `assets/` 只产出 CPU 侧像素缓冲（`std::vector<TextureLayerData>`），由 `render/TextureArray` 负责创建 Vulkan 图像并上传。

---

## 4. 依赖清单（`vcpkg.json`）

```json
{
  "name": "voxel-engine",
  "version-string": "0.1.0",
  "dependencies": [
    "glfw3",
    "glm",
    "vk-bootstrap",
    "vulkan-memory-allocator",
    {
      "name": "imgui",
      "features": [
        "glfw-binding",
        "vulkan-binding",
        "docking-experimental"
      ]
    },
    "stb",
    "miniz"
  ]
}
```

> **关于 FastNoiseLite**：vcpkg 也提供 `fastnoiselite`，或直接放单头文件 `external/FastNoiseLite.h`（完全无编译开销、零版本漂移）。建议两者二选一，放 `external/FastNoiseLite.h` 最轻便。

---

## 5. CMake 与 `CMakePresets.json` 规范

### 5.1 `CMakePresets.json`（适配本机 VS 18 自带 CMake / Ninja / vcpkg）

利用 VS 18 安装路径和环境变量（如果未设 `VCPKG_ROOT` 可在预设中提供默认值）：

```json
{
  "version": 6,
  "configurePresets": [
    {
      "name": "windows-base",
      "hidden": true,
      "generator": "Ninja",
      "binaryDir": "${sourceDir}/build/${presetName}",
      "cacheVariables": {
        "CMAKE_CXX_STANDARD": "20",
        "CMAKE_CXX_STANDARD_REQUIRED": "ON",
        "CMAKE_EXPORT_COMPILE_COMMANDS": "ON",
        "CMAKE_TOOLCHAIN_FILE": "C:/Program Files/Microsoft Visual Studio/18/Community/VC/vcpkg/scripts/buildsystems/vcpkg.cmake",
        "VCPKG_TARGET_TRIPLET": "x64-windows"
      }
    },
    {
      "name": "windows-debug",
      "inherits": "windows-base",
      "cacheVariables": {
        "CMAKE_BUILD_TYPE": "Debug"
      }
    },
    {
      "name": "windows-relwithdebinfo",
      "inherits": "windows-base",
      "cacheVariables": {
        "CMAKE_BUILD_TYPE": "RelWithDebInfo"
      }
    },
    {
      "name": "windows-release",
      "inherits": "windows-base",
      "cacheVariables": {
        "CMAKE_BUILD_TYPE": "Release"
      }
    }
  ],
  "buildPresets": [
    { "name": "windows-debug", "configurePreset": "windows-debug" },
    { "name": "windows-relwithdebinfo", "configurePreset": "windows-relwithdebinfo" },
    { "name": "windows-release", "configurePreset": "windows-release" }
  ]
}
```

### 5.2 GLSL 自动编译管线（`CMakeLists.txt` 关键规则）

- 使用 `find_package(Vulkan REQUIRED COMPONENTS glslc)` 自动定位 `%VULKAN_SDK%/Bin/glslc.exe`。
- 为 `shaders/` 下所有 `.vert` / `.frag` 生成 `add_custom_command`，输出到 `${CMAKE_BINARY_DIR}/shaders/<name>.spv`，开启 `--target-env=vulkan1.3`。
- Debug 模式下附加 `-g`（方便 RenderDoc 源码级调试 Shader），Release 模式附加 `-O`。
- 主目标 `voxel_engine` 依赖自定义目标 `compile_shaders`，并定义编译期宏 `VOXEL_SHADER_DIR="${CMAKE_BINARY_DIR}/shaders"`（同时支持运行期覆盖）。

### 5.3 编译选项与宏约定

- 强制 C++20：`/std:c++20`、`/permissive-`、`/W4`、`/utf-8`（确保中文日志或 UTF-8 源码无乱码）。
- 全局定义：
  - `GLM_FORCE_RADIANS`
  - `GLM_FORCE_DEPTH_ZERO_TO_ONE`（Vulkan 深度范围 `[0, 1]`）
  - `GLM_ENABLE_EXPERIMENTAL`
  - `NOMINMAX`、`WIN32_LEAN_AND_MEAN`（避免 Windows 头文件宏污染）
- Debug 构建默认启用 Vulkan Validation Layers（`VK_LAYER_KHRONOS_validation`）与 Debug Utils Messenger，Release 构建默认关闭（可通过命令行 `--validation` 强制开启）。
