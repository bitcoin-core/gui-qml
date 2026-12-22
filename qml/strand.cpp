// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/strand.h>

#include <deque>
#include <mutex>
#include <utility>
#include <vector>

namespace execution {

namespace {
thread_local const void* g_active_strand{nullptr};

struct ActiveStrandScope {
    const void* previous;
    explicit ActiveStrandScope(const void* current) noexcept
        : previous(std::exchange(g_active_strand, current)) {}
    ~ActiveStrandScope() noexcept { g_active_strand = previous; }
};
} // namespace

struct Strand::State : std::enable_shared_from_this<Strand::State> {
    explicit State(Executor& exec) : executor(exec) {}

    bool post(std::function<void()> task)
    {
        if (!task) return false;
        bool should_schedule{false};
        {
            std::lock_guard lock{mutex};
            if (closed) return false;
            tasks.push_back(std::move(task));
            if (!scheduled) {
                scheduled = true;
                should_schedule = true;
            }
        }
        if (should_schedule) {
            if (!executor.post([self = shared_from_this()] { self->run(); })) {
                std::deque<std::function<void()>> dropped;
                std::vector<std::function<void()>> ready;
                {
                    std::lock_guard lock{mutex};
                    closed = true;
                    scheduled = false;
                    dropped.swap(tasks);
                    ready.swap(listeners);
                }
                dropped.clear();
                notifyDrain(std::move(ready));
                return false;
            }
        }
        return true;
    }

    void run()
    {
        for (;;) {
            std::function<void()> task;
            std::vector<std::function<void()>> ready;
            {
                std::lock_guard lock{mutex};
                if (tasks.empty()) {
                    scheduled = false;
                    if (closed) ready.swap(listeners);
                } else {
                    task.swap(tasks.front());
                    tasks.pop_front();
                }
            }
            if (!task) {
                notifyDrain(std::move(ready));
                return;
            }

            {
                ActiveStrandScope scope{this};
                task();
                // Destroy captures outside the mutex before the next idle check.
                task = {};
            }

            bool more{false};
            {
                std::lock_guard lock{mutex};
                more = !tasks.empty();
            }
            if (!more) continue;

            // Yield back to the underlying executor for fair interleaving.
            // If the executor rejected because it is stopping, finish already-
            // accepted work on this thread rather than dropping it.
            if (executor.post([self = shared_from_this()] { self->run(); })) {
                return;
            }
        }
    }

    void close()
    {
        std::vector<std::function<void()>> ready;
        {
            std::lock_guard lock{mutex};
            closed = true;
            if (!scheduled) ready.swap(listeners);
        }
        notifyDrain(std::move(ready));
    }

    void whenDrained(std::function<void()> done)
    {
        if (!done) return;
        {
            std::lock_guard lock{mutex};
            if (!closed || scheduled) {
                listeners.push_back(std::move(done));
                return;
            }
        }
        notifyDrain({std::move(done)});
    }

    void notifyDrain(std::vector<std::function<void()>> ready)
    {
        if (ready.empty()) return;
        auto deliver = [ready = std::move(ready)] {
            for (const auto& cb : ready) cb();
        };
        if (!executor.post(deliver)) {
            deliver();
        }
    }

    Executor& executor;
    mutable std::mutex mutex;
    std::deque<std::function<void()>> tasks;
    std::vector<std::function<void()>> listeners;
    bool closed{false};
    bool scheduled{false};
};

Strand::Strand(Executor& executor) : m_state(std::make_shared<State>(executor)) {}

bool Strand::post(std::function<void()> task)
{
    return m_state && m_state->post(std::move(task));
}

void Strand::close()
{
    if (m_state) m_state->close();
}

bool Strand::closed() const
{
    if (!m_state) return true;
    std::lock_guard lock{m_state->mutex};
    return m_state->closed;
}

void Strand::whenDrained(std::function<void()> done)
{
    if (m_state) m_state->whenDrained(std::move(done));
}

bool Strand::onCurrentThread() const noexcept
{
    return m_state && g_active_strand == m_state.get();
}

} // namespace execution
