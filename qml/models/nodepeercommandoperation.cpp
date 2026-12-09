// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/models/nodepeercommandoperation.h>
#include <QPointer>

PeerCommandResult ProjectPeerCommandResult(const peercommands::Result& value)
{
    return {value.request.id, value.request.target.key, QString::number(value.request.target.node_id),
        value.request.target.display_address, value.error, value.query_error,
        static_cast<PeerCommandOperation::Outcome>(value.outcome), value.present, value.outcome_known,
        value.mutation_attempted, value.ban_applied, value.disconnect_confirmed,
        value.status_available, value.target_connected, value.ban_status_available, value.target_banned};
}
NodePeerCommandOperation::NodePeerCommandOperation(std::shared_ptr<peercommands::Store> store, peercommands::Request request,
    guithread::Post post, std::function<bool()> ready, std::function<void()> on_accepted, std::function<bool()> interested, QObject* parent)
    : PeerCommandOperation(parent), m_store(std::move(store)), m_ready(std::move(ready)), m_accepted(std::move(on_accepted)), m_interested(std::move(interested))
{
    const QPointer<NodePeerCommandOperation> observer{this};
    m_operation = std::make_shared<peercommands::Operation>(std::move(request), [post = std::move(post), observer] {
        if (post) post([observer] { if (observer) observer->refresh(); });
    });
}
PeerCommandResult NodePeerCommandOperation::result() const { return m_result ? ProjectPeerCommandResult(*m_result) : PeerCommandResult{}; }
bool NodePeerCommandOperation::confirm()
{
    if (m_confirmed || m_stopped) return false;
    const auto store = m_store;
    const auto operation = m_operation;
    const auto ready = m_ready;
    const auto on_accepted = m_accepted;
    const QPointer<NodePeerCommandOperation> guard{this};
    const bool available = ready && ready();
    if (!guard) return false;
    m_confirmed = true;
    if (!store || !available) {
        if (store) {
            store->refuse(operation, tr("The node is busy or closing. The peer command did not run."));
            refresh();
        } else {
            m_result.emplace();
            m_result->request = operation->request;
            m_result->present = true;
            m_result->error = tr("The peer command is no longer available.");
            if (interested()) Q_EMIT changed();
        }
        return false;
    }
    const auto submitted = store->submit(operation);
    if (guard) m_pending = bool(submitted);
    // Immediate GUI intent update is separate from the queued Native
    // terminal result, even when the worker finishes before confirm returns.
    if (submitted && on_accepted) on_accepted();
    if (guard) {
        if (submitted) {
            if (interested()) Q_EMIT changed();
        } else {
            refresh();
        }
    }
    return bool(submitted);
}
bool NodePeerCommandOperation::cancel()
{
    if (m_stopped || m_confirmed || !m_store || !m_store->cancel(m_operation)) return false;
    m_confirmed = true;
    refresh();
    return true;
}
bool NodePeerCommandOperation::recheck()
{
    if (m_stopped || m_pending || m_query_pending || !m_result || m_result->outcome_known || !m_store) return false;
    const auto store = m_store;
    const auto operation = m_operation;
    const auto ready = m_ready;
    const auto on_accepted = m_accepted;
    const QPointer<NodePeerCommandOperation> guard{this};
    const bool available = ready && ready();
    if (!guard) return false;
    if (!available) {
        store->refuseQuery(operation, tr("The node is busy or closing. Peer status was not refreshed."));
        refresh();
        return false;
    }
    const auto submitted = store->recheck(operation);
    if (guard) {
        m_query_pending = bool(submitted);
        m_pending = bool(submitted);
    }
    if (submitted && on_accepted) on_accepted();
    if (guard) {
        if (submitted) {
            if (interested()) Q_EMIT changed();
        } else {
            refresh();
        }
    }
    return bool(submitted);
}
void NodePeerCommandOperation::refresh()
{
    m_result = m_operation->result(); m_query_pending = m_operation->queryPending();
    m_pending = m_query_pending || (m_confirmed && !m_result);
    if (interested()) Q_EMIT changed();
}
void NodePeerCommandOperation::close()
{
    if (m_stopped) return;
    if (!m_confirmed && m_store) { m_store->cancel(m_operation); m_confirmed = true; m_result = m_operation->result(); }
    // Cleanup ends this snapshot's interest. It is not a new terminal
    // event and cannot reopen a prior error while a successor is attached.
    m_stopped = true;
}
