# v2 / 02 - GPU Indirect Draw 与 Compute 视锥剔除（M6）

## 1. 架构选型：为什么选 Mega-Buffer + Compute + `vkCmdDrawIndexedIndirectCount`

在 v1（M4）中，每个区块持有独立的 `VkBuffer`，即便经过 CPU 视锥剔除，在 `Render Distance = 12` 时仍需每帧提交 `250~500` 次 `vkCmdBindVertexBuffers` + `vkCmdPushConstants` + `vkCmdDrawIndexed`。

很多人会想到用“多线程录制 Secondary CommandBuffer”，但在体素引擎中**更优的现代 Vulkan 1.3 架构**是：
- **CPU 侧保持高度多线程**：10 个 Worker 并发做地形生成、Greedy Meshing、磁盘异步加载；
- **GPU 侧彻底消除逐区块 Draw Call**：把所有区块顶点池化进同一块大 `DEVICE_LOCAL` 顶点缓冲（Mega-Buffer），用 Compute Shader 并行执行 6 平面视锥剔除并写出 `VkDrawIndexedIndirectCommand`，最后主渲染通道用 **2 次 `vkCmdDrawIndexedIndirectCount`**（1 次 Opaque + 1 次 Water）画完整个世界！

| 维度 | v1 (逐区块 Draw) | 多线程 Secondary CmdBuf | **v2 (Mega-Buffer + Compute IndirectCount)** |
| :--- | :--- | :--- | :--- |
| 每帧 Draw Calls | 250 – 1,500 | 250 – 1,500（分散在多核） | **固定 2 次（Opaque + Water）** |
| CPU 录制开销 | 随视距线性增长 | 需管理多套 Pool + 同步 | **O(1) 常数级（< 0.05 ms）** |
| 驱动/显存句柄数 | 上千个 `VkBuffer` | 上千个 `VkBuffer` | **仅 1 个 Mega VertexBuffer + 1 个共享 IndexBuffer** |
| 未来扩展 GPU 遮挡剔除 (Hi-Z) | 无法实现 | 无法实现 | **直接在 `cull_chunks.comp` 里加 20 行即可支持** |

---

## 2. Vulkan 1.3 必需特性检查

在 `VulkanContext::init()` 中确认启用（均为 Vulkan 1.2/1.3 核心特性，桌面及 AMD Vega 5825U 均原生支持）：
- `VkPhysicalDeviceVulkan11Features::shaderDrawParameters = VK_TRUE`（允许顶点着色器读取 `gl_BaseInstance` 获取区块槽位索引）；
- `VkPhysicalDeviceVulkan12Features::drawIndirectCount = VK_TRUE`（启用 `vkCmdDrawIndexedIndirectCount`）；
- `VkPhysicalDeviceFeatures::multiDrawIndirect = VK_TRUE`（单次 Indirect 调用绘制上千个区块）。

---

## 3. 统一 Mega Vertex Buffer 与 `VmaVirtualBlock` 子分配

新建 `src/render/gpu_chunk_pool.h` / `src/render/gpu_chunk_pool.cpp`：

- **显存容量**：默认预分配 **256 MB** `DEVICE_LOCAL` Vertex Buffer（`VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT`），可容纳 **33,554,432 个** 8-byte `PackedVoxelVertex`（足够 Greedy Meshing 后 `Render Distance = 16+` 的全量区块）；
- **零手写碎片算法**：直接调用 VMA 内置的 **`VmaVirtualBlock`**（`vmaCreateVirtualBlock` + `vmaVirtualAllocate` + `vmaVirtualFree`），所有分配按 8-byte（1 顶点）对齐：
  ```cpp
  struct MegaBufferSlice {
      VmaVirtualAllocation allocation   = VK_NULL_HANDLE;
      VkDeviceSize         byteOffset   = 0;
      uint32_t             vertexOffset = 0; // byteOffset / sizeof(PackedVoxelVertex)
      uint32_t             quadCount    = 0;
  };
  ```
- **安全延迟回收**：当区块被卸载或重新网格化时，旧 `MegaBufferSlice` 不立即 `vmaVirtualFree`，而是推入 `FrameData::pendingVirtualFrees`，等待 2 帧（`MAX_FRAMES_IN_FLIGHT`）后 GPU 完全读完再释放给 `VmaVirtualBlock`；
- **扩容兜底**：若未来极端视距下单池分配返回 `VK_ERROR_OUT_OF_DEVICE_MEMORY`，可记录日志并暂停新上传或支持多 Bucket（v2 预留 256 MB 且可在启动参数 `--vram-pool-mb 512` 配置）。

---

## 4. GPU 区块元数据表与槽位管理

维护一块固定上限（如 `MAX_GPU_CHUNKS = 8192`）的 `DEVICE_LOCAL` SSBO（`8192 × 48 B = 384 KB`），配合 CPU 侧空闲槽位栈 `std::vector<uint32_t> m_freeSlots`：

```cpp
struct alignas(16) ChunkGpuMeta {
    glm::ivec4 chunkOrigin;     // xyz = chunkCoord * 32, w = flags (bit0: active)
    glm::vec4  aabbMin;         // xyz = world AABB min, w = 0
    glm::vec4  aabbMax;         // xyz = world AABB max, w = 0
    uint32_t   opaqueVertOff;   // 作为 VkDrawIndexedIndirectCommand::vertexOffset
    uint32_t   opaqueIndexCnt;  // opaqueQuads * 6
    uint32_t   waterVertOff;
    uint32_t   waterIndexCnt;   // waterQuads * 6
};
static_assert(sizeof(ChunkGpuMeta) == 64); // 64B 完美对齐 GPU Cache Line!
```

- 每次区块上传或卸载，只把对应的 `64 Bytes` 写入当前帧 Staging Buffer 并录制一条 `vkCmdCopyBuffer` 到 `m_chunkMetaBuffer` 的 `slotIndex * 64` 偏移处；
- 记录当前已分配的最大槽位上界 `m_highWaterSlot`，Compute 只需派发 `(m_highWaterSlot + 63) / 64` 个 Workgroup。

---

## 5. Compute 视锥剔除着色器（`shaders/cull_chunks.comp`）

### Descriptor Layout（Compute Set 0）
- `binding = 0`：`UniformBuffer` — `CullUBO`（6 个归一化视锥平面 `vec4 planes[6]`、`uvec4 params`：`x = slotCount`, `y = enableCulling`, `z = renderWater`, `w = maxIndirectDraws`）
- `binding = 1`：`StorageBuffer (readonly)` — `ChunkGpuMeta chunks[]`
- `binding = 2`：`StorageBuffer (writeonly)` — `DrawIndexedIndirectCommand opaqueCmds[]`
- `binding = 3`：`StorageBuffer (writeonly)` — `DrawIndexedIndirectCommand waterCmds[]`
- `binding = 4`：`StorageBuffer (readwrite)` — `uint drawCounts[2]`（`[0]=opaqueCount`, `[1]=waterCount`）

### 核心 GLSL 460 实现
```glsl
#version 460
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

struct ChunkGpuMeta {
    ivec4 chunkOrigin;
    vec4  aabbMin;
    vec4  aabbMax;
    uint  opaqueVertOff;
    uint  opaqueIndexCnt;
    uint  waterVertOff;
    uint  waterIndexCnt;
};

struct DrawIndexedIndirectCommand {
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int  vertexOffset;
    uint firstInstance;
};

layout(set = 0, binding = 0) uniform CullUBO {
    vec4  planes[6];
    uvec4 params; // x = slotCount, y = enableCulling, z = renderWater, w = maxDraws
} ubo;

layout(std430, set = 0, binding = 1) readonly  buffer ChunkMetaBuf  { ChunkGpuMeta chunks[]; };
layout(std430, set = 0, binding = 2) writeonly buffer OpaqueCmdBuf  { DrawIndexedIndirectCommand opaqueCmds[]; };
layout(std430, set = 0, binding = 3) writeonly buffer WaterCmdBuf   { DrawIndexedIndirectCommand waterCmds[]; };
layout(std430, set = 0, binding = 4) buffer           DrawCountBuf  { uint drawCounts[2]; };

bool isVisibleAABB(vec3 minP, vec3 maxP) {
    for (int i = 0; i < 6; ++i) {
        vec4 p = ubo.planes[i];
        vec3 pv = vec3(p.x >= 0.0 ? maxP.x : minP.x,
                       p.y >= 0.0 ? maxP.y : minP.y,
                       p.z >= 0.0 ? maxP.z : minP.z);
        if (dot(p.xyz, pv) + p.w < 0.0) return false;
    }
    return true;
}

void main() {
    uint idx = gl_GlobalInvocationID.x;
    if (idx >= ubo.params.x) return;

    ChunkGpuMeta m = chunks[idx];
    if ((m.chunkOrigin.w & 1u) == 0u) return; // Inactive slot

    if (ubo.params.y != 0u && !isVisibleAABB(m.aabbMin.xyz, m.aabbMax.xyz)) {
        return;
    }

    if (m.opaqueIndexCnt > 0u) {
        uint outIdx = atomicAdd(drawCounts[0], 1u);
        if (outIdx < ubo.params.w) {
            opaqueCmds[outIdx] = DrawIndexedIndirectCommand(
                m.opaqueIndexCnt, 1u, 0u, int(m.opaqueVertOff), idx);
        }
    }

    if (ubo.params.z != 0u && m.waterIndexCnt > 0u) {
        uint outIdx = atomicAdd(drawCounts[1], 1u);
        if (outIdx < ubo.params.w) {
            waterCmds[outIdx] = DrawIndexedIndirectCommand(
                m.waterIndexCnt, 1u, 0u, int(m.waterVertOff), idx);
        }
    }
}
```

### `shaders/voxel.vert` 对应改造
- 在 Global Descriptor Set 0 增加 `binding = 2`（只读 SSBO `ChunkGpuMeta chunks[]`）；
- 删除 `ChunkPushConstants`，直接通过：
  ```glsl
  ivec3 chunkOrigin = chunks[gl_BaseInstance].chunkOrigin.xyz;
  vec3  worldPos    = vec3(chunkOrigin) + vec3(lx, ly, lz);
  ```
- 硬件在执行 `vkCmdDrawIndexedIndirectCount` 时自动将 `cmd.vertexOffset` 加到 `sharedIndexBuffer[i]` 上，并将 `cmd.firstInstance` 传入 `gl_BaseInstance`！

---

## 6. 单帧 Synchronization2 管线屏障序列

在每一帧的主 CommandBuffer 中严格按以下顺序录制（零气泡、0 Validation Error）：

1. **Staging Uploads**：
   - 将新区块顶点拷贝到 `MegaVertexBuffer`，新元数据拷贝到 `ChunkMetaBuffer`；
   - `vkCmdFillBuffer(cmd, frame.drawCountBuffer, 0, 8, 0)`（清零本帧 Indirect 计数）；
2. **Barrier A (`TRANSFER -> COMPUTE & VERTEX`)**：
   - `srcStage = COPY | CLEAR`, `srcAccess = TRANSFER_WRITE`
   - `dstStage = COMPUTE_SHADER | VERTEX_ATTRIBUTE_INPUT | VERTEX_SHADER`, `dstAccess = SHADER_READ | SHADER_WRITE | VERTEX_ATTRIBUTE_READ`
3. **Compute Culling Pass**：
   - 绑定 `cullPipeline` 与当帧 Compute Descriptor Set；
   - `vkCmdDispatch((m_highWaterSlot + 63) / 64, 1, 1)`；
4. **Barrier B (`COMPUTE -> DRAW_INDIRECT & READBACK`)**：
   - `srcStage = COMPUTE_SHADER`, `srcAccess = SHADER_WRITE`
   - `dstStage = DRAW_INDIRECT | COPY`, `dstAccess = INDIRECT_COMMAND_READ | TRANSFER_READ`
5. **可选 8-byte 计数回读（给 ImGui 显示实时 GPU 剔除数）**：
   - `vkCmdCopyBuffer(cmd, frame.drawCountBuffer, frame.countReadbackBuffer, 8)`（下一轮 Fence 完成后 CPU 直接读取上 2 帧的精准 GPU `opaqueDrawCount` / `waterDrawCount`，零停顿！）；
6. **Dynamic Rendering 主绘制**：
   - Pass 1：Sky；
   - Pass 2：绑定 `MegaVertexBuffer` + `SharedIndexBuffer` + `voxelOpaquePipeline` → **单次** `vkCmdDrawIndexedIndirectCount(cmd, opaqueCmdBuf, 0, drawCountBuf, 0, maxDraws, sizeof(VkDrawIndexedIndirectCommand))`；
   - Pass 3：绑定 `voxelWaterPipeline` → **单次** `vkCmdDrawIndexedIndirectCount(cmd, waterCmdBuf, 0, drawCountBuf, 4, maxDraws, sizeof(VkDrawIndexedIndirectCommand))`；
   - Pass 4：选中方块线框；
   - Pass 5：ImGui Overlay。

> **ImGui A/B 对比**：保留 `Use GPU Indirect Culling` 开关或对照日志记录迁移前后 Draw Calls 与 FPS，方便在 AMD Vega 5825U 上实测收益。
