# Voxel Engine 实现文档总览

本目录保存体素引擎 v1 的完整架构设计、子系统实现规范、数据布局约定与开发里程碑。所有实现均以 **C++20 + Vulkan 1.3 + GLSL + Visual Studio CLI (CMake / Ninja / vcpkg)** 为基准。

## 文档目录

| 文档 | 内容概要 |
| :--- | :--- |
| [01-architecture.md](01-architecture.md) | 目录结构、模块边界、CMake/Ninja/vcpkg 清单与 `CMakePresets.json`、GLSL 自动编译管线 |
| [02-rendering-vulkan.md](02-rendering-vulkan.md) | Vulkan 1.3 上下文、Swapchain、VMA、Frame-in-Flight、8B 位打包顶点、GLSL 着色器、`Texture2DArray`、分通道绘制与视锥剔除 |
| [03-assets-quadral.md](03-assets-quadral.md) | `1.21.4-Quadral v.6.3.01.zip` 内存读取、v1 方块白名单、动画贴图裁剪、草/叶灰度着色与侧面预合成 |
| [04-world-and-threading.md](04-world-and-threading.md) | `32×32×32` 区块结构、生命周期状态机、优先级线程池、`34×34×34` 邻居快照 Meshing、AO 对角线翻转、分帧上传与 `FastNoiseLite` 地形 |
| [05-roadmap-and-imgui.md](05-roadmap-and-imgui.md) | ImGui 调试菜单设计、M0–M4 里程碑验收清单、性能目标与关键避坑指南 |

## v2 架构与实现文档（M5–M9）

v2 规划涵盖方块扩容与 DDA 射线破坏/放置、GPU Mega-Buffer + Compute 视锥剔除 + `vkCmdDrawIndexedIndirectCount`、面向多体素游戏可扩展的持久化存档架构及 Minecraft 1.20.1 存档导入/导出：

| 文档 | 对应里程碑 | 内容概要 |
| :--- | :-: | :--- |
| [v2/README.md](v2/README.md) | M5–M9 | v2 总览、目标拆解与零重型新依赖说明 |
| [v2/01-blocks-and-raycast.md](v2/01-blocks-and-raycast.md) | M5 | `y ∈ [-64, 319]` 高度对齐、64+ 方块与 `CrossQuad`、3D DDA 射线拾取与零延迟重建 |
| [v2/02-indirect-draw-and-gpu-culling.md](v2/02-indirect-draw-and-gpu-culling.md) | M6 | `VmaVirtualBlock` Mega-Buffer、Compute 剔除与 `vkCmdDrawIndexedIndirectCount` |
| [v2/03-persistence-and-codec-architecture.md](v2/03-persistence-and-codec-architecture.md) | M7 | `IVoxelWorldCodec` 多游戏抽象、`.vxr` 原生区域格式、增量脏保存与异步 I/O |
| [v2/04-minecraft-anvil-import-export.md](v2/04-minecraft-anvil-import-export.md) | M8–M9 | 纯 C++20 NBT 编解码、MC 1.20.1 `.mca` 导入、独立导出与非破坏性回写 |
| [v2/05-roadmap-m5-to-m9.md](v2/05-roadmap-m5-to-m9.md) | M5–M9 | 分阶段实施步骤、文件清单、验收标准与避坑清单 |

## v3 扩展编解码器与后续规划

| 文档 | 对应阶段 | 内容概要 |
| :--- | :-: | :--- |
| [v3/01-survivalcraft-import-export.md](v3/01-survivalcraft-import-export.md) | S0–S5 | Survivalcraft 2.4（API 1.9.5.1）`RGN1`/`CHK1` + Raw Deflate + RLE、纯 C++20 `Project.xml`、`.scworld` ZIP 打包/解包与双模式导入导出 |
| [v3/02-inventory-modes-and-landscape-editor.md](v3/02-inventory-modes-and-landscape-editor.md) | E0–E4 | 统一 ImGui 分层、3D 等轴测方块/2D 物品 `IconAtlas`、快捷栏与创造背包、Play 模式碰撞/重力/飞行、Edit 模式仿 Unreal Landscape 地形笔刷与 Undo/Redo |

---

## 本机已验证工具链路径

以下路径已在本机环境验证存在：

- **MSVC 环境脚本**：`C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat`
- **VS 自带 CMake**：`C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe`
- **VS 自带 Ninja**：`C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe`
- **VS 自带 vcpkg 工具链**：`C:\Program Files\Microsoft Visual Studio\18\Community\VC\vcpkg\scripts\buildsystems\vcpkg.cmake`
- **Vulkan SDK (1.4.341.1) GLSL 编译器**：`%VULKAN_SDK%\Bin\glslc.exe` (`C:\VulkanSDK\1.4.341.1\Bin\glslc.exe`)
- **临时材质包**：`C:\VD\CProjects\1.21.4-Quadral v.6.3.01.zip`

## 推荐命令行编译流程（M0 建好后使用）

在 **Developer Command Prompt for VS** 或导入 `vcvars64.bat` 后的终端中执行：

```bat
:: 1. 导入 MSVC 64 位编译环境（普通 PowerShell/CMD 只需执行一次）
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"

:: 2. 配置（首次会自动通过 vcpkg manifest 下载并编译依赖到 build/vcpkg_installed）
cmake --preset windows-debug

:: 3. 编译（包含自动调用 glslc 编译 GLSL -> SPIR-V）
cmake --build --preset windows-debug

:: 4. 运行
.\build\windows-debug\voxel_engine.exe --pack "C:\VD\CProjects\1.21.4-Quadral v.6.3.01.zip"
```

> **提示**：Release 性能测试使用 `--preset windows-release` 或 `windows-relwithdebinfo`，体素 Meshing 和噪声生成在 Debug 模式下比 Release 慢 5–15 倍，测试多线程吞吐量时务必使用 `RelWithDebInfo` 或 `Release`。
