// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_TEST_MOCKS_MANUALEXECUTOR_H
#define BITCOIN_TEST_MOCKS_MANUALEXECUTOR_H

#include <qml/executor.h>

#include <cstddef>
#include <deque>
#include <functional>
#include <utility>

class ManualExecutor final : public execution::Executor
{
public:
    bool post(std::function<void()> task) override
    {
        if (m_closed || !task) return false;
        m_tasks.push_back(std::move(task));
        return true;
    }

    void close() { m_closed = true; }
    bool closed() const noexcept { return m_closed; }
    size_t pending() const noexcept { return m_tasks.size(); }

    bool step()
    {
        if (m_tasks.empty()) return false;
        auto task = std::move(m_tasks.front());
        m_tasks.pop_front();
        task();
        return true;
    }

    size_t drain()
    {
        size_t count{0};
        while (step()) ++count;
        return count;
    }

private:
    std::deque<std::function<void()>> m_tasks;
    bool m_closed{false};
};

#endif // BITCOIN_TEST_MOCKS_MANUALEXECUTOR_H
