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
