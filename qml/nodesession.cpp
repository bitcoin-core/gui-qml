// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/nodesession.h>

#include <interfaces/chain.h>
#include <interfaces/handler.h>
#include <interfaces/node.h>

#include <atomic>
#include <utility>

NodeSession::NodeSession(execution::Executor& pool, interfaces::Node& node, interfaces::Chain* chain)
    : m_pool(pool),
      m_node(node),
      m_chain(chain),
      m_node_strand(pool),
      m_settings_strand(pool),
      m_rpc_strand(pool),
      m_handlers(std::make_shared<std::vector<std::unique_ptr<interfaces::Handler>>>())
{
}

NodeSession::~NodeSession()
{
    close();
}

bool NodeSession::postNode(std::function<void(interfaces::Node&)> work)
{
    if (!work) return false;
    return m_node_strand.post([node = &m_node, work = std::move(work)] { work(*node); });
}

bool NodeSession::postChain(std::function<void(interfaces::Chain&)> work)
{
    if (!work || !m_chain) return false;
    return m_node_strand.post([chain = m_chain, work = std::move(work)] { work(*chain); });
}

bool NodeSession::postSettings(std::function<void(interfaces::Node&)> work)
{
    if (!work) return false;
    return m_settings_strand.post([node = &m_node, work = std::move(work)] { work(*node); });
}

bool NodeSession::postRpc(std::function<void(interfaces::Node&)> work)
{
    if (!work) return false;
    return m_rpc_strand.post([node = &m_node, work = std::move(work)] { work(*node); });
}

bool NodeSession::postUrgent(std::function<void(interfaces::Node&)> work)
{
    if (!work) return false;
    return m_pool.post([node = &m_node, work = std::move(work)] { work(*node); });
}

void NodeSession::registerHandler(std::function<std::unique_ptr<interfaces::Handler>(interfaces::Node&)> factory)
{
    if (!factory) return;
    m_node_strand.post([node = &m_node, handlers = m_handlers, factory = std::move(factory)] {
        if (auto handler = factory(*node)) {
            handlers->push_back(std::move(handler));
        }
    });
}

void NodeSession::close(std::function<void()> on_closed)
{
    if (!m_closing) {
        m_closing = true;
        m_node_strand.post([handlers = m_handlers] { handlers->clear(); });
        m_node_strand.close();
        m_settings_strand.close();
        m_rpc_strand.close();
    }
    if (!on_closed) return;

    auto remaining = std::make_shared<std::atomic<int>>(3);
    auto done = std::make_shared<std::function<void()>>(std::move(on_closed));
    auto tick = [remaining, done] {
        if (remaining->fetch_sub(1, std::memory_order_acq_rel) == 1 && *done) {
            (*done)();
        }
    };
    m_node_strand.whenDrained(tick);
    m_settings_strand.whenDrained(tick);
    m_rpc_strand.whenDrained(tick);
}
