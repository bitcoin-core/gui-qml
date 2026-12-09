// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/models/networkmodel.h>
#include <qml/guithread.h>

#include <QPointer>

#include <algorithm>
#include <limits>
#include <utility>

NetworkModel::NetworkModel(Callbacks callbacks, QObject* parent) : QObject(parent)
{
    const auto post = guithread::ReliablePost(std::move(callbacks.post));
    const QPointer<NetworkModel> observer{this};
    m_service = std::make_unique<networkcommand::Service>(std::move(callbacks.queues),
        networkcommand::Callbacks{std::move(callbacks.observe), std::move(callbacks.set_active), std::move(callbacks.generation)},
        [post, observer] { post([observer] { if (observer) observer->publish(); }); },
        [post, observer, native_drained = std::move(callbacks.native_drained)] {
            if (native_drained) native_drained();
            post([observer] { if (observer) observer->finishDrain(); });
        });
}
NetworkModel::~NetworkModel() { dispose(); }
QString NetworkModel::error() const
{
    using Error = networkcommand::Error;
    switch (m_error) {
    case Error::None: return {};
    case Error::Unavailable: return tr("Network controls are not ready yet. Wait for the node status to load.");
    case Error::Rejected: return tr("The network change could not be started. Retry explicitly when the node is ready.");
    case Error::Unknown: return tr("The network change may not have been applied. It was not repeated.");
    case Error::Mismatch: return tr("The requested network state was not observed.");
    case Error::Closed: return tr("Network controls are closed.");
    }
    return {};
}
bool NetworkModel::requestActive(bool active)
{
    if (m_closed || m_request_id == std::numeric_limits<uint64_t>::max()) return false;
    ++m_request_id;
    m_incoming_pending = true; m_outcome = Pending; m_error = networkcommand::Error::None;
    // A captured public notification may precede its Domain/QML model.
    // The explicit successor owns that latest observed state, not an older
    // displayed frame. Domain still validates it against actual status updates.
    const auto base=std::max(m_status_input,m_snapshot.generation);
    const bool accepted = ready() && m_service->request({m_request_id, active, base, m_availability});
    if (!accepted) {
        m_incoming_pending = false; m_outcome = Rejected;
        m_error = ready() ? networkcommand::Error::Rejected : networkcommand::Error::Unavailable;
    }
    Q_EMIT changed();
    return accepted;
}
void NetworkModel::observe(bool active, uint64_t generation)
{
    if (m_closed) return;
    m_status_input=std::max(m_status_input,generation);
    m_service->observe({active, generation});
}
void NetworkModel::setAvailable(bool available)
{
    if (m_closed || m_availability == std::numeric_limits<uint64_t>::max()) return;
    m_available = available;
    ++m_availability;
    if (!m_service->setAvailable(available, m_availability)) m_error = networkcommand::Error::Rejected;
    Q_EMIT changed();
}
void NetworkModel::publish()
{
    if (m_drained) return;
    const auto value = m_service->snapshot();
    m_snapshot = value;
    if (value.acknowledged >= m_request_id) {
        m_incoming_pending = false; m_outcome = static_cast<Outcome>(value.outcome); m_error = value.error;
    }
    Q_EMIT changed();
}
void NetworkModel::dispose()
{
    if (std::exchange(m_closed, true)) return;
    m_available = false;
    m_service->dispose();
}
void NetworkModel::close()
{
    if (std::exchange(m_closed, true)) return;
    m_available = false;
    m_service->close();
    Q_EMIT changed();
}
void NetworkModel::finishDrain()
{
    if (m_drained) return;
    m_snapshot = m_service->snapshot();
    m_drained = true; m_incoming_pending = false; m_snapshot.pending = false;
    m_outcome = Closed; m_error = networkcommand::Error::Closed;
    const QPointer<NetworkModel> observer{this};
    Q_EMIT changed();
    if (observer) Q_EMIT shutdownFinished();
}
