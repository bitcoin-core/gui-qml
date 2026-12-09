// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/models/walletlifecyclequeuemodel.h>
#include <QScopeGuard>
#include <algorithm>

WalletLifecycleQueueModel::WalletLifecycleQueueModel(QObject* parent) : QAbstractListModel(parent) {}
WalletLifecycleQueueModel::~WalletLifecycleQueueModel()
{
    auto entries = std::move(m_entries);
    for (const auto& entry : entries) { disconnect(entry.changed); disconnect(entry.destroyed); }
    for (const auto& entry : entries) if (entry.object && entry.operation->hasPrompt() && !entry.operation->busy()) (void)entry.operation->dismiss();
}
int WalletLifecycleQueueModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : int(m_entries.size()); }
QVariant WalletLifecycleQueueModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || size_t(index.row()) >= m_entries.size()) return {};
    if (role == OperationRole) return QVariant::fromValue(m_entries[size_t(index.row())].object.data());
    if (role == ActiveRole) return index.row() == 0;
    return {};
}
QHash<int, QByteArray> WalletLifecycleQueueModel::roleNames() const { return {{OperationRole, "operation"}, {ActiveRole, "active"}}; }
void WalletLifecycleQueueModel::setShowTerminalResults(bool value)
{
    if (m_terminals == value) return;
    m_terminals = value;
    const QPointer<WalletLifecycleQueueModel> guard{this}; Q_EMIT showTerminalResultsChanged(); if (guard) refresh();
}
bool WalletLifecycleQueueModel::refuse(const QString& id, const QString& reason)
{
    m_error = {QStringLiteral("DialogUnavailable"), reason, {}, {}};
    const auto error = m_error;
    const QPointer<WalletLifecycleQueueModel> guard{this}; Q_EMIT errorChanged(); if (guard) Q_EMIT commandRejected(id, error); return false;
}
bool WalletLifecycleQueueModel::offer(QObject* object)
{
    auto* operation = object ? qobject_cast<WalletLifecycleOperationInterface*>(object) : nullptr;
    if (!operation) return refuse({}, tr("This object is not a wallet operation."));
    const auto id = operation->operationId();
    if (std::any_of(m_entries.begin(), m_entries.end(), [object](const auto& entry) { return entry.object == object; })) return true;
    if (m_mutating || m_entries.size() == 32) return refuse(id, tr("Another wallet dialog is open. Close it and try again."));
    if (!m_terminals && operation->terminal()) return true;
    const QPointer<WalletLifecycleQueueModel> guard{this}; const QPointer<QObject> object_ref{object}; m_mutating = true;
    const auto reset = qScopeGuard([guard] { if (guard) { guard->m_mutating = false; guard->refresh(); } });
    const int row = int(m_entries.size()); beginInsertRows({}, row, row); if (!guard) return false;
    m_entries.push_back({object_ref, operation, id, {}, {}}); endInsertRows(); if (!guard) return false;
    if (object_ref) {
        // The common typed capability has no domain callbacks. Observe only
        // the public snapshot's ordinary change signal and QObject lifetime.
        m_entries.back().changed = operation->observe(this, [this] { refresh(); });
        m_entries.back().destroyed = connect(object, &QObject::destroyed, this, [this] { refresh(); });
    }
    if (!m_error.empty()) { m_error = {}; Q_EMIT errorChanged(); }
    return true;
}
bool WalletLifecycleQueueModel::erase(size_t row)
{
    if (m_mutating || row >= m_entries.size()) { m_refresh_pending = true; return false; }
    const QPointer<WalletLifecycleQueueModel> guard{this}; m_mutating = true;
    const auto reset = qScopeGuard([guard] { if (guard) { guard->m_mutating = false; if (guard->m_refresh_pending) guard->refresh(); } });
    beginRemoveRows({}, int(row), int(row)); if (!guard) return false;
    disconnect(m_entries[row].changed); disconnect(m_entries[row].destroyed); m_entries.erase(m_entries.begin() + row);
    endRemoveRows(); if (!guard) return false;
    if (row == 0 && !m_entries.empty()) Q_EMIT dataChanged(index(0), index(0), {ActiveRole});
    return true;
}
bool WalletLifecycleQueueModel::dismiss(QObject* operation)
{
    if (m_entries.empty() || !m_entries.front().object || m_entries.front().object != operation) {
        const auto* lifecycle_op = operation ? qobject_cast<WalletLifecycleOperationInterface*>(operation) : nullptr;
        return refuse(lifecycle_op ? lifecycle_op->operationId() : QString{}, tr("This answer belongs to a different wallet operation."));
    }
    const QString front_id = m_entries.front().id;
    if (m_entries.front().operation->busy()) return refuse(front_id, tr("Wait for the current wallet action to finish."));
    const QPointer<WalletLifecycleQueueModel> guard{this}; const auto action_result = m_entries.front().operation->dismiss();
    if (!guard) return action_result.accepted;
    if (!action_result.accepted) return refuse(front_id, action_result.error.message);
    return !m_entries.empty() && m_entries.front().id == front_id ? erase(0) : true;
}
void WalletLifecycleQueueModel::reportClosed(QObject* operation, QObject* prompt)
{
    // Native Popup exit may arrive after the next row became current. Such a
    // teardown status check cannot dismiss or authorize the successor.
    if (m_entries.empty() || !m_entries.front().object || m_entries.front().object != operation || !prompt) return;
    if (m_entries.front().operation->activePrompt() == prompt && m_entries.front().operation->hasPrompt() && !m_entries.front().operation->busy()) (void)dismiss(operation);
}
void WalletLifecycleQueueModel::refresh()
{
    if (m_mutating) { m_refresh_pending = true; return; }
    m_refresh_pending = false;
    for (size_t row = 0; row < m_entries.size();) {
        if (!m_entries[row].object || (!m_terminals && m_entries[row].operation->terminal())) { if (!erase(row)) return; }
        else ++row;
    }
}
