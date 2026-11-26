#pragma once

#include "core/types.h"
#include "render/vk_buffer.h"

#include <glm/vec4.hpp>
#include <vulkan/vulkan.h>

#pragma warning(push, 0)
#include <vk_mem_alloc.h>
#pragma warning(pop)

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace voxel {

class VulkanContext;

struct MegaBufferSlice {
    VmaVirtualAllocation allocation   = VK_NULL_HANDLE;
    VkDeviceSize         byteOffset   = 0;
    VkDeviceSize         byteSize     = 0;
    uint32_t             vertexOffset = 0; // byteOffset / sizeof(PackedVoxelVertex)
    uint32_t             quadCount    = 0;

    bool valid() const noexcept { return allocation != VK_NULL_HANDLE; }
};

struct alignas(16) ChunkGpuMeta {
    glm::ivec4 chunkOrigin{ 0, 0, 0, 0 };    // xyz = chunkCoord * CHUNK_SIZE, w = flags (bit0: active)
    glm::vec4  aabbMin{ 0.0f };              // xyz = world AABB min, w = 0
    glm::vec4  aabbMax{ 0.0f };              // xyz = world AABB max, w = 0
    uint32_t   opaqueVertOff  = 0;           // vertexOffset into MegaVertexBuffer
    uint32_t   opaqueIndexCnt = 0;           // opaqueQuads * 6
    uint32_t   waterVertOff   = 0;           // vertexOffset into MegaVertexBuffer
    uint32_t   waterIndexCnt  = 0;           // waterQuads * 6
};
static_assert(sizeof(ChunkGpuMeta) == 64);

struct GpuChunkPoolStats {
    uint64_t poolCapacityBytes = 0;
    uint64_t poolUsedBytes     = 0;
    uint32_t allocationCount   = 0;
    uint32_t activeChunkCount  = 0;
    uint32_t highWaterSlot     = 0;
    uint32_t maxSlots          = 0;
};

class GpuChunkPool {
public:
    static constexpr uint32_t MAX_GPU_CHUNKS = 32768;

    struct SlotEntry {
        bool            occupied = false;
        ChunkCoord      coord{ 0, 0, 0 };
        MegaBufferSlice opaqueSlice{};
        MegaBufferSlice waterSlice{};
        ChunkGpuMeta    meta{};
    };

    GpuChunkPool() = default;
    ~GpuChunkPool();

    GpuChunkPool(const GpuChunkPool&) = delete;
    GpuChunkPool& operator=(const GpuChunkPool&) = delete;

    bool init(const VulkanContext& ctx, const ImmediateUploader& uploader, uint32_t poolSizeMB);
    void shutdown();

    // Virtual sub-allocation inside the unified Mega Vertex Buffer (8-byte aligned).
    bool allocateSlice(VkDeviceSize byteSize, uint32_t quadCount, MegaBufferSlice& outSlice);
    void freeSliceImmediate(MegaBufferSlice& slice);

    // Assigns or updates a chunk's metadata slot. Returns old slices via outOldOpaque/outOldWater
    // so the caller can defer-free them after MAX_FRAMES_IN_FLIGHT frames.
    bool upsertChunk(const ChunkCoord&      coord,
                     const MegaBufferSlice& newOpaque,
                     const MegaBufferSlice& newWater,
                     MegaBufferSlice&       outOldOpaque,
                     MegaBufferSlice&       outOldWater,
                     uint32_t&              outSlotIndex);

    // Removes a chunk's metadata slot and returns its old slices for deferred free.
    bool removeChunk(const ChunkCoord& coord,
                     MegaBufferSlice&  outOldOpaque,
                     MegaBufferSlice&  outOldWater);

    // Clears all active chunks, appending every retired slice to outRetiredSlices for deferred free.
    void clearAll(std::vector<MegaBufferSlice>& outRetiredSlices);

    // Drains unique dirty slot indices so Renderer can stage their 64B ChunkGpuMeta updates once per frame.
    void consumeDirtyMetaSlots(std::vector<uint32_t>& outSlots);
    bool hasDirtyMetaSlots() const noexcept { return !m_dirtySlots.empty(); }

    VkBuffer       megaVertexBuffer() const noexcept { return m_megaVertexBuffer.buffer; }
    VkDeviceSize   megaVertexBufferSize() const noexcept { return m_megaVertexBuffer.size; }
    VkBuffer       metaBuffer() const noexcept { return m_metaBuffer.buffer; }
    VkDeviceSize   metaBufferSize() const noexcept { return m_metaBuffer.size; }
    uint32_t       maxSlots() const noexcept { return m_maxSlots; }
    uint32_t       highWaterSlot() const noexcept { return m_highWaterSlot; }
    uint32_t       activeChunkCount() const noexcept { return static_cast<uint32_t>(m_coordToSlot.size()); }

    const ChunkGpuMeta& slotMeta(uint32_t slot) const noexcept { return m_slots[slot].meta; }
    const SlotEntry&    slotEntry(uint32_t slot) const noexcept { return m_slots[slot]; }

    GpuChunkPoolStats queryStats() const;

private:
    void markSlotDirty(uint32_t slot);
    void recomputeHighWater();

    const VulkanContext* m_ctx = nullptr;

    AllocatedBuffer m_megaVertexBuffer{};
    VmaVirtualBlock m_virtualBlock = VK_NULL_HANDLE;
    AllocatedBuffer m_metaBuffer{};

    uint32_t m_maxSlots      = MAX_GPU_CHUNKS;
    uint32_t m_highWaterSlot = 0;

    std::vector<SlotEntry>                                  m_slots;
    std::vector<uint32_t>                                   m_freeSlots;
    std::vector<uint8_t>                                    m_dirtyFlags;
    std::vector<uint32_t>                                   m_dirtySlots;
    std::unordered_map<ChunkCoord, uint32_t, ChunkCoordHash> m_coordToSlot;

    bool m_loggedOutOfPoolMem = false;
};

} // namespace voxel
