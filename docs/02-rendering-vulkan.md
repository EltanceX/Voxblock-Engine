# 02 - Vulkan 1.3 渲染系统与 GLSL 规范

## 1. Vulkan 1.3 核心特性选型

基于本机 Vulkan SDK 1.4.341.1，v1 统一面向 **Vulkan 1.3 API**，要求显卡启用以下特性：

| 特性 | 用途 |
| :--- | :--- |
| `VkPhysicalDeviceVulkan13Features::dynamicRendering` | 用 `vkCmdBeginRendering` 替代 `VkRenderPass`/`VkFramebuffer` |
| `VkPhysicalDeviceVulkan13Features::synchronization2` | 用 `vkCmdPipelineBarrier2` / `vkQueueSubmit2` 替代旧式屏障 |
| `VkPhysicalDeviceFeatures::samplerAnisotropy` | 提升斜视角方块纹理清晰度（各向异性过滤） |
| `VkPhysicalDeviceFeatures::fillModeNonSolid` | 支持 ImGui 一键切换 Wireframe 线框调试模式 |
| `VkPhysicalDeviceVulkan12Features::descriptorIndexing`（预留） | 为未来扩展 Bindless 或多资源表留好通道 |

---

## 2. 帧循环与同步模型（Frames in Flight）

采用经典的 **`MAX_FRAMES_IN_FLIGHT = 2`** 双帧并发模型（相比 3 帧延迟更低、显存占用更小）：

```cpp
struct FrameData {
    VkCommandPool   commandPool;
    VkCommandBuffer mainCommandBuffer;
    VkSemaphore     imageAvailableSemaphore;
    VkFence         inFlightFence;

    // 延迟释放队列：等该帧 Fence 完成后安全销毁旧区块 VkBuffer
    std::vector<GpuBufferAllocation> pendingDestroys;
    // Per-Frame Uniform Buffer (VMA persistently mapped)
    AllocatedBuffer frameUbo;
};
```

> **重要细节（Vulkan Validation 常见坑）**：`renderFinishedSemaphore` 建议按 **Swapchain Image 数量** 分配（`renderFinishedSemaphores[imageIndex]`），而不是按 `MAX_FRAMES_IN_FLIGHT` 分配，否则在 Validation Layer 1.4 下可能触发信号量仍在呈现引擎中被占用的警告。

### 单帧执行顺序

1. `vkWaitForFences(frame.inFlightFence)` → 清空 `frame.pendingDestroys`（安全回收卸载/重建的旧区块缓冲）。
2. `vkAcquireNextImageKHR`（处理 `VK_ERROR_OUT_OF_DATE_KHR` / `VK_SUBOPTIMAL_KHR` 重建 Swapchain）。
3. **主线程分帧 GPU 上传（预算制）**：从 `World` 取出本帧预算内（如 ≤ 2.5 ms 或 ≤ 12 个区块）的新网格，写入 Staging Buffer，在 CommandBuffer 开头录制 `vkCmdCopyBuffer` + `PipelineBarrier2`（`TRANSFER_WRITE -> VERTEX_ATTRIBUTE_READ`）。
4. 更新 `FrameUBO`（View、Proj、ViewProj、CameraPos、SunDir、FogParams、Time）。
5. 转换 Swapchain Image 布局：`UNDEFINED -> COLOR_ATTACHMENT_OPTIMAL`；Depth Image：`UNDEFINED -> DEPTH_ATTACHMENT_OPTIMAL`（深度格式首选 `VK_FORMAT_D32_SFLOAT`）。
6. `vkCmdBeginRendering`：
   - **Pass 1：Sky**（可选全屏三角形渐变天空，或直接用天空色 Clear Color）
   - **Pass 2：Voxel Opaque + Alpha-Test**（不透明方块 & 树叶，开启 Depth Test + Depth Write + Backface Culling）
   - **Pass 3：Voxel Water / Transparent**（水体，开启 Depth Test + **关闭 Depth Write** + Alpha Blending）
   - **Pass 4：ImGui Overlay**（直接在同一个 Dynamic Rendering 或紧随其后的 `LOAD_OP_LOAD` Rendering 中绘制）
7. `vkCmdEndRendering`。
8. 转换 Swapchain Image：`COLOR_ATTACHMENT_OPTIMAL -> PRESENT_SRC_KHR`。
9. `vkQueueSubmit2` → `vkQueuePresentKHR`。

---

## 3. 紧凑体素顶点布局（8 Bytes / Vertex）

体素引擎最大的性能瓶颈往往是顶点带宽与显存。单个 `32×32×32` 区块内坐标范围仅 `0..32`（6 bit），因此将每个顶点压缩为 **2 个 `uint32_t`（共 8 Bytes）**：

```cpp
struct PackedVoxelVertex {
    uint32_t word0;
    uint32_t word1;
};
static_assert(sizeof(PackedVoxelVertex) == 8);
```

### Bit 分配方案

**`word0`（32 bit — 几何与局部属性）**：

| Bits | 宽度 | 字段 | 取值范围与说明 |
| :--- | :--- | :--- | :--- |
| `0..5` | 6 bit | `localX` | `0..32`（32 为区块最大边界顶点） |
| `6..11` | 6 bit | `localY` | `0..32` |
| `12..17` | 6 bit | `localZ` | `0..32` |
| `18..20` | 3 bit | `faceDir` | `0:+X, 1:-X, 2:+Y, 3:-Y, 4:+Z, 5:-Z`（Shader 查表得法线与方向光照权重） |
| `21..22` | 2 bit | `aoLevel` | `0..3`（4 级顶点环境光遮蔽：0 最暗，3 无遮蔽） |
| `23..24` | 2 bit | `uvCorner` | `0:(0,0), 1:(1,0), 2:(1,1), 3:(0,1)`（v1 非 Greedy 直接查表；升级 Greedy 时改为 `u/v` 宽度，见下） |
| `25..31` | 7 bit | `reserved` | 预留（如未来存 `skylight 4bit` 等） |

**`word1`（32 bit — 材质与扩展）**：

| Bits | 宽度 | 字段 | 取值范围与说明 |
| :--- | :--- | :--- | :--- |
| `0..11` | 12 bit | `texLayer` | `0..4095`，对应 `sampler2DArray` 的层索引 |
| `12..15` | 4 bit | `flags` | bit0: `isAlphaTest`（树叶 discard），bit1: `isWater`（水波/半透明） |
| `16..21` | 6 bit | `quadWidth` | 预留给 Greedy Meshing（v1 填 `1`） |
| `22..27` | 6 bit | `quadHeight` | 预留给 Greedy Meshing（v1 填 `1`） |
| `28..31` | 4 bit | `lightLevel` | 预留给方块光照/天空光（v1 填 `15`） |

> **为什么预留 `quadWidth` / `quadHeight`？**
> 这样从 v1 的基础 Face Culling 升级到 Greedy Meshing 时，**无需修改顶点结构体大小和显存管线**，只需把 UV 从 `corner * 1` 改为 `corner * vec2(quadWidth, quadHeight)`，配合 `Texture2DArray` 的 `REPEAT` 寻址模式即可无缝平铺！

### 共享静态 Index Buffer

所有体素面都是独立的 Quad（4 顶点、2 三角形）。如果把 `quad` 按固定索引顺序写入顶点数组（AO 需要翻转对角线时直接旋转 4 个顶点的写入顺序，见 [04-world-and-threading.md](04-world-and-threading.md)）：
- 引擎初始化时只需在 GPU 上创建 **一份** 共享静态 `IndexBuffer`（例如支持单区块最多 65,536 个 Quad，即 `65536 * 6 * sizeof(uint32_t) ≈ 1.5 MB`），模式为 `0,1,2, 2,3,0, 4,5,6, 6,7,4, ...`。
- 每个 Chunk 只需创建和上传 `VertexBuffer`，极大降低 VMA 分配次数与显存碎片。

---

## 4. Push Constants 与 Descriptor Set 布局

保持极简绑定模型（整个体素渲染只需 1 个全局 Descriptor Set + 16 Bytes Push Constants）：

### Descriptor Set 0（全局每帧绑定一次）
- `binding = 0`：`VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER` — `FrameUBO`
- `binding = 1`：`VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER` — `sampler2DArray uBlockTextures`

### Push Constants（每个区块 Draw Call 更新一次）
```glsl
layout(push_constant) uniform ChunkPushConstants {
    ivec4 chunkOrigin; // xyz = chunkCoord * 32 (世界方块坐标原点), w = 预留/debugFlags
} pc;
```
- 仅 **16 Bytes**，无需为每个 Chunk 创建单独的 Descriptor Set 或 UBO。

---

## 5. GLSL 460 着色器核心逻辑参考

### `shaders/voxel_opaque.vert`（解包示例）

```glsl
#version 460

layout(location = 0) in uint inWord0;
layout(location = 1) in uint inWord1;

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    vec4 cameraPos;      // xyz = pos, w = time
    vec4 sunDir;         // xyz = normalized sun dir, w = ambientStrength
    vec4 fogColor;       // rgb = sky/fog color, w = fogStart
    vec4 fogParams;      // x = fogEnd, y = aoStrength, z = debugFlags, w = unused
} ubo;

layout(push_constant) uniform ChunkPush {
    ivec4 chunkOrigin;
} pc;

layout(location = 0) out vec2 outUV;
layout(location = 1) flat out uint outTexLayer;
layout(location = 2) flat out uint outFlags;
layout(location = 3) out float outShade;
layout(location = 4) out float outFogFactor;

const vec3 NORMALS[6] = vec3[6](
    vec3( 1,  0,  0), vec3(-1,  0,  0),
    vec3( 0,  1,  0), vec3( 0, -1,  0),
    vec3( 0,  0,  1), vec3( 0,  0, -1)
);

// Minecraft 风格方向明暗权重（顶面最亮，底面最暗，X/Z 侧面区分立体感）
const float FACE_SHADE[6] = float[6](0.80, 0.80, 1.00, 0.55, 0.88, 0.88);
const float AO_CURVE[4]   = float[4](0.45, 0.68, 0.85, 1.00);
const vec2  CORNER_UV[4]  = vec2[4](vec2(0,0), vec2(1,0), vec2(1,1), vec2(0,1));

void main() {
    float lx = float(bitfieldExtract(inWord0,  0, 6));
    float ly = float(bitfieldExtract(inWord0,  6, 6));
    float lz = float(bitfieldExtract(inWord0, 12, 6));
    uint faceDir  = bitfieldExtract(inWord0, 18, 3);
    uint aoLevel  = bitfieldExtract(inWord0, 21, 2);
    uint uvCorner = bitfieldExtract(inWord0, 23, 2);

    outTexLayer   = bitfieldExtract(inWord1,  0, 12);
    outFlags      = bitfieldExtract(inWord1, 12, 4);
    float quadW   = float(max(1u, bitfieldExtract(inWord1, 16, 6)));
    float quadH   = float(max(1u, bitfieldExtract(inWord1, 22, 6)));

    vec3 worldPos = vec3(pc.chunkOrigin.xyz) + vec3(lx, ly, lz);
    gl_Position   = ubo.viewProj * vec4(worldPos, 1.0);

    outUV = CORNER_UV[uvCorner] * vec2(quadW, quadH);

    // 基础方向光照 + 太阳 Lambert 混合 + 顶点 AO
    vec3 N = NORMALS[faceDir];
    float ndotl = max(dot(N, normalize(ubo.sunDir.xyz)), 0.0);
    float dirLight = mix(FACE_SHADE[faceDir], 0.35 + 0.65 * ndotl, 0.45);
    float ao = mix(1.0, AO_CURVE[aoLevel], ubo.fogParams.y);
    outShade = dirLight * ao;

    float dist = length(worldPos - ubo.cameraPos.xyz);
    outFogFactor = clamp((dist - ubo.fogColor.w) / max(1.0, ubo.fogParams.x - ubo.fogColor.w), 0.0, 1.0);
}
```

### `shaders/voxel_opaque.frag`

```glsl
#version 460

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    vec4 cameraPos;
    vec4 sunDir;
    vec4 fogColor;
    vec4 fogParams;
} ubo;

layout(set = 0, binding = 1) uniform sampler2DArray uBlockTextures;

layout(location = 0) in vec2 inUV;
layout(location = 1) flat in uint inTexLayer;
layout(location = 2) flat in uint inFlags;
layout(location = 3) in float inShade;
layout(location = 4) in float inFogFactor;

layout(location = 0) out vec4 outColor;

void main() {
    vec4 texel = texture(uBlockTextures, vec3(inUV, float(inTexLayer)));
    if ((inFlags & 1u) != 0u && texel.a < 0.5) {
        discard;
    }
    vec3 lit = texel.rgb * inShade;
    vec3 finalRgb = mix(lit, ubo.fogColor.rgb, inFogFactor * inFogFactor);
    outColor = vec4(finalRgb, 1.0);
}
```

---

## 6. Texture2DArray 与 Mipmap 策略

- 格式：`VK_FORMAT_R8G8B8A8_SRGB`（让 GPU 自动执行 sRGB -> Linear 解码，并配合 `VK_FORMAT_B8G8R8A8_SRGB` Swapchain 输出正确伽马，色彩会比 `UNORM` 准确得多）。
- 维度：`16 × 16 × LayerCount`，Mipmap 级数 `mipLevels = 5`（16 → 8 → 4 → 2 → 1）或限制 `maxLod = 3.0f`（避免远处方块变成纯色糊块）。
- 采样器设置：
  - `magFilter = VK_FILTER_NEAREST`（近处保持锐利像素风）
  - `minFilter = VK_FILTER_NEAREST` + `mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR`（或 `NEAREST`，可在 ImGui 中切换对比视觉效果）
  - `addressModeU/V = VK_SAMPLER_ADDRESS_MODE_REPEAT`
  - `anisotropyEnable = VK_TRUE`, `maxAnisotropy = 8.0f`

---

## 7. 视锥剔除与坐标系约定

- **世界坐标系（右手系，Y 轴向上）**：`+X` 东、`+Y` 上、`+Z` 南，与 Minecraft 保持一致。
- **Vulkan NDC 修正**：GLM 投影矩阵取 `proj[1][1] *= -1.0f`，使 Vulkan 的 `-Y` 裁剪空间与 OpenGL/GLM 习惯一致；背面剔除使用 `VK_FRONT_FACE_COUNTER_CLOCKWISE` + `VK_CULL_MODE_BACK_BIT`。
- **Frustum Culling**：每帧从 `viewProj` 矩阵提取 6 个裁剪平面（Gribb-Hartmann 法，注意 Vulkan 近平面为 `z >= 0`，即 `row3 + row2` 改为直接取 `row2`！）。对每个就绪区块的 `[origin, origin + 32]` AABB 做快速测试，未通过直接跳过 `vkCmdDrawIndexed`。
- ImGui 中提供“冻结视锥”开关：冻结裁剪用的 `cullViewProj` 但允许摄像机继续移动，可以直观验证视锥剔除是否精准无误切。

---

## 8. ImGui 与 Vulkan 1.3 集成要点

- 使用 `imgui_impl_vulkan` 新版 Dynamic Rendering 模式：
  - `ImGui_ImplVulkan_InitInfo::UseDynamicRendering = true;`
  - 填充 `PipelineRenderingCreateInfo`（`colorAttachmentCount = 1`，`pColorAttachmentFormats = &swapchainFormat`，`depthAttachmentFormat = depthFormat`）。
- 单独为 ImGui 创建一小块 `VkDescriptorPool`（含 `VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT`），不与主渲染器池混用。
- Swapchain 尺寸变化时无需重建 ImGui 管线，仅需通知 GLFW/Swapchain 更新渲染尺寸。
