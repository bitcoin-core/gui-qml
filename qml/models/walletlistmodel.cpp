// Copyright (c) 2024-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/walletlistmodel.h>

#include <interfaces/node.h>
#include <qml/asyncjoin.h>
#include <qml/guithread.h>
#include <qml/models/walletmodel.h>

#include <QPointer>

namespace {
QList<int> RolesFor(unsigned fields)
{
    QList<int> roles;
    if (fields & walletlist::DisplayName) roles.append({Qt::DisplayRole, WalletListModel::DisplayNameRole});
    if (fields & walletlist::Load) roles.append(WalletListModel::LoadStateRole);
    if (fields & walletlist::Section) roles.append(WalletListModel::WalletSectionRole);
    if (fields & walletlist::Error) roles.append({WalletListModel::ErrorMessageRole, WalletListModel::RowErrorRole});
    if (fields & walletlist::Information) roles.append({WalletListModel::BalanceRole, WalletListModel::BalanceSatoshiRole, WalletListModel::BalanceKnownRole, WalletListModel::KeySchemeKindRole});
    else if (fields & walletlist::BalanceText) roles.append(WalletListModel::BalanceRole);
    if (fields & walletlist::OpenWallet) roles.append(WalletListModel::OpenWalletRole);
    if (fields & walletlist::Operation) roles.append(WalletListModel::OperationIdRole);
    return roles;
}
} // namespace

WalletListModel::WalletListModel(interfaces::Node& node, QObject* parent)
    : WalletListModel(node, nullptr, {}, parent) {}
WalletListModel::WalletListModel(interfaces::Node& node, execution::Executor& executor, guithread::Post post, QObject* parent)
    : WalletListModel(node, &executor, std::move(post), parent) {}
WalletListModel::WalletListModel(interfaces::Node& node, execution::Executor* executor, guithread::Post post, QObject* parent)
    : QAbstractListModel(parent), m_post(post ? std::move(post) : guithread::QueuedPost()),
      m_owned_executor(executor ? nullptr : std::make_shared<execution::Executor>(execution::Executor::Config{}))
{
    const QPointer<WalletListModel> guard{this};
    m_reader = std::make_shared<walletlist::Reader>(executor ? *executor : *m_owned_executor,
        [&node] { return node.walletLoader().listWalletDir(); },
        [guard, post = m_post] { post([guard] { if (guard) guard->publishSnapshot(); }); });
    observe(m_reader->readResult());
}
WalletListModel::~WalletListModel()
{
    close();
    if (m_owned_executor) {
        auto join = JoinThreadAfterDrain([executor = std::move(m_owned_executor)] { executor->stopAndJoin(); },
            QCoreApplication::instance(), [] {});
        m_reader->whenClosed(std::move(join));
    }
}
void WalletListModel::close()
{
    if (std::exchange(m_stopping, true)) return;
    m_pending = false;
    m_reader->close();
    observe(m_reader->readResult());
    m_visible.reset();
    Q_EMIT stateChanged();
}
void WalletListModel::whenClosed(std::function<void()> done)
{
    m_reader->whenClosed(std::move(done));
}
void WalletListModel::listWalletDir() { enqueue(walletlist::Input{walletlist::Input::Kind::Directory}); }
void WalletListModel::refresh() { listWalletDir(); }
void WalletListModel::setWalletLoadState(const QString& name, LoadState state, const QString& error)
{
    walletlist::Input input{walletlist::Input::Kind::Load}; input.name = name;
    switch (state) {
    case LoadState::Closed: input.load = walletlist::LoadState::Closed; break;
    case LoadState::Open: input.load = walletlist::LoadState::Open; break;
    case LoadState::Loading: input.load = walletlist::LoadState::Loading; break;
    case LoadState::LoadError: input.load = walletlist::LoadState::LoadError; break;
    }
    input.error = error; enqueue(std::move(input));
}
void WalletListModel::setDisplayUnit(int unit) { walletlist::Input input{walletlist::Input::Kind::Unit}; input.unit = unit; enqueue(std::move(input)); }
void WalletListModel::setWalletInfo(const QString& name, qint64 balance, int keySchemeKind, bool balanceKnown)
{
    walletlist::Input input{walletlist::Input::Kind::Info}; input.name = name; input.balance = balance; input.scheme = keySchemeKind; input.known = balanceKnown; enqueue(std::move(input));
}
void WalletListModel::refreshDisplayNames() { enqueue(walletlist::Input{walletlist::Input::Kind::Names}); }
void WalletListModel::setBackendAvailability(BackendAvailability availability)
{
    if (m_stopping || availability == m_availability) return;
    walletlist::Input input{walletlist::Input::Kind::Availability};
    switch (availability) {
    case BackendAvailability::Uninitialized: input.availability = walletlist::Availability::Uninitialized; break;
    case BackendAvailability::Available: input.availability = walletlist::Availability::Available; break;
    case BackendAvailability::Disabled: input.availability = walletlist::Availability::Disabled; break;
    case BackendAvailability::Unavailable: input.availability = walletlist::Availability::Unavailable; break;
    }
    enqueue(std::move(input));
}
void WalletListModel::setOpenWallet(const QString& walletId, WalletModel* wallet)
{
    if (m_stopping) return;
    const auto existing = m_open_wallets.constFind(walletId);
    if (existing != m_open_wallets.cend() && existing->identity == wallet) return;
    if (existing == m_open_wallets.cend() && !wallet) return;
    if (existing != m_open_wallets.cend()) disconnect(existing->destroyed);
    if (!wallet) m_open_wallets.remove(walletId);
    else {
        const auto destroyed = connect(wallet, &QObject::destroyed, this, [this, walletId, identity = wallet] {
            const auto found = m_open_wallets.constFind(walletId);
            if (found != m_open_wallets.cend() && found->identity == identity) setOpenWallet(walletId, nullptr);
        });
        m_open_wallets.insert(walletId, {wallet, wallet, destroyed});
    }
    walletlist::Input input{walletlist::Input::Kind::OpenWallet}; input.name = walletId; enqueue(std::move(input));
}
void WalletListModel::setOperationId(const QString& walletId, const QString& operationId)
{
    walletlist::Input input{walletlist::Input::Kind::Operation}; input.name = walletId; input.operation = operationId; enqueue(std::move(input));
}
void WalletListModel::enqueue(walletlist::Input input)
{
    if (m_stopping) return;
    m_reader->request(std::move(input));
    observe(m_reader->readResult());
    m_pending = m_phase != ReaderPhase::Failed;
    Q_EMIT stateChanged();
}
void WalletListModel::observe(const walletlist::ReadResult& read_result)
{
    switch (read_result.phase) {
    case walletlist::Phase::Idle: m_phase = ReaderPhase::Idle; break;
    case walletlist::Phase::Scheduled: m_phase = ReaderPhase::Scheduled; break;
    case walletlist::Phase::Reading: m_phase = ReaderPhase::Reading; break;
    case walletlist::Phase::ReadingWithPendingWork: m_phase = ReaderPhase::ReadingWithPendingWork; break;
    case walletlist::Phase::Applying: m_phase = ReaderPhase::Applying; break;
    case walletlist::Phase::Current: m_phase = ReaderPhase::Current; break;
    case walletlist::Phase::Failed: m_phase = ReaderPhase::Failed; break;
    case walletlist::Phase::Stopping: m_phase = ReaderPhase::Stopping; break;
    case walletlist::Phase::Stopped: m_phase = ReaderPhase::Stopped; break;
    }
    switch (read_result.availability) {
    case walletlist::Availability::Uninitialized: m_availability = BackendAvailability::Uninitialized; break;
    case walletlist::Availability::Available: m_availability = BackendAvailability::Available; break;
    case walletlist::Availability::Disabled: m_availability = BackendAvailability::Disabled; break;
    case walletlist::Availability::Unavailable: m_availability = BackendAvailability::Unavailable; break;
    }
    m_error = read_result.error; m_fresh = read_result.fresh; m_revision = read_result.revision;
}
void WalletListModel::publishSnapshot()
{
    const auto update = m_reader->take();
    observe(update.read_result);
    const auto next = update.snapshot;
    if (m_stopping || !next) {
        if (m_stopping || m_phase == ReaderPhase::Failed || m_phase == ReaderPhase::Idle) m_pending = false;
        Q_EMIT stateChanged(); return;
    }
    const QPointer<WalletListModel> guard{this};
    const bool count_changed = rowCount() != int(next->rows.size());
    const bool reset = next->structure_changed || next->base.lock() != m_visible;
    if (reset) {
        beginResetModel(); if (!guard) return;
        if (m_stopping) { endResetModel(); return; }
    }
    m_visible = next;
    m_reader->published(next);
    if (reset) { endResetModel(); if (!guard || m_stopping) return; }
    const bool first = !m_wallet_dir_loaded && next->loaded;
    m_wallet_dir_loaded = next->loaded;
    if (next->directory_epoch != m_directory_epoch || first || count_changed) {
        m_directory_epoch = next->directory_epoch;
        Q_EMIT walletListChanged(rowCount() > 0); if (!guard || m_stopping) return;
    }
    if (first) { Q_EMIT walletDirLoadedChanged(); if (!guard || m_stopping) return; }
    m_notice = reset ? next->notices.size() : 0;
    publishNotices(next->revision);
}
void WalletListModel::publishNotices(quint64 revision)
{
    if (m_stopping || !m_visible || m_visible->revision != revision) return;
    const auto snapshot = m_visible; const QPointer<WalletListModel> guard{this};
    for (int size_limit = 0; size_limit < 32 && m_notice < snapshot->notices.size(); ++size_limit) {
        const auto& [row, fields] = snapshot->notices[m_notice++];
        const auto roles = RolesFor(fields);
        Q_EMIT dataChanged(index(row), index(row), roles);
        if (!guard || m_stopping || m_visible != snapshot) return;
    }
    if (m_notice < snapshot->notices.size()) {
        try { m_post([guard, revision] { if (guard) guard->publishNotices(revision); }); }
        catch (...) { m_error = tr("Wallet list could not be updated. Refresh to retry."); m_pending = false; m_fresh = false; m_phase = ReaderPhase::Failed; Q_EMIT stateChanged(); }
    } else {
        if (revision == m_revision) m_pending = false;
        Q_EMIT stateChanged();
    }
}
int WalletListModel::rowCount(const QModelIndex& parent) const { return parent.isValid() || !m_visible ? 0 : int(m_visible->rows.size()); }
QVariant WalletListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.model() != this || index.row() < 0 || index.row() >= rowCount()) return {};
    const auto& item = m_visible->rows[index.row()];
    switch (role) {
    case Qt::DisplayRole: case DisplayNameRole: return item.display_name;
    case NameRole: case WalletIdRole: return item.name;
    case FormatRole: return item.format;
    case LoadStateRole:
        switch (item.load_state) {
        case walletlist::LoadState::Closed: return static_cast<int>(LoadState::Closed);
        case walletlist::LoadState::Open: return static_cast<int>(LoadState::Open);
        case walletlist::LoadState::Loading: return static_cast<int>(LoadState::Loading);
        case walletlist::LoadState::LoadError: return static_cast<int>(LoadState::LoadError);
        }
        return {};
    case ErrorMessageRole: case RowErrorRole: return item.error;
    case BalanceRole: return item.balance_text;
    case BalanceSatoshiRole: return item.balance;
    case BalanceKnownRole: return item.balance_known;
    case WalletSectionRole: return item.section;
    case KeySchemeKindRole: return item.key_scheme;
    case OperationIdRole: return item.operation;
    case OpenWalletRole: return QVariant::fromValue(m_open_wallets.value(item.name).wallet.data());
    }
    return {};
}
QHash<int, QByteArray> WalletListModel::roleNames() const
{
    return {{NameRole, "name"}, {FormatRole, "format"}, {DisplayNameRole, "displayName"}, {LoadStateRole, "loadState"},
        {ErrorMessageRole, "errorMessage"}, {BalanceRole, "balance"}, {BalanceSatoshiRole, "balanceSatoshi"},
        {BalanceKnownRole, "balanceKnown"}, {KeySchemeKindRole, "keySchemeKind"}, {WalletSectionRole, "walletSection"},
        {WalletIdRole, "walletId"}, {OpenWalletRole, "openWallet"}, {OperationIdRole, "operationId"}, {RowErrorRole, "rowError"}};
}
