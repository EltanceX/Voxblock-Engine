#include "jobs/thread_pool.h"
#include "core/log.h"

#include <algorithm>

namespace voxel {

PriorityThreadPool::~PriorityThreadPool() {
    shutdown();
}

void PriorityThreadPool::init(uint32_t numWorkers) {
    shutdown();

    if (numWorkers == 0) {
        const uint32_t hw = std::thread::hardware_concurrency();
        numWorkers = (hw > 2) ? (hw - 2) : 1u;
    }
    numWorkers = std::clamp(numWorkers, 1u, 32u);

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = false;
    }

    m_workers.reserve(numWorkers);
    for (uint32_t i = 0; i < numWorkers; ++i) {
        m_workers.emplace_back(&PriorityThreadPool::workerLoop, this);
    }

    log::info("PriorityThreadPool initialized with %u worker thread(s)", numWorkers);
}

void PriorityThreadPool::shutdown() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_workers.empty()) {
            return;
        }
        m_stopping = true;
        while (!m_queue.empty()) {
            m_queue.pop();
        }
        m_pendingCount.store(0, std::memory_order_relaxed);
    }
    m_cv.notify_all();

    for (auto& t : m_workers) {
        if (t.joinable()) {
            t.join();
        }
    }
    m_workers.clear();
}

void PriorityThreadPool::enqueue(int32_t priority, std::function<void()> task) {
    if (!task) return;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopping) return;
        m_queue.push(PrioritizedTask{ priority, m_nextSeq++, std::move(task) });
        m_pendingCount.store(m_queue.size(), std::memory_order_relaxed);
    }
    m_cv.notify_one();
}

void PriorityThreadPool::clearPending() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        while (!m_queue.empty()) {
            m_queue.pop();
        }
        m_pendingCount.store(0, std::memory_order_relaxed);
    }
    m_idleCv.notify_all();
}

void PriorityThreadPool::waitIdle() {
    std::unique_lock<std::mutex> lock(m_mutex);
    m_idleCv.wait(lock, [this]() {
        return m_queue.empty() && m_inFlightTasks == 0;
    });
}

void PriorityThreadPool::workerLoop() {
    while (true) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this]() { return m_stopping || !m_queue.empty(); });
            if (m_stopping) {
                return;
            }
            task = std::move(const_cast<PrioritizedTask&>(m_queue.top()).fn);
            m_queue.pop();
            m_inFlightTasks++;
            m_pendingCount.store(m_queue.size(), std::memory_order_relaxed);
        }

        m_activeCount.fetch_add(1, std::memory_order_relaxed);
        if (task) {
            task();
        }
        m_activeCount.fetch_sub(1, std::memory_order_relaxed);

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_inFlightTasks--;
            if (m_inFlightTasks == 0 && m_queue.empty()) {
                m_idleCv.notify_all();
            }
        }
    }
}

} // namespace voxel
