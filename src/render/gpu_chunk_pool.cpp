#include "render/gpu_chunk_pool.h"
#include "render/vk_context.h"
#include "core/log.h"

#include <algorithm>
#include <limits>

namespace voxel {

GpuChunkPool::~GpuChunkPool() {
    shutdown();
}

bool GpuChunkPool::init(const VulkanContext& ctx, const ImmediateUploader& uploader, uint32_t poolSizeMB) {
    shutdown();
    m_ctx = &ctx;

    uint32_t requestedMB = poolSizeMB;
    if (requestedMB == 0) {
        const auto mem = ctx.queryDeviceLocalMemory();
        const uint64_t budgetMB = mem.budgetBytes / (1024ull * 1024ull);
        if (budgetMB > 0) {
            // Auto-size to ~40% of device-local VRAM budget, rounded to 64 MB steps (256..1024 MB)
            uint32_t targetMB = static_cast<uint32_t>((budgetMB * 40ull) / 100ull);
            targetMB = (targetMB / 64u) * 64u;
            requestedMB = std::clamp(targetMB, 256u, 1024u);
        } else {
            requestedMB = 512u;
        }
        log::info("GpuChunkPool auto-sized MegaVertexBuffer to %u MB (GPU VRAM budget=%llu MB)",
                  requestedMB, static_cast<unsigned long long>(budgetMB));
    }

    const uint32_t clampedMB = std::clamp(requestedMB, 32u, 2048u);
    VkDeviceSize   tryBytes  = static_cast<VkDeviceSize>(clampedMB) * 1024u * 1024u;

    // Attempt requested VRAM size; step down gracefully on constrained iGPUs
    while (tryBytes >= 32ull * 1024ull * 1024ull) {
        m_megaVertexBuffer = createBuffer(
            ctx.allocator(),
            tryBytes,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
            0);
        if (m_megaVertexBuffer.buffer != VK_NULL_HANDLE) {
            break;
        }
        log::warn("MegaVertexBuffer allocation of %.0f MB failed; retrying with half size",
                  static_cast<double>(tryBytes) / (1024.0 * 1024.0));
        tryBytes /= 2;
    }

    if (m_megaVertexBuffer.buffer == VK_NULL_HANDLE) {
        log::error("GpuChunkPool: failed to allocate MegaVertexBuffer");
        shutdown();
        return false;
    }

    VmaVirtualBlockCreateInfo blockInfo{};
    blockInfo.size = m_megaVertexBuffer.size;
    if (vmaCreateVirtualBlock(&blockInfo, &m_virtualBlock) != VK_SUCCESS) {
        log::error("GpuChunkPool: vmaCreateVirtualBlock failed");
        shutdown();
        return false;
    }

    const uint32_t hwMaxIndirect = ctx.maxDrawIndirectCount();
    m_maxSlots = (hwMaxIndirect > 0) ? std::min(MAX_GPU_CHUNKS, hwMaxIndirect) : MAX_GPU_CHUNKS;

    const VkDeviceSize metaBytes = static_cast<VkDeviceSize>(m_maxSlots) * sizeof(ChunkGpuMeta);
    m_metaBuffer = createBuffer(
        ctx.allocator(),
        metaBytes,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        0);
    if (m_metaBuffer.buffer == VK_NULL_HANDLE) {
        log::error("GpuChunkPool: failed to allocate ChunkGpuMeta SSBO");
        shutdown();
        return false;
    }

    // Zero-initialize all GPU metadata slots so every slot starts inactive (chunkOrigin.w == 0)
    const bool cleared = uploader.submit([&](VkCommandBuffer cmd) {
        vkCmdFillBuffer(cmd, m_metaBuffer.buffer, 0, metaBytes, 0);
    });
    if (!cleared) {
        log::error("GpuChunkPool: failed to zero-initialize ChunkGpuMeta SSBO");
        shutdown();
        return false;
    }

    m_slots.assign(m_maxSlots, SlotEntry{});
    m_dirtyFlags.assign(m_maxSlots, 0);
    m_dirtySlots.clear();
    m_dirtySlots.reserve(1024);
    m_coordToSlot.clear();
    m_coordToSlot.reserve(m_maxSlots);

    m_freeSlots.resize(m_maxSlots);
    for (uint32_t i = 0; i < m_maxSlots; ++i) {
        m_freeSlots[i] = (m_maxSlots - 1u) - i; // pop_back yields 0, 1, 2, ...
    }
    m_highWaterSlot      = 0;
    m_loggedOutOfPoolMem = false;

    log::info("GpuChunkPool ready: MegaVertexBuffer=%.1f MB (%llu max verts), MetaSSBO=%u slots (%.1f KB)",
              static_cast<double>(m_megaVertexBuffer.size) / (1024.0 * 1024.0),
              static_cast<unsigned long long>(m_megaVertexBuffer.size / sizeof(PackedVoxelVertex)),
              m_maxSlots,
              static_cast<double>(metaBytes) / 1024.0);
    return true;
}

void GpuChunkPool::shutdown() {
    if (m_virtualBlock != VK_NULL_HANDLE) {
        vmaClearVirtualBlock(m_virtualBlock);
        vmaDestroyVirtualBlock(m_virtualBlock);
        m_virtualBlock = VK_NULL_HANDLE;
    }
    if (m_ctx) {
        destroyBuffer(m_ctx->allocator(), m_metaBuffer);
        destroyBuffer(m_ctx->allocator(), m_megaVertexBuffer);
        m_ctx = nullptr;
    }
    m_slots.clear();
    m_freeSlots.clear();
    m_dirtyFlags.clear();
    m_dirtySlots.clear();
    m_coordToSlot.clear();
    m_highWaterSlot = 0;
}

bool GpuChunkPool::allocateSlice(VkDeviceSize byteSize, uint32_t quadCount, MegaBufferSlice& outSlice) {
    outSlice = {};
    if (byteSize == 0 || quadCount == 0) {
        return true;
    }
    if (m_virtualBlock == VK_NULL_HANDLE) {
        return false;
    }

    VmaVirtualAllocationCreateInfo allocInfo{};
    allocInfo.size      = byteSize;
    allocInfo.alignment = sizeof(PackedVoxelVertex);
    allocInfo.flags     = VMA_VIRTUAL_ALLOCATION_CREATE_STRATEGY_MIN_TIME_BIT;

    VmaVirtualAllocation alloc  = VK_NULL_HANDLE;
    VkDeviceSize         offset = 0;
    const VkResult       res    = vmaVirtualAllocate(m_virtualBlock, &allocInfo, &alloc, &offset);
    if (res != VK_SUCCESS) {
        if (!m_loggedOutOfPoolMem) {
            const auto stats = queryStats();
            log::warn("GpuChunkPool: MegaVertexBuffer out of space (requested %llu B, used %.1f / %.1f MB); consider --vram-pool-mb",
                      static_cast<unsigned long long>(byteSize),
                      static_cast<double>(stats.poolUsedBytes) / (1024.0 * 1024.0),
                      static_cast<double>(stats.poolCapacityBytes) / (1024.0 * 1024.0));
            m_loggedOutOfPoolMem = true;
        }
        return false;
    }

    const uint64_t vertOffset64 = offset / sizeof(PackedVoxelVertex);
    if (vertOffset64 > static_cast<uint64_t>(std::numeric_limits<int32_t>::max())) {
        vmaVirtualFree(m_virtualBlock, alloc);
        log::error("GpuChunkPool: vertex offset exceeds int32_t range");
        return false;
    }

    outSlice.allocation   = alloc;
    outSlice.byteOffset   = offset;
    outSlice.byteSize     = byteSize;
    outSlice.vertexOffset = static_cast<uint32_t>(vertOffset64);
    outSlice.quadCount    = quadCount;
    m_loggedOutOfPoolMem  = false;
    return true;
}

void GpuChunkPool::freeSliceImmediate(MegaBufferSlice& slice) {
    if (slice.allocation != VK_NULL_HANDLE && m_virtualBlock != VK_NULL_HANDLE) {
        vmaVirtualFree(m_virtualBlock, slice.allocation);
    }
    slice = {};
}

bool GpuChunkPool::upsertChunk(const ChunkCoord&      coord,
                               const MegaBufferSlice& newOpaque,
                               const MegaBufferSlice& newWater,
                               MegaBufferSlice&       outOldOpaque,
                               MegaBufferSlice&       outOldWater,
                               uint32_t&              outSlotIndex) {
    outOldOpaque = {};
    outOldWater  = {};
    outSlotIndex = 0;

    uint32_t slot = 0;
    auto it = m_coordToSlot.find(coord);
    if (it != m_coordToSlot.end()) {
        slot         = it->second;
        outOldOpaque = m_slots[slot].opaqueSlice;
        outOldWater  = m_slots[slot].waterSlice;
    } else {
        if (m_freeSlots.empty()) {
            log::warn("GpuChunkPool: reached MAX_GPU_CHUNKS (%u); cannot allocate new slot", m_maxSlots);
            return false;
        }
        slot = m_freeSlots.back();
        m_freeSlots.pop_back();
        m_coordToSlot.emplace(coord, slot);
        if (slot + 1u > m_highWaterSlot) {
            m_highWaterSlot = slot + 1u;
        }
    }

    SlotEntry& entry  = m_slots[slot];
    entry.occupied    = true;
    entry.coord       = coord;
    entry.opaqueSlice = newOpaque;
    entry.waterSlice  = newWater;

    const glm::ivec3 origin = coord * CHUNK_SIZE;
    const glm::vec3  minP(static_cast<float>(origin.x),
                          static_cast<float>(origin.y),
                          static_cast<float>(origin.z));
    const glm::vec3  maxP = minP + glm::vec3(static_cast<float>(CHUNK_SIZE));

    ChunkGpuMeta meta{};
    meta.chunkOrigin    = glm::ivec4(origin, 1); // bit 0 = active
    meta.aabbMin        = glm::vec4(minP, 0.0f);
    meta.aabbMax        = glm::vec4(maxP, 0.0f);
    meta.opaqueVertOff  = newOpaque.valid() ? newOpaque.vertexOffset : 0u;
    meta.opaqueIndexCnt = newOpaque.valid() ? (newOpaque.quadCount * 6u) : 0u;
    meta.waterVertOff   = newWater.valid() ? newWater.vertexOffset : 0u;
    meta.waterIndexCnt  = newWater.valid() ? (newWater.quadCount * 6u) : 0u;
    entry.meta          = meta;

    markSlotDirty(slot);
    outSlotIndex = slot;
    return true;
}

bool GpuChunkPool::removeChunk(const ChunkCoord& coord,
                               MegaBufferSlice&  outOldOpaque,
                               MegaBufferSlice&  outOldWater) {
    outOldOpaque = {};
    outOldWater  = {};

    auto it = m_coordToSlot.find(coord);
    if (it == m_coordToSlot.end()) {
        return false;
    }

    const uint32_t slot = it->second;
    m_coordToSlot.erase(it);

    SlotEntry& entry = m_slots[slot];
    outOldOpaque     = entry.opaqueSlice;
    outOldWater      = entry.waterSlice;

    entry.occupied    = false;
    entry.opaqueSlice = {};
    entry.waterSlice  = {};
    entry.meta        = ChunkGpuMeta{}; // chunkOrigin.w == 0 (inactive)

    markSlotDirty(slot);
    m_freeSlots.push_back(slot);
    recomputeHighWater();
    return true;
}

void GpuChunkPool::clearAll(std::vector<MegaBufferSlice>& outRetiredSlices) {
    for (uint32_t slot = 0; slot < m_highWaterSlot; ++slot) {
        SlotEntry& entry = m_slots[slot];
        if (!entry.occupied) continue;

        if (entry.opaqueSlice.valid()) outRetiredSlices.push_back(entry.opaqueSlice);
        if (entry.waterSlice.valid())  outRetiredSlices.push_back(entry.waterSlice);

        entry.occupied    = false;
        entry.opaqueSlice = {};
        entry.waterSlice  = {};
        entry.meta        = ChunkGpuMeta{};
        markSlotDirty(slot);
    }

    m_coordToSlot.clear();
    m_freeSlots.resize(m_maxSlots);
    for (uint32_t i = 0; i < m_maxSlots; ++i) {
        m_freeSlots[i] = (m_maxSlots - 1u) - i;
    }
    m_highWaterSlot = 0;
}

void GpuChunkPool::consumeDirtyMetaSlots(std::vector<uint32_t>& outSlots) {
    outSlots.clear();
    outSlots.swap(m_dirtySlots);
    for (uint32_t slot : outSlots) {
        m_dirtyFlags[slot] = 0;
    }
}

void GpuChunkPool::markSlotDirty(uint32_t slot) {
    if (slot < m_dirtyFlags.size() && m_dirtyFlags[slot] == 0) {
        m_dirtyFlags[slot] = 1;
        m_dirtySlots.push_back(slot);
    }
}

void GpuChunkPool::recomputeHighWater() {
    while (m_highWaterSlot > 0 && !m_slots[m_highWaterSlot - 1u].occupied) {
        --m_highWaterSlot;
    }
}

GpuChunkPoolStats GpuChunkPool::queryStats() const {
    GpuChunkPoolStats stats{};
    stats.poolCapacityBytes = m_megaVertexBuffer.size;
    stats.activeChunkCount  = static_cast<uint32_t>(m_coordToSlot.size());
    stats.highWaterSlot     = m_highWaterSlot;
    stats.maxSlots          = m_maxSlots;

    if (m_virtualBlock != VK_NULL_HANDLE) {
        VmaStatistics vmaStats{};
        vmaGetVirtualBlockStatistics(m_virtualBlock, &vmaStats);
        stats.poolUsedBytes   = vmaStats.allocationBytes;
        stats.allocationCount = vmaStats.allocationCount;
    }
    return stats;
}

} // namespace voxel
