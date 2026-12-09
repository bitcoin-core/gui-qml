// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/models/receivedpaymentsmodel.h>

#include <utility>

ReceivedPaymentsModel::ReceivedPaymentsModel(Callbacks callbacks, QObject* parent)
    : QObject(parent), m_callbacks(std::move(callbacks))
{
    m_poll.setInterval(1000);
    connect(&m_poll, &QTimer::timeout, this, &ReceivedPaymentsModel::poll);
}
ReceivedPaymentsModel::~ReceivedPaymentsModel() { close(); }
bool ReceivedPaymentsModel::fresh() const
{
    return !m_closed && m_phase == Ready && m_snapshot && m_callbacks.current && m_callbacks.current()
        && m_callbacks.nativeRevision && m_snapshot->native_revision == m_callbacks.nativeRevision();
}
QString ReceivedPaymentsModel::errorText() const
{
    return m_phase == Failed || m_phase == Rejected ? tr("Payments could not be checked. Try again.") : QString{};
}
CAmount ReceivedPaymentsModel::amount(const QString& address) const
{
    if (!m_snapshot || address.isEmpty()) return 0;
    const auto it = m_snapshot->totals.find(address);
    return it == m_snapshot->totals.end() ? 0 : it->second;
}
bool ReceivedPaymentsModel::observed(const QString& address) const
{
    return m_snapshot && !address.isEmpty() && m_snapshot->observed.contains(address);
}
void ReceivedPaymentsModel::consume()
{
    if (m_closed) return;
    if (!configured()) {
        if (m_phase != Rejected) {
            m_phase = Rejected;
            const QPointer<ReceivedPaymentsModel> guard{this};
            Q_EMIT changed(); if (guard) Q_EMIT committed();
        }
        return;
    }
    if (m_applying) { m_again = true; return; }
    auto update = m_callbacks.take();
    if (!update) return;
    if (update->snapshot && update->snapshot->opening != m_callbacks.opening) {
        if (m_callbacks.dispose) m_callbacks.dispose(std::move(update->snapshot));
        return;
    }
    if (update->status == walletpayments::Status::Closed) {
        if (update->snapshot && m_callbacks.dispose) m_callbacks.dispose(std::move(update->snapshot));
        close(); return;
    }
    m_applying = true;
    m_revision = update->revision;
    switch (update->status) {
    case walletpayments::Status::Ready: m_phase = Ready; break;
    case walletpayments::Status::Pending: m_phase = Refreshing; break;
    case walletpayments::Status::Failed: m_phase = Failed; break;
    case walletpayments::Status::Rejected: m_phase = Rejected; break;
    case walletpayments::Status::Closed: m_phase = Closed; break;
    }
    if (update->snapshot) {
        auto previous = std::exchange(m_snapshot, std::move(update->snapshot));
        if (previous && m_callbacks.dispose) m_callbacks.dispose(std::move(previous));
    }
    if (update->needs_poll) m_poll.start(); else m_poll.stop();
    if (fresh() && m_callbacks.acknowledge) m_callbacks.acknowledge();
    const QPointer<ReceivedPaymentsModel> guard{this};
    Q_EMIT changed(); if (!guard || m_closed) return;
    // The compatibility wrapper owns its bounded string formatting. Keeping
    // this value callback local also permits reentrant owner destruction.
    const auto transactions = m_callbacks.transactions;
    if (transactions && !update->transactions.empty()) transactions(update->transactions);
    if (!guard || m_closed) return;
    if (update->rescan) { Q_EMIT rescanRequested(); if (!guard || m_closed) return; }
    m_applying = false;
    Q_EMIT committed(); if (!guard || m_closed) return;
    if (std::exchange(m_again, false)) QTimer::singleShot(0, this, &ReceivedPaymentsModel::consume);
}
void ReceivedPaymentsModel::invalidate()
{
    if (m_closed) return;
    if (!fresh() && m_phase != Failed && m_phase != Rejected) m_phase = Refreshing;
    if (fresh() && m_callbacks.acknowledge) m_callbacks.acknowledge();
    const QPointer<ReceivedPaymentsModel> guard{this};
    Q_EMIT changed(); if (guard) Q_EMIT committed();
}
void ReceivedPaymentsModel::poll() { if (!m_closed && configured() && m_callbacks.poll) m_callbacks.poll(); }
void ReceivedPaymentsModel::retry()
{
    if (m_closed || !configured() || !m_callbacks.retry) return;
    m_callbacks.retry();
    invalidate();
}
void ReceivedPaymentsModel::close()
{
    if (std::exchange(m_closed, true)) return;
    m_poll.stop(); m_phase = Closed; m_applying = m_again = false;
    if (m_snapshot && m_callbacks.dispose) m_callbacks.dispose(std::move(m_snapshot));
    m_callbacks = {};
    const QPointer<ReceivedPaymentsModel> guard{this};
    Q_EMIT changed(); if (guard) Q_EMIT committed();
}

void RequestPaymentModel::setReader(ReceivedPaymentsModel* reader)
{
    if (m_reader == reader) return;
    if (m_bound) return;
    disconnect(m_connection); disconnect(m_destroyed); m_reader = reader;
    if (reader) {
        m_bound = true;
        m_connection = connect(reader, &ReceivedPaymentsModel::changed, this, &RequestPaymentModel::refresh);
        m_destroyed = connect(reader, &QObject::destroyed, this, [this] { m_reader_closed = true; refresh(); });
    }
    refresh();
}
void RequestPaymentModel::setSource(QString request, QString address, bool used, bool available)
{
    if (request != m_request || address != m_address) m_used = false;
    m_request = std::move(request); m_address = std::move(address);
    m_source_used = used; m_available = available && !m_address.isEmpty();
    refresh();
}
void RequestPaymentModel::refresh()
{
    m_amount = m_reader ? m_reader->amount(m_address) : 0;
    m_used = m_used || m_source_used || (m_reader && m_reader->observed(m_address));
    Q_EMIT changed();
}
