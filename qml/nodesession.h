// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_NODESESSION_H
#define BITCOIN_QML_NODESESSION_H

#include <qml/executor.h>
#include <qml/strand.h>

#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace interfaces {
class Chain;
class Handler;
class Node;
} // namespace interfaces

// Sole owner/gateway for interfaces::Node and interfaces::Chain calls from QML
// models. Routes each category of Core work onto its dedicated FIFO Strand on
// the app's ThreadPool (while urgent shutdown/stop posts directly to the pool)
// and disconnects registered Core handlers off the GUI thread during close().
class NodeSession final
{
public:
    NodeSession(execution::Executor& pool, interfaces::Node& node, interfaces::Chain* chain = nullptr);
    ~NodeSession();

    NodeSession(const NodeSession&) = delete;
    NodeSession& operator=(const NodeSession&) = delete;

    // Schedule work on the serialized node/chain strand.
    bool postNode(std::function<void(interfaces::Node&)> work);
    bool postChain(std::function<void(interfaces::Chain&)> work);

    // Schedule settings.json (rwSettings) work on the serialized settings strand.
    bool postSettings(std::function<void(interfaces::Node&)> work);

    // Schedule RPC console / listdescriptors work on the serialized RPC strand.
    bool postRpc(std::function<void(interfaces::Node&)> work);

    // Schedule urgent shutdown / "stop" directly on the underlying elastic pool
    // so it is never blocked behind slow node or RPC queries.
    bool postUrgent(std::function<void(interfaces::Node&)> work);

    // Register a Core notification handler on the node strand. The handler is
    // automatically disconnected on the node strand during close().
    void registerHandler(std::function<std::unique_ptr<interfaces::Handler>(interfaces::Node&)> factory);

    // Close strands, disconnect all registered handlers on the node strand,
    // and invoke `on_closed` once drained.
    void close(std::function<void()> on_closed = {});

    execution::Executor& pool() noexcept { return m_pool; }
    execution::Strand& nodeStrand() noexcept { return m_node_strand; }
    execution::Strand& settingsStrand() noexcept { return m_settings_strand; }
    execution::Strand& rpcStrand() noexcept { return m_rpc_strand; }

    // Direct access strictly for NodeSession-owned AsyncTasks already running on
    // one of this session's strands.
    interfaces::Node& unsafeNodeForStrand() noexcept { return m_node; }
    interfaces::Chain* unsafeChainForStrand() noexcept { return m_chain; }

private:
    execution::Executor& m_pool;
    interfaces::Node& m_node;
    interfaces::Chain* m_chain{nullptr};
    execution::Strand m_node_strand;
    execution::Strand m_settings_strand;
    execution::Strand m_rpc_strand;
    std::shared_ptr<std::vector<std::unique_ptr<interfaces::Handler>>> m_handlers;
    bool m_closing{false};
};

#endif // BITCOIN_QML_NODESESSION_H
