// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/threadpool.h>

#include <cassert>
#include <memory>
#include <stdexcept>
#include <thread>
#include <utility>

#if defined(__APPLE__) || defined(__linux__)
#include <pthread.h>
#endif

namespace execution {

struct ThreadPool::WorkerThread {
#if defined(__APPLE__)
    static constexpr size_t MACOS_STACK_SIZE{8 * 1024 * 1024};

    pthread_t handle{};
    bool active{false};

    WorkerThread() = default;
    explicit WorkerThread(std::function<void()> entry)
    {
        auto fn = std::make_unique<std::function<void()>>(std::move(entry));
        pthread_attr_t attr;
        if (pthread_attr_init(&attr) != 0) {
            throw std::runtime_error("pthread_attr_init failed");
        }
        // Core startup can exceed macOS's 512 KiB worker stack, especially under sanitizers.
        pthread_attr_setstacksize(&attr, MACOS_STACK_SIZE);
        const int rc = pthread_create(
            &handle, &attr,
            [](void* arg) -> void* {
                std::unique_ptr<std::function<void()>> target(static_cast<std::function<void()>*>(arg));
                pthread_setname_np("qml-worker");
                (*target)();
                return nullptr;
            },
            fn.get());
        pthread_attr_destroy(&attr);
        if (rc != 0) {
            throw std::runtime_error("pthread_create failed");
        }
        fn.release();
        active = true;
    }

    WorkerThread(WorkerThread&& other) noexcept
        : handle(other.handle), active(std::exchange(other.active, false))
    {
    }
    WorkerThread& operator=(WorkerThread&& other) noexcept
    {
        if (this != &other) {
            assert(!active);
            handle = other.handle;
            active = std::exchange(other.active, false);
        }
        return *this;
    }
    WorkerThread(const WorkerThread&) = delete;
    WorkerThread& operator=(const WorkerThread&) = delete;
    ~WorkerThread() { assert(!active); }

    bool joinable() const noexcept { return active; }
    void join()
    {
        if (std::exchange(active, false)) {
            pthread_join(handle, nullptr);
        }
    }
#else
    std::thread thread;

    WorkerThread() = default;
    explicit WorkerThread(std::function<void()> entry)
        : thread([entry = std::move(entry)] {
#if defined(__linux__)
              pthread_setname_np(pthread_self(), "qml-worker");
#endif
              entry();
          })
    {
    }
    WorkerThread(WorkerThread&&) noexcept = default;
    WorkerThread& operator=(WorkerThread&&) noexcept = default;
    WorkerThread(const WorkerThread&) = delete;
    WorkerThread& operator=(const WorkerThread&) = delete;

    bool joinable() const noexcept { return thread.joinable(); }
    void join()
    {
        if (thread.joinable()) thread.join();
    }
#endif
};

ThreadPool::ThreadPool(Config config)
    : m_min_threads(config.min_threads), m_idle_timeout(config.idle_timeout)
{
    std::lock_guard lock{m_mutex};
    for (size_t i{0}; i < m_min_threads; ++i) {
        spawnLocked();
    }
}

ThreadPool::~ThreadPool()
{
    stopAndJoin();
}

bool ThreadPool::post(std::function<void()> task)
{
    if (!task) return false;
    bool posted{true};
    {
        std::lock_guard lock{m_mutex};
        if (m_closed) return false;
        m_tasks.push_back(std::move(task));
        if (m_available < m_tasks.size()) {
            try {
                spawnLocked();
            } catch (...) {
                if (m_live == 0) {
                    m_tasks.pop_back();
                    posted = false;
                }
            }
        }
    }
    if (posted) m_ready.notify_one();
    return posted;
}

void ThreadPool::stopAndJoin()
{
    std::vector<WorkerThread> threads;
    {
        std::lock_guard lock{m_mutex};
        if (m_closed && m_threads.empty() && m_finished.empty()) return;
        m_closed = true;
    }
    m_ready.notify_all();

    {
        std::lock_guard lock{m_mutex};
        threads.swap(m_finished);
        for (auto& thread : m_threads) {
            threads.push_back(std::move(thread));
        }
        m_threads.clear();
    }
    for (auto& thread : threads) {
        if (thread.joinable()) thread.join();
    }
}

size_t ThreadPool::liveThreads() const
{
    std::lock_guard lock{m_mutex};
    return m_live;
}

void ThreadPool::spawnLocked()
{
    auto slot = m_threads.emplace(m_threads.end());
    ++m_live;
    ++m_available;
    try {
        *slot = WorkerThread([this, slot] { run(slot); });
    } catch (...) {
        --m_available;
        --m_live;
        m_threads.erase(slot);
        throw;
    }
}

void ThreadPool::reapFinished()
{
    std::vector<WorkerThread> to_join;
    {
        std::lock_guard lock{m_mutex};
        if (m_finished.empty()) return;
        to_join.swap(m_finished);
    }
    for (auto& thread : to_join) {
        if (thread.joinable()) thread.join();
    }
}

void ThreadPool::run(std::list<WorkerThread>::iterator self)
{
    std::unique_lock lock{m_mutex};
    for (;;) {
        if (m_tasks.empty() && !m_closed) {
            if (m_live > m_min_threads) {
                m_ready.wait_for(lock, m_idle_timeout, [this] { return m_closed || !m_tasks.empty(); });
            } else {
                m_ready.wait(lock, [this] { return m_closed || !m_tasks.empty(); });
            }
        }
        if (m_tasks.empty()) {
            if (m_closed) {
                --m_available;
                --m_live;
                return;
            }
            if (m_live > m_min_threads) {
                --m_available;
                --m_live;
                m_finished.push_back(std::move(*self));
                m_threads.erase(self);
                return;
            }
            continue;
        }
        std::function<void()> task;
        task.swap(m_tasks.front());
        m_tasks.pop_front();
        --m_available;
        lock.unlock();
        task();
        task = {};
        reapFinished();
        lock.lock();
        ++m_available;
    }
}

} // namespace execution
