# Voxel Engine (C++20 + Vulkan 1.3)

一个从零开发的类 Minecraft 风格体素引擎，采用 **C++20 + Vulkan 1.3 + GLSL + Dear ImGui**，构建工具链基于 Visual Studio 自带的 **CMake + Ninja + vcpkg**。

## v1 核心目标

- **现代 Vulkan 1.3 渲染管线**：Dynamic Rendering、Synchronization2、`vk-bootstrap`、`VMA`、`Texture2DArray`、紧凑 8-byte 位打包体素顶点、视锥剔除、Opaque / Alpha-Test / Transparent 分通道渲染。
- **材质包接入**：直接读取 `1.21.4-Quadral v.6.3.01.zip`（`miniz` + `stb_image`），自动处理灰度生物群系着色、草方块侧面双层预合成、动画帧条首帧裁剪与 Mipmap 生成。
- **基础地形生成**：基于 `FastNoiseLite` 的确定性分层地形、海洋/沙滩/平原/山地/雪地群系、简单洞穴与确定性树木。
- **多线程区块系统**：`32×32×32` 立方体区块、优先级线程池、`34×34×34` 零锁邻居快照网格构建（邻面剔除 + 4 级顶点 AO，可无缝升级 Greedy Meshing）、主线程分帧 GPU 上传与远距卸载。
- **ImGui 调试菜单**：实时帧率与性能统计、区块流式状态监控、渲染/摄像机/光照/地形参数热调节。

## 文档导航

所有架构设计与分阶段实现规范位于 [`docs/`](docs/README.md)：

1. [文档总览与开发环境指南](docs/README.md)
2. [01 - 总体架构与构建系统](docs/01-architecture.md)
3. [02 - Vulkan 1.3 渲染系统与 GLSL 规范](docs/02-rendering-vulkan.md)
4. [03 - Quadral 材质包加载与方块注册表](docs/03-assets-quadral.md)
5. [04 - 多线程区块系统与基础地形生成](docs/04-world-and-threading.md)
6. [05 - ImGui 调试菜单与分阶段里程碑 (M0–M4)](docs/05-roadmap-and-imgui.md)
7. [v2 实现文档总览 (M5–M9：DDA 交互 / GPU Indirect Culling / 持久化 / MC 1.20.1 互通)](docs/v2/README.md)

## 本地环境要求

- Windows 10/11 x64
- Visual Studio (MSVC + 自带 CMake / Ninja / vcpkg)
- Vulkan SDK 1.3+（本机已验证：`1.4.341.1`，自带 `glslc`）
- 材质包：`C:\VD\CProjects\1.21.4-Quadral v.6.3.01.zip`
