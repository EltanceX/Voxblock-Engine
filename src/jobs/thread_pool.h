#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

namespace voxel {

class PriorityThreadPool {
public:
    PriorityThreadPool() = default;
    ~PriorityThreadPool();

    PriorityThreadPool(const PriorityThreadPool&) = delete;
    PriorityThreadPool& operator=(const PriorityThreadPool&) = delete;

    // numWorkers == 0 selects max(1, hardware_concurrency - 2)
    void init(uint32_t numWorkers = 0);
    void shutdown();

    // Higher priority value runs sooner; ties break FIFO
    void enqueue(int32_t priority, std::function<void()> task);

    // Discards queued tasks that have not started executing yet
    void clearPending();

    // Blocks until all queued and currently running tasks finish
    void waitIdle();

    uint32_t workerCount() const noexcept { return static_cast<uint32_t>(m_workers.size()); }
    size_t   pendingCount() const noexcept { return m_pendingCount.load(std::memory_order_relaxed); }
    uint32_t activeCount() const noexcept { return m_activeCount.load(std::memory_order_relaxed); }

private:
    struct PrioritizedTask {
        int32_t               priority = 0;
        uint64_t              seq      = 0;
        std::function<void()> fn;

        bool operator<(const PrioritizedTask& other) const noexcept {
            if (priority != other.priority) {
                return priority < other.priority; // max-heap on priority
            }
            return seq > other.seq; // earlier seq runs first on tie
        }
    };

    void workerLoop();

    std::vector<std::thread>            m_workers;
    mutable std::mutex                  m_mutex;
    std::condition_variable             m_cv;
    std::condition_variable             m_idleCv;
    std::priority_queue<PrioritizedTask> m_queue;
    uint64_t                            m_nextSeq       = 0;
    uint32_t                            m_inFlightTasks = 0;
    bool                                m_stopping      = false;

    std::atomic<size_t>   m_pendingCount{ 0 };
    std::atomic<uint32_t> m_activeCount{ 0 };
};

} // namespace voxel
