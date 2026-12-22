// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_STRAND_H
#define BITCOIN_QML_STRAND_H

#include <qml/executor.h>

#include <functional>
#include <memory>

namespace execution {

// FIFO serialized Executor backed by an underlying Executor (ThreadPool in
// production, ManualExecutor in unit tests). Guarantees at most one task runs
// at a time for this strand without dedicating an OS thread.
class Strand final : public Executor
{
public:
    explicit Strand(Executor& executor);
    ~Strand() override = default;

    Strand(const Strand&) = delete;
    Strand& operator=(const Strand&) = delete;
    Strand(Strand&&) noexcept = default;
    Strand& operator=(Strand&&) noexcept = default;

    bool post(std::function<void()> task) override;
    void close();
    bool closed() const;

    // Invoke `done` once this strand is closed and all accepted tasks have
    // finished (and their captures have been destroyed). Delivered via the
    // underlying executor, or inline if the executor is already stopped.
    void whenDrained(std::function<void()> done);

    // True iff the calling thread is currently executing a task on this strand.
    bool onCurrentThread() const noexcept;

private:
    struct State;
    std::shared_ptr<State> m_state;
};

} // namespace execution

#endif // BITCOIN_QML_STRAND_H
