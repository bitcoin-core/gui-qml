// Copyright (c) 2024-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/walletlistmodel.h>

#include <interfaces/node.h>
#include <qml/bitcoinunits.h>
#include <qml/guithread.h>
#include <qml/models/sortedlistdiff.h>


#include <algorithm>
#include <utility>

namespace {
QHash<QString, QString> ReadWalletDisplayNames(QSettings& settings)
{
    QHash<QString, QString> aliases;
    settings.beginGroup(QStringLiteral("walletDisplayNames"));
    for (const QString& key : settings.childKeys()) {
        const QString val = settings.value(key).toString().trimmed();
        if (!val.isEmpty()) aliases.insert(key.trimmed(), val);
    }
    settings.endGroup();
    return aliases;
}
} // namespace

WalletListModel::WalletListModel(NodeSession& session, PreferencesStore& preferences, QObject* parent)
    : QAbstractListModel(parent),
      m_session(session),
      m_preferences(preferences),
      m_strand(session.pool()),
      m_alive(std::make_shared<std::atomic<WalletListModel*>>(this)),
      m_list_task(m_strand, execution::SingleFlightPolicy::Coalesce)
{
    refreshDisplayNames();
}

WalletListModel::~WalletListModel()
{
    m_alive->store(nullptr, std::memory_order_release);
    m_list_task.stop();
    m_strand.close();
}

namespace {
QString CanonicalWalletName(QString name)
{
    while (name.size() > 1 && (name.endsWith(QLatin1Char('/')) || name.endsWith(QLatin1Char('\\')))) {
        name.chop(1);
    }
    return name;
}
} // namespace

QString WalletListModel::displayNameFor(const QString& path) const
{
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) return tr("Default wallet");
    const auto it = m_display_names.constFind(trimmed);
    return (it != m_display_names.constEnd() && !it->isEmpty()) ? *it : trimmed;
}

void WalletListModel::refreshDisplayNames()
{
    m_preferences.post([alive = m_alive](QSettings& settings) {
        auto aliases = ReadWalletDisplayNames(settings);
        guithread::PostToGui([alive, aliases = std::move(aliases)]() mutable {
            auto* self = alive->load(std::memory_order_acquire);
            if (!self) return;
            if (self->m_display_names == aliases) return;
            self->m_display_names = std::move(aliases);
            if (!self->m_items.empty()) {
                Q_EMIT self->dataChanged(self->index(0, 0), self->index(self->rowCount() - 1, 0),
                                         {Qt::DisplayRole, DisplayNameRole});
            }
        });
    });
}

void WalletListModel::listWalletDir()
{
    m_list_task.run(
        [node = &m_session.unsafeNodeForStrand()] {
            std::vector<std::pair<QString, QString>> entries;
            for (const auto& [path, format] : node->walletLoader().listWalletDir()) {
                entries.emplace_back(QString::fromStdString(path), QString::fromStdString(format));
            }
            return entries;
        },
        [this](std::vector<std::pair<QString, QString>> entries) {
            QHash<QString, Item> previous_items;
            previous_items.reserve(static_cast<qsizetype>(m_items.size()));
            for (const auto& item : m_items) {
                previous_items.insert(item.name, item);
            }

            std::vector<Item> updated_items;
            updated_items.reserve(entries.size() + static_cast<size_t>(m_open_wallet_names.size()));
            QSet<QString> seen_keys;
            for (const auto& [raw_name, format] : entries) {
                const QString name = CanonicalWalletName(raw_name);
                const QString key = name + QChar(0) + format;
                if (seen_keys.contains(key)) continue;
                seen_keys.insert(key);
                Item item{name, format, true, {}, -1};
                const auto previous = previous_items.constFind(name);
                if (previous != previous_items.constEnd()) {
                    item.balance = previous->balance;
                    item.keySchemeKind = previous->keySchemeKind;
                }
                updated_items.push_back(std::move(item));
            }

            for (const QString& wallet_name : m_open_wallet_names) {
                const bool has_wallet = std::any_of(updated_items.cbegin(), updated_items.cend(), [&](const Item& item) {
                    return item.name == wallet_name;
                });
                if (!has_wallet) {
                    Item item{wallet_name, QString(), false, {}, -1};
                    const auto previous = previous_items.constFind(wallet_name);
                    if (previous != previous_items.constEnd()) {
                        item.balance = previous->balance;
                        item.keySchemeKind = previous->keySchemeKind;
                    }
                    updated_items.push_back(std::move(item));
                }
            }

            sortItems(updated_items);
            applyUpdatedItems(std::move(updated_items));
            const bool wallet_dir_became_loaded{!m_wallet_dir_loaded};
            if (wallet_dir_became_loaded) {
                m_wallet_dir_loaded = true;
            }
            Q_EMIT walletListChanged(rowCount() > 0);
            if (wallet_dir_became_loaded) {
                Q_EMIT walletDirLoadedChanged();
            }
        });
}

void WalletListModel::setWalletLoadState(const QString& raw_name, LoadState state, const QString& error)
{
    const QString name = CanonicalWalletName(raw_name);

    switch (state) {
    case LoadState::Loading: {
        bool changed = false;
        if (m_load_error.has_value()) {
            m_load_error.reset();
            changed = true;
        }
        if (m_loading_wallet != name) {
            m_loading_wallet = name;
            changed = true;
        }
        if (changed) emitTransientStateChanged();
        return;
    }
    case LoadState::LoadError: {
        bool changed = false;
        if (m_loading_wallet.has_value()) {
            m_loading_wallet.reset();
            changed = true;
        }
        if (!m_load_error.has_value() || m_load_error->first != name || m_load_error->second != error) {
            m_load_error = std::make_pair(name, error);
            changed = true;
        }
        if (changed) emitTransientStateChanged();
        return;
    }
    case LoadState::Open:
    case LoadState::Closed:
        break;
    }

    const bool loaded = (state == LoadState::Open);
    const bool was_loaded = m_open_wallet_names.contains(name);
    if (loaded) {
        m_open_wallet_names.insert(name);
    } else {
        m_open_wallet_names.remove(name);
    }

    bool transient_changed = false;
    if (m_loading_wallet.has_value() && *m_loading_wallet == name) {
        m_loading_wallet.reset();
        transient_changed = true;
    }
    if (m_load_error.has_value() && m_load_error->first == name) {
        m_load_error.reset();
        transient_changed = true;
    }

    std::vector<Item> updated_items{m_items};
    if (loaded && m_wallet_dir_loaded && rowForName(name) == -1) {
        updated_items.push_back({name, QString(), false, {}, -1});
    } else if (!loaded) {
        std::erase_if(updated_items, [&](const Item& item) {
            return item.name == name && !item.from_wallet_dir;
        });
    }

    const bool wallet_count_changed{updated_items.size() != m_items.size()};
    sortItems(updated_items);
    if (applyUpdatedItems(std::move(updated_items))) {
        if (wallet_count_changed) {
            Q_EMIT walletListChanged(rowCount() > 0);
        }
        return;
    }

    if (was_loaded != loaded) {
        updateLoadStateForAllRows();
    } else if (transient_changed) {
        emitTransientStateChanged();
    }
}

void WalletListModel::setDisplayUnit(int unit)
{
    if (m_display_unit == unit) return;
    m_display_unit = unit;
    if (!m_items.empty()) {
        Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, 0), {BalanceRole});
    }
}

void WalletListModel::setWalletInfo(const QString& raw_name, qint64 balance, int keySchemeKind)
{
    const QString name = CanonicalWalletName(raw_name);
    for (size_t row = 0; row < m_items.size(); ++row) {
        auto& item = m_items[row];
        if (item.name != name) continue;
        bool changed = false;
        if (item.balance != balance) {
            item.balance = balance;
            changed = true;
        }
        if (item.keySchemeKind != keySchemeKind) {
            item.keySchemeKind = keySchemeKind;
            changed = true;
        }
        if (changed) {
            const QModelIndex idx = index(static_cast<int>(row), 0);
            Q_EMIT dataChanged(idx, idx, {BalanceRole, BalanceSatoshiRole, KeySchemeKindRole});
        }
        return;
    }
}

int WalletListModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_items.size());
}

QVariant WalletListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) return {};

    const auto& item = m_items[static_cast<size_t>(index.row())];
    switch (role) {
    case Qt::DisplayRole:
    case DisplayNameRole:
        return displayNameFor(item.name);
    case NameRole:
        return item.name;
    case FormatRole:
        return item.format;
    case LoadStateRole:
        if (m_load_error.has_value() && m_load_error->first == item.name) return static_cast<int>(LoadState::LoadError);
        if (m_loading_wallet.has_value() && *m_loading_wallet == item.name) return static_cast<int>(LoadState::Loading);
        return m_open_wallet_names.contains(item.name)
            ? static_cast<int>(LoadState::Open)
            : static_cast<int>(LoadState::Closed);
    case ErrorMessageRole:
        return (m_load_error.has_value() && m_load_error->first == item.name) ? m_load_error->second : QString();
    case BalanceRole:
        return item.balance ? QmlBitcoinUnits::formatForDisplay(QmlBitcoinUnits::fromDisplayUnit(m_display_unit), *item.balance) : QString{};
    case BalanceSatoshiRole:
        return item.balance.value_or(0);
    case WalletSectionRole:
        return m_open_wallet_names.contains(item.name) ? QStringLiteral("open") : QStringLiteral("closed");
    case KeySchemeKindRole:
        return item.keySchemeKind;
    default:
        return {};
    }
}

QHash<int, QByteArray> WalletListModel::roleNames() const
{
    QHash<int, QByteArray> roles;
    roles[NameRole] = "name";
    roles[FormatRole] = "format";
    roles[DisplayNameRole] = "displayName";
    roles[LoadStateRole] = "loadState";
    roles[ErrorMessageRole] = "errorMessage";
    roles[BalanceRole] = "balance";
    roles[KeySchemeKindRole] = "keySchemeKind";
    roles[WalletSectionRole] = "walletSection";
    roles[BalanceSatoshiRole] = "balanceSatoshi";
    return roles;
}

bool WalletListModel::itemLess(const Item& a, const Item& b) const
{
    const bool a_open = m_open_wallet_names.contains(a.name);
    const bool b_open = m_open_wallet_names.contains(b.name);
    if (a_open != b_open) return a_open;
    const int ci = a.name.compare(b.name, Qt::CaseInsensitive);
    if (ci != 0) return ci < 0;
    const int cs = a.name.compare(b.name, Qt::CaseSensitive);
    if (cs != 0) return cs < 0;
    return a.format < b.format;
}

void WalletListModel::sortItems(std::vector<Item>& items) const
{
    std::stable_sort(items.begin(), items.end(), [this](const Item& a, const Item& b) {
        return itemLess(a, b);
    });
}

bool WalletListModel::applyUpdatedItems(std::vector<Item> updated_items)
{
    bool order_or_membership_changed = updated_items.size() != m_items.size();
    if (!order_or_membership_changed) {
        for (size_t i = 0; i < m_items.size(); ++i) {
            if (m_items[i].name != updated_items[i].name ||
                m_items[i].format != updated_items[i].format ||
                m_items[i].from_wallet_dir != updated_items[i].from_wallet_dir) {
                order_or_membership_changed = true;
                break;
            }
        }
    }
    if (!order_or_membership_changed) return false;

    struct Hooks {
        WalletListModel* self;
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
        m_items, std::move(updated_items),
        [](const Item& item) -> QString { return item.name + QChar(0) + item.format; },
        [](const Item& a, const Item& b) {
            return a.name == b.name && a.format == b.format && a.from_wallet_dir == b.from_wallet_dir
                && a.balance == b.balance && a.keySchemeKind == b.keySchemeKind;
        },
        Hooks{this});
    updateLoadStateForAllRows();
    return true;
}

void WalletListModel::updateLoadStateForAllRows()
{
    if (!m_items.empty()) {
        Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, 0),
                           {LoadStateRole, ErrorMessageRole, WalletSectionRole});
    }
}

void WalletListModel::emitTransientStateChanged()
{
    if (!m_items.empty()) {
        Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, 0),
                           {LoadStateRole, ErrorMessageRole});
    }
}

int WalletListModel::rowForName(const QString& name) const
{
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (m_items[i].name == name) return static_cast<int>(i);
    }
    return -1;
}
