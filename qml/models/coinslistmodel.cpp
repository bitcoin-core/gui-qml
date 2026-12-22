// Copyright (c) 2025-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/models/coinslistmodel.h>
#include <qml/bitcoinamount.h>
#include <qml/guithread.h>
#include <qml/models/sortedlistdiff.h>
#include <qml/models/walletqmlmodel.h>
#include <interfaces/wallet.h>
#include <key_io.h>
#include <script/solver.h>
#include <algorithm>
#include <QLocale>
#include <QPointer>

CoinsListModel::CoinsListModel(WalletQmlModel* parent)
    : QAbstractListModel(parent)
    , m_wallet_model(parent)
    , m_session(parent ? parent->walletSession() : nullptr)
{
    if (m_session) {
        m_update_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(), execution::SingleFlightPolicy::Coalesce);
    }
    if (parent) {
        connect(parent, &WalletQmlModel::transactionChanged, this, &CoinsListModel::update);
        connect(parent, &WalletQmlModel::addressListChanged, this, &CoinsListModel::update);
        connect(parent, &WalletQmlModel::balanceChanged, this, &CoinsListModel::update);
    }
    update();
}

CoinsListModel::~CoinsListModel()
{
    stop();
}

void CoinsListModel::stop()
{
    m_stopped = true;
    if (m_update_task) m_update_task->stop();
}

QString CoinsListModel::Coin::id() const
{
    return QString::fromStdString(outpoint.hash.GetHex()) + ":" + QString::number(outpoint.n);
}
int CoinsListModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : static_cast<int>(m_visible.size()); }
QString CoinsListModel::groupTitle(const Coin& coin) const
{
    if (m_group == "address") return coin.address;
    return QLocale().toString(coin.date, m_group == "month" ? "MMMM yyyy" : "MMM d, yyyy");
}
QVariant CoinsListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) return {};
    const auto& coin = m_visible[index.row()];
    switch (role) {
    case AddressRole: return coin.address;
    case AmountRole: return BitcoinAmount::satsToBtcString(coin.amount);
    case AmountSatoshiRole: return static_cast<qint64>(coin.amount);
    case DateTimeRole: return coin.date;
    case LabelRole: return coin.note;
    case LockedRole: return coin.locked;
    case SelectedRole: return m_wallet_model && m_wallet_model->isSelectedCoin(coin.outpoint);
    case CoinIdRole: return coin.id();
    case GroupRole: return groupTitle(coin);
    case GroupFirstRole:
        return index.row() == 0 || groupTitle(m_visible[index.row() - 1]) != groupTitle(coin);
    case GroupLastRole:
        return index.row() == rowCount() - 1 || groupTitle(m_visible[index.row() + 1]) != groupTitle(coin);
    default: return {};
    }
}
QHash<int, QByteArray> CoinsListModel::roleNames() const
{
    return {{AddressRole,"address"}, {AmountRole,"amount"}, {DateTimeRole,"date"},
            {LabelRole,"label"}, {LockedRole,"locked"}, {SelectedRole,"selected"},
            {AmountSatoshiRole,"amountSatoshi"}, {CoinIdRole,"coinId"}, {GroupRole,"groupTitle"},
            {GroupFirstRole,"groupFirst"}, {GroupLastRole,"groupLast"}};
}
void CoinsListModel::update()
{
    if (m_stopped || !m_session || !m_update_task) return;
    auto session = m_session;
    m_update_task->run([session]() -> std::vector<Coin> {
        std::vector<Coin> coins;
        auto* wallet = session->unsafeWalletForCoreStrand();
        if (!wallet) return coins;
        for (const auto& [ancestor, outputs] : wallet->listCoins()) {
            for (const auto& [outpoint, output] : outputs) {
                if (output.is_spent) continue;
                // listCoins groups change under its ancestor. Show the actual output address.
                CTxDestination destination;
                if (!ExtractDestination(output.txout.scriptPubKey, destination)) destination = ancestor;
                const auto address = QString::fromStdString(EncodeDestination(destination));
                std::string label;
                wallet->getAddress(destination, &label, nullptr);
                coins.push_back({outpoint, address, QString::fromStdString(label), output.txout.nValue,
                                 QDateTime::fromSecsSinceEpoch(output.time), wallet->isLockedCoin(outpoint)});
            }
        }
        return coins;
    }, [this](std::vector<Coin> coins) {
        if (m_stopped) return;
        // Remove spent inputs without changing surviving manual selections. Locked
        // coins remain valid when the user explicitly selects them.
        if (m_wallet_model && (!coins.empty() || !m_coins.empty())) {
            for (const auto& selected : m_wallet_model->listSelectedCoins()) {
                if (std::none_of(coins.begin(), coins.end(), [&](const auto& coin) { return coin.outpoint == selected; }))
                    m_wallet_model->unselectCoin(selected);
            }
        }
        m_coins = std::move(coins);
        rebuildView();
        Q_EMIT coinCountChanged();
        Q_EMIT lockedCoinsCountChanged();
        Q_EMIT selectedCoinsCountChanged();
    });
}
void CoinsListModel::rebuildView()
{
    std::vector<Coin> next;
    next.reserve(m_coins.size());
    for (const auto& coin : m_coins) {
        if (!m_search.isEmpty() &&
            !coin.note.contains(m_search, Qt::CaseInsensitive) &&
            !coin.address.contains(m_search, Qt::CaseInsensitive) &&
            !coin.id().contains(m_search, Qt::CaseInsensitive)) continue;
        if (m_filter == "locked" && !coin.locked) continue;
        if (m_filter == "spendable" && coin.locked) continue;
        if (m_min_amount >= 0 && coin.amount < m_min_amount) continue;
        if (m_max_amount >= 0 && coin.amount > m_max_amount) continue;
        next.push_back(coin);
    }
    std::sort(next.begin(), next.end(), [&](const Coin& x, const Coin& y) {
        if (m_group == "address" && x.address != y.address) return x.address < y.address;
        if (m_group == "month" || m_group == "date") {
            const auto format = m_group == "month" ? "yyyyMM" : "yyyyMMdd";
            const auto xm = x.date.toString(format), ym = y.date.toString(format);
            if (xm != ym) return m_descending ? xm > ym : xm < ym;
        }
        int cmp = 0;
        if (m_sort == "amount") cmp = x.amount < y.amount ? -1 : x.amount > y.amount ? 1 : 0;
        else if (m_sort == "label") cmp = QString::localeAwareCompare(x.note.toCaseFolded(), y.note.toCaseFolded());
        else cmp = x.date < y.date ? -1 : x.date > y.date ? 1 : 0;
        return cmp == 0 ? x.outpoint < y.outpoint : m_descending ? cmp > 0 : cmp < 0;
    });

    struct Hooks {
        CoinsListModel* self;
        bool exists() const { return true; }
        bool alive() const { return true; }
        void beginInsert(int first, int last) { self->beginInsertRows({}, first, last); }
        void endInsert() { self->endInsertRows(); }
        void beginRemove(int first, int last) { self->beginRemoveRows({}, first, last); }
        void endRemove() { self->endRemoveRows(); }
        void emitChanged(int first, int last)
        {
            Q_EMIT self->dataChanged(self->index(first, 0), self->index(last, 0));
        }
        bool reorder(const std::function<void()>& apply, const std::vector<int>& old_to_new)
        {
            Q_EMIT self->layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
            const auto persistent = self->persistentIndexList();
            QModelIndexList updated;
            updated.reserve(persistent.size());
            for (const auto& idx : persistent) {
                const int old_row = idx.row();
                const int new_row = (old_row >= 0 && static_cast<size_t>(old_row) < old_to_new.size())
                    ? old_to_new[static_cast<size_t>(old_row)]
                    : -1;
                updated.push_back(new_row >= 0 ? self->index(new_row, idx.column()) : QModelIndex{});
            }
            apply();
            self->changePersistentIndexList(persistent, updated);
            Q_EMIT self->layoutChanged({}, QAbstractItemModel::VerticalSortHint);
            return true;
        }
    };

    listdiff::ApplyKeyed(
        m_visible, std::move(next),
        [](const Coin& coin) -> QString { return coin.id(); },
        [](const Coin& a, const Coin& b) { return a == b; },
        Hooks{this});
    if (!m_visible.empty()) {
        Q_EMIT dataChanged(index(0), index(rowCount() - 1), {GroupRole, GroupFirstRole, GroupLastRole});
    }
    Q_EMIT viewChanged();
}
void CoinsListModel::setSearchText(const QString& v) { if (m_search != v) { m_search = v; rebuildView(); } }
void CoinsListModel::setSortBy(const QString& v) { if ((v == "date" || v == "amount" || v == "label") && m_sort != v) { m_sort = v; rebuildView(); } }
void CoinsListModel::setSortDescending(bool v) { if (m_descending != v) { m_descending = v; rebuildView(); } }
void CoinsListModel::setFilter(const QString& v) { if ((v == "all" || v == "spendable" || v == "locked") && m_filter != v) { m_filter = v; rebuildView(); } }
void CoinsListModel::setGroupBy(const QString& v) { if ((v == "date" || v == "month" || v == "address") && m_group != v) { m_group = v; rebuildView(); } }
void CoinsListModel::setMinAmount(qint64 v) { v = v < 0 ? -1 : v; if (m_min_amount != v) { m_min_amount = v; rebuildView(); } }
void CoinsListModel::setMaxAmount(qint64 v) { v = v < 0 ? -1 : v; if (m_max_amount != v) { m_max_amount = v; rebuildView(); } }
void CoinsListModel::toggleCoinSelection(int row)
{
    if (!m_wallet_model || row < 0 || row >= rowCount()) return;
    const auto& coin = m_visible[row];
    toggleCoinSelectionById(coin.id());
}

bool CoinsListModel::toggleCoinSelectionById(const QString& coin_id)
{
    if (!m_wallet_model) return false;
    const auto coin = std::find_if(m_coins.begin(), m_coins.end(), [&coin_id](const Coin& candidate) {
        return candidate.id() == coin_id;
    });
    if (coin == m_coins.end()) return false;
    if (m_wallet_model->isSelectedCoin(coin->outpoint)) m_wallet_model->unselectCoin(coin->outpoint);
    else m_wallet_model->selectCoin(coin->outpoint);
    refreshSelection();
    return true;
}
void CoinsListModel::refreshSelection()
{
    if (rowCount()) Q_EMIT dataChanged(index(0), index(rowCount() - 1), {SelectedRole});
    Q_EMIT selectedCoinsCountChanged();
}
void CoinsListModel::beginSelection()
{
    if (!m_wallet_model || m_previous_selection) return;
    update();
    m_previous_selection = m_wallet_model->listSelectedCoins();
}
void CoinsListModel::applySelection() { m_previous_selection.reset(); }
void CoinsListModel::cancelSelection()
{
    if (!m_wallet_model || !m_previous_selection) return;
    const auto previous = *m_previous_selection;
    m_previous_selection.reset();
    std::vector<COutPoint> restored;
    for (const auto& outpoint : previous) {
        if (std::any_of(m_coins.begin(), m_coins.end(), [&](const auto& c) { return c.outpoint == outpoint; }))
            restored.push_back(outpoint);
    }
    m_wallet_model->setSelectedCoins(restored);
}
bool CoinsListModel::setCoinsLocked(const QStringList& ids, bool locked)
{
    if (m_stopped || !m_wallet_model || !m_session) return false;
    std::vector<COutPoint> targets;
    for (const auto& coin : m_coins) {
        if (!ids.contains(coin.id()) || coin.locked == locked) continue;
        targets.push_back(coin.outpoint);
    }
    if (targets.empty()) return true;

    const QPointer<CoinsListModel> guard{this};
    const QPointer<WalletQmlModel> wallet_guard{m_wallet_model};
    return m_session->postCore([targets = std::move(targets), locked, guard, wallet_guard](interfaces::Wallet& wallet) {
        std::vector<COutPoint> changed_outpoints;
        for (const auto& outpoint : targets) {
            const bool changed = locked ? wallet.lockCoin(outpoint, /*write_to_db=*/true) : wallet.unlockCoin(outpoint);
            if (changed) changed_outpoints.push_back(outpoint);
        }
        guithread::PostToGui([guard, wallet_guard, changed_outpoints = std::move(changed_outpoints), locked] {
            if (!guard || guard->m_stopped) return;
            for (const auto& outpoint : changed_outpoints) {
                for (auto& coin : guard->m_coins) {
                    if (coin.outpoint == outpoint) coin.locked = locked;
                }
                if (locked && wallet_guard) wallet_guard->unselectCoin(outpoint);
            }
            guard->rebuildView();
            Q_EMIT guard->coinCountChanged();
            Q_EMIT guard->lockedCoinsCountChanged();
            Q_EMIT guard->selectedCoinsCountChanged();
            guard->update();
            if (wallet_guard) wallet_guard->scheduleFeeEstimates();
        });
    });
}
int CoinsListModel::lockedCoinsCount() const { return std::count_if(m_coins.begin(), m_coins.end(), [](const auto& c) { return c.locked; }); }
int CoinsListModel::selectedCoinsCount() const { return m_wallet_model ? static_cast<int>(m_wallet_model->listSelectedCoins().size()) : 0; }
qint64 CoinsListModel::totalSelectedSatoshi() const
{
    qint64 total = 0;
    if (m_wallet_model) for (const auto& c : m_coins) if (m_wallet_model->isSelectedCoin(c.outpoint)) total += c.amount;
    return total;
}
qint64 CoinsListModel::totalSatoshi() const { qint64 total = 0; for (const auto& c : m_coins) total += c.amount; return total; }
qint64 CoinsListModel::lockedSatoshi() const { qint64 total = 0; for (const auto& c : m_coins) if (c.locked) total += c.amount; return total; }
qint64 CoinsListModel::availableMinAmount() const
{
    if (m_coins.empty()) return 0;
    return std::min_element(m_coins.begin(), m_coins.end(), [](const auto& a, const auto& b) { return a.amount < b.amount; })->amount;
}
qint64 CoinsListModel::availableMaxAmount() const
{
    if (m_coins.empty()) return 0;
    return std::max_element(m_coins.begin(), m_coins.end(), [](const auto& a, const auto& b) { return a.amount < b.amount; })->amount;
}
QString CoinsListModel::totalSelected() const { return BitcoinAmount::satsToBtcString(totalSelectedSatoshi()); }
QString CoinsListModel::changeAmount() const { return BitcoinAmount::satsToBtcString(std::abs(totalSelectedSatoshi() - (m_wallet_model ? m_wallet_model->sendTotalSatoshi() : 0))); }
bool CoinsListModel::overRequiredAmount() const { return m_wallet_model && totalSelectedSatoshi() >= m_wallet_model->sendTotalSatoshi(); }
