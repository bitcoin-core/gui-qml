// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/nodesession.h>

#include <qml/models/preferencesstore.h>

#include <interfaces/handler.h>
#include <interfaces/node.h>

#include <utility>

NodeSession::NodeSession(execution::Executor& pool, interfaces::Node& node)
    : m_pool(pool),
      m_node(node),
      m_node_strand(pool),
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

bool NodeSession::postOn(execution::Strand& strand, std::function<void(interfaces::Node&)> work)
{
    if (!work) return false;
    return strand.post([node = &m_node, work = std::move(work)] { work(*node); });
}

bool NodeSession::postWithPreferences(PreferencesStore& preferences,
                                      std::function<void(interfaces::Node&, QSettings&)> work)
{
    if (!work) return false;
    return preferences.post([node = &m_node, work = std::move(work)](QSettings& settings) {
        work(*node, settings);
    });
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
    }
    if (on_closed) {
        m_node_strand.whenDrained(std::move(on_closed));
    }
}
