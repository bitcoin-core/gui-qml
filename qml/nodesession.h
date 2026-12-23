// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_NODESESSION_H
#define BITCOIN_QML_NODESESSION_H

#include <qml/asynctask.h>
#include <qml/executor.h>
#include <qml/strand.h>

#include <atomic>
#include <concepts>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

class PreferencesStore;
class QSettings;
class WalletSession;

namespace interfaces {
class Handler;
class Node;
} // namespace interfaces

// Sole owner/gateway for interfaces::Node calls from QML models. Serializes
// node work on its FIFO Strand on the app's ThreadPool (while urgent
// shutdown/stop posts directly to the pool) and disconnects registered Core
// handlers off the GUI thread during close().
class NodeSession final
{
public:
    NodeSession(execution::Executor& pool, interfaces::Node& node);
    ~NodeSession();

    NodeSession(const NodeSession&) = delete;
    NodeSession& operator=(const NodeSession&) = delete;

    // Schedule work on the serialized node strand.
    bool postNode(std::function<void(interfaces::Node&)> work);

    // Schedule work on a caller-owned strand on this session's pool.
    bool postOn(execution::Strand& strand, std::function<void(interfaces::Node&)> work);

    // Schedule work on PreferencesStore's strand with both Node and preferences access.
    bool postWithPreferences(PreferencesStore& preferences,
                             std::function<void(interfaces::Node&, QSettings&)> work);

    // Schedule urgent shutdown / "stop" directly on the underlying elastic pool
    // so it is never blocked behind slow node or RPC queries.
    bool postUrgent(std::function<void(interfaces::Node&)> work);

    // Run a single-flight AsyncTask with off-GUI interfaces::Node& access.
    template <typename Work, typename Done, typename Failed = std::function<void(std::exception_ptr)>>
    bool run(execution::AsyncTask& task, Work work, Done on_done, Failed on_failed = {})
    {
        return task.run(
            [node = &m_node, work = std::move(work)](const std::atomic_bool& cancelled) mutable {
                if constexpr (std::invocable<Work&, interfaces::Node&, const std::atomic_bool&>) {
                    return work(*node, cancelled);
                } else {
                    return work(*node);
                }
            },
            std::move(on_done),
            std::move(on_failed));
    }

    // Register a Core notification handler on the node strand. The handler is
    // automatically disconnected on the node strand during close().
    void registerHandler(std::function<std::unique_ptr<interfaces::Handler>(interfaces::Node&)> factory);

    // Close the node strand, disconnect all registered handlers off the GUI
    // thread, and invoke `on_closed` once drained.
    void close(std::function<void()> on_closed = {});

    execution::Executor& pool() noexcept { return m_pool; }
    execution::Strand& nodeStrand() noexcept { return m_node_strand; }

private:
    friend class WalletSession;

    execution::Executor& m_pool;
    interfaces::Node& m_node;
    execution::Strand m_node_strand;
    std::shared_ptr<std::vector<std::unique_ptr<interfaces::Handler>>> m_handlers;
    bool m_closing{false};
};

#endif // BITCOIN_QML_NODESESSION_H
