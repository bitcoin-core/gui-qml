// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_THREADPOOL_H
#define BITCOIN_QML_THREADPOOL_H

#include <qml/executor.h>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <list>
#include <mutex>
#include <vector>

namespace execution {

// Single app-owned elastic thread pool.
// Grows on demand when all live workers are busy so a blocked strand (wallet
// rescan, external signer, disk I/O, slow RPC) never starves shutdown or other
// strands. Idle threads above min_threads wind down after idle_timeout and are
// reaped lazily on worker threads or during stopAndJoin() — never on the GUI
// thread inside post().
class ThreadPool final : public Executor
{
public:
    struct Config {
        size_t min_threads{2};
        std::chrono::milliseconds idle_timeout{std::chrono::seconds{30}};
    };

    explicit ThreadPool(Config config);
    ThreadPool() : ThreadPool(Config{}) {}
    ~ThreadPool() override;

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    bool post(std::function<void()> task) override;

    // Close the pool, finish all accepted tasks, and join every worker thread.
    // Must not be called from inside a ThreadPool worker task.
    void stopAndJoin();

    size_t liveThreads() const;

private:
    struct WorkerThread;

    void spawnLocked();
    void run(std::list<WorkerThread>::iterator self);
    void reapFinished();

    const size_t m_min_threads;
    const std::chrono::milliseconds m_idle_timeout;
    mutable std::mutex m_mutex;
    std::condition_variable m_ready;
    std::deque<std::function<void()>> m_tasks;
    std::list<WorkerThread> m_threads;
    std::vector<WorkerThread> m_finished;
    size_t m_live{0};
    size_t m_available{0};
    bool m_closed{false};
};

} // namespace execution

#endif // BITCOIN_QML_THREADPOOL_H
