// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/addresslistmodel.h>

#include <addresstype.h>
#include <interfaces/wallet.h>
#include <key_io.h>
#include <qml/bitcoinunits.h>
#include <qml/guithread.h>
#include <qml/models/bitcoinaddress.h>
#include <qml/models/sortedlistdiff.h>
#include <qml/models/walletqmlmodel.h>
#include <script/solver.h>
#include <wallet/types.h>

#include <QPointer>
#include <QVariantMap>

#include <map>
#include <set>

using wallet::AddressPurpose;

namespace {
QString CategoryName(AddressListModel::Category category)
{
    switch (category) {
    case AddressListModel::SingleUse: return QStringLiteral("single-use");
    case AddressListModel::Change: return QStringLiteral("change");
    }
    return {};
}

QString ScriptTypeName(const CTxDestination& destination)
{
    if (std::get_if<PKHash>(&destination)) return QStringLiteral("P2PKH");
    if (std::get_if<ScriptHash>(&destination)) return QStringLiteral("P2SH");
    if (std::get_if<WitnessV0KeyHash>(&destination)) return QStringLiteral("P2WPKH");
    if (std::get_if<WitnessV0ScriptHash>(&destination)) return QStringLiteral("P2WSH");
    if (std::get_if<WitnessV1Taproot>(&destination)) return QStringLiteral("P2TR");
    if (std::get_if<PayToAnchor>(&destination)) return QStringLiteral("P2A");
    if (std::get_if<WitnessUnknown>(&destination)) return QStringLiteral("Witness");
    if (std::get_if<PubKeyDestination>(&destination)) return QStringLiteral("P2PK");
    return {};
}

QString DisplayAmount(CAmount amount, int display_unit)
{
    const QmlBitcoinUnits::Unit unit{QmlBitcoinUnits::fromDisplayUnit(display_unit)};
    QString value{QmlBitcoinUnits::format(unit, amount)};
    if (value.contains(QLatin1Char('.'))) {
        while (value.endsWith(QLatin1Char('0'))) value.chop(1);
        if (value.endsWith(QLatin1Char('.'))) value.chop(1);
    }

    const QString label{QmlBitcoinUnits::displayLabel(unit, amount)};
    if (unit == QmlBitcoinUnits::Unit::BTC) {
        return label + QStringLiteral(" ") + value;
    }
    return value + QStringLiteral(" ") + label;
}
} // namespace

AddressListModel::AddressListModel(WalletQmlModel* parent)
    : QAbstractListModel(parent)
    , m_wallet_model(parent)
    , m_session(parent ? parent->walletSession() : nullptr)
{
    if (m_session) {
        m_refresh_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(), execution::SingleFlightPolicy::Coalesce);
    }
    if (m_wallet_model) {
        connect(m_wallet_model, &WalletQmlModel::addressListChanged, this, &AddressListModel::refresh);
        connect(m_wallet_model, &WalletQmlModel::balanceChanged, this, &AddressListModel::refresh);
    }
    refresh();
}

AddressListModel::~AddressListModel()
{
    stop();
}

void AddressListModel::stop()
{
    m_stopped = true;
    if (m_refresh_task) m_refresh_task->stop();
}

int AddressListModel::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid()) return 0;
    return static_cast<int>(m_entries.size());
}

int AddressListModel::count() const
{
    return static_cast<int>(m_entries.size());
}

QVariant AddressListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(m_entries.size())) {
        return {};
    }

    const AddressEntry& entry{m_entries.at(index.row())};
    switch (role) {
    case AddressRole:
        return entry.address;
    case FormattedAddressRole:
        return BitcoinAddress::formattedAddress(entry.address);
    case EllipsesAddressRole:
        return BitcoinAddress::ellipsesAddress(entry.address);
    case LabelRole:
        return entry.label;
    case CategoryRole:
        return CategoryName(entry.category);
    case UsedRole:
        return entry.used;
    case CurrentBalanceRole:
        return QmlBitcoinUnits::format(QmlBitcoinUnits::fromDisplayUnit(m_display_unit), entry.current_balance);
    case DisplayAmountRole:
        return DisplayAmount(entry.current_balance, m_display_unit);
    case HasAmountRole:
        return entry.current_balance != 0;
    case ScriptTypeRole:
        return entry.script_type;
    case CanEditLabelRole:
        return entry.can_edit_label;
    case CanCreatePaymentRequestRole:
        return entry.can_create_payment_request;
    }
    return {};
}

QHash<int, QByteArray> AddressListModel::roleNames() const
{
    QHash<int, QByteArray> roles;
    roles[AddressRole] = "address";
    roles[FormattedAddressRole] = "formattedAddress";
    roles[EllipsesAddressRole] = "ellipsesAddress";
    roles[LabelRole] = "label";
    roles[CategoryRole] = "category";
    roles[UsedRole] = "isUsed";
    roles[CurrentBalanceRole] = "currentBalance";
    roles[DisplayAmountRole] = "displayAmount";
    roles[HasAmountRole] = "hasAmount";
    roles[ScriptTypeRole] = "scriptType";
    roles[CanEditLabelRole] = "canEditLabel";
    roles[CanCreatePaymentRequestRole] = "canCreatePaymentRequest";
    return roles;
}

AddressListModel::Category AddressListModel::category() const
{
    return m_category;
}

void AddressListModel::setCategory(Category category)
{
    if (m_category == category) return;
    m_category = category;
    Q_EMIT categoryChanged();
    rebuildVisible();
}

QVariantList AddressListModel::categoryOptions() const
{
    return {
        QVariantMap{{QStringLiteral("value"), static_cast<int>(SingleUse)}, {QStringLiteral("text"), tr("Receive")}},
        QVariantMap{{QStringLiteral("value"), static_cast<int>(Change)}, {QStringLiteral("text"), tr("Change")}},
    };
}

bool AddressListModel::showUsed() const
{
    return m_show_used;
}

void AddressListModel::setShowUsed(bool show_used)
{
    if (m_show_used == show_used) return;
    m_show_used = show_used;
    Q_EMIT showUsedChanged();
    rebuildVisible();
}

void AddressListModel::refresh()
{
    if (m_stopped || !m_session || !m_refresh_task) return;
    auto session = m_session;
    m_refresh_task->run([session]() -> Snapshot {
        if (auto* wallet = session->unsafeWalletForCoreStrand()) {
            return CollectSnapshot(*wallet);
        }
        return {};
    }, [this](Snapshot snapshot) {
        if (m_stopped) return;
        m_all_receive = std::move(snapshot.receive_entries);
        m_all_change = std::move(snapshot.change_entries);
        rebuildVisible();
    });
}

void AddressListModel::setDisplayUnit(int unit)
{
    if (unit == m_display_unit) return;
    m_display_unit = unit;
    if (!m_entries.empty()) {
        Q_EMIT dataChanged(index(0), index(rowCount() - 1), {CurrentBalanceRole, DisplayAmountRole});
    }
}

bool AddressListModel::setAddressLabel(const QString& address, const QString& label)
{
    if (m_stopped || !m_wallet_model || !m_session || address.isEmpty()) return false;
    const CTxDestination dest = DecodeDestination(address.toStdString());
    if (!IsValidDestination(dest)) return false;

    const QPointer<AddressListModel> guard{this};
    const QPointer<WalletQmlModel> wallet_guard{m_wallet_model};
    return m_session->postCore([dest, address, label, guard, wallet_guard](interfaces::Wallet& wallet) {
        wallet::AddressPurpose purpose{wallet::AddressPurpose::RECEIVE};
        wallet.getAddress(dest, nullptr, &purpose);
        if (!wallet.setAddressBook(dest, label.toStdString(), purpose)) return;
        guithread::PostToGui([guard, wallet_guard, address, label] {
            if (wallet_guard) wallet_guard->syncPaymentRequestNoteToAddress(address, label);
            if (!guard || guard->m_stopped) return;
            for (auto& entry : guard->m_all_receive) {
                if (entry.address == address) entry.label = label;
            }
            guard->rebuildVisible();
            guard->refresh();
        });
    });
}

QString AddressListModel::addressAt(int row) const
{
    if (row < 0 || row >= static_cast<int>(m_entries.size())) return {};
    return m_entries.at(row).address;
}

void AddressListModel::rebuildVisible()
{
    std::vector<AddressEntry> next;
    if (m_category == Change) {
        next = m_all_change;
    } else {
        next.reserve(m_all_receive.size());
        for (const auto& entry : m_all_receive) {
            if (entry.used && !m_show_used) continue;
            next.push_back(entry);
        }
    }

    const int previous_count = static_cast<int>(m_entries.size());
    struct Hooks {
        AddressListModel* self;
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
        m_entries, std::move(next),
        [](const AddressEntry& entry) -> const QString& { return entry.address; },
        [](const AddressEntry& a, const AddressEntry& b) { return a == b; },
        Hooks{this});
    if (previous_count != static_cast<int>(m_entries.size())) {
        Q_EMIT countChanged();
    }
}

AddressListModel::Snapshot AddressListModel::CollectSnapshot(interfaces::Wallet& wallet)
{
    Snapshot snapshot;
    const auto all_addresses = wallet.getAddresses();
    const auto all_txs = wallet.getWalletTxs();
    const auto all_coins = wallet.listCoins();

    std::map<QString, CAmount> balances;
    for (const auto& [ancestor, outputs] : all_coins) {
        Q_UNUSED(ancestor);
        for (const auto& [outpoint, tx_out] : outputs) {
            Q_UNUSED(outpoint);
            CTxDestination destination;
            if (!ExtractDestination(tx_out.txout.scriptPubKey, destination)) continue;
            const QString address{QString::fromStdString(EncodeDestination(destination))};
            if (!address.isEmpty()) balances[address] += tx_out.txout.nValue;
        }
    }

    std::set<QString> receive_address_set;
    for (const auto& wallet_address : all_addresses) {
        if (wallet_address.purpose != AddressPurpose::RECEIVE || !wallet_address.is_mine) continue;
        const QString address{QString::fromStdString(EncodeDestination(wallet_address.dest))};
        if (!address.isEmpty()) receive_address_set.insert(address);
    }

    std::set<QString> used_addresses;
    std::set<COutPoint> change_outpoints;
    for (const auto& wallet_tx : all_txs) {
        for (size_t i{0}; i < wallet_tx.txout_address.size(); ++i) {
            if (i >= wallet_tx.txout_address_is_mine.size() || !wallet_tx.txout_address_is_mine[i]) continue;
            if (i < wallet_tx.txout_is_change.size() && wallet_tx.txout_is_change[i]) continue;
            const QString address{QString::fromStdString(EncodeDestination(wallet_tx.txout_address[i]))};
            if (!address.isEmpty() && receive_address_set.count(address) > 0) {
                used_addresses.insert(address);
            }
        }
        if (wallet_tx.tx) {
            const Txid txid{wallet_tx.tx->GetHash()};
            for (size_t i{0}; i < wallet_tx.txout_is_change.size(); ++i) {
                if (wallet_tx.txout_is_change[i]) {
                    change_outpoints.insert(COutPoint{txid, static_cast<uint32_t>(i)});
                }
            }
        }
    }

    std::set<QString> change_addresses;
    for (const auto& [ancestor, outputs] : all_coins) {
        Q_UNUSED(ancestor);
        for (const auto& [outpoint, tx_out] : outputs) {
            if (tx_out.txout.nValue <= 0 || change_outpoints.count(outpoint) == 0) continue;
            CTxDestination destination;
            if (!ExtractDestination(tx_out.txout.scriptPubKey, destination)) continue;
            const QString address{QString::fromStdString(EncodeDestination(destination))};
            if (!address.isEmpty()) change_addresses.insert(address);
        }
    }

    snapshot.change_entries.reserve(change_addresses.size());
    for (const QString& address : change_addresses) {
        const CTxDestination dest = DecodeDestination(address.toStdString());
        std::string label;
        wallet.getAddress(dest, &label, nullptr);
        AddressEntry entry;
        entry.address = address;
        entry.label = QString::fromStdString(label);
        entry.category = Change;
        entry.used = used_addresses.count(address) > 0;
        entry.script_type = ScriptTypeName(dest);
        const auto balance_it{balances.find(address)};
        entry.current_balance = balance_it == balances.end() ? 0 : balance_it->second;
        entry.can_edit_label = false;
        entry.can_create_payment_request = false;
        snapshot.change_entries.push_back(std::move(entry));
    }

    for (const auto& wallet_address : all_addresses) {
        if (wallet_address.purpose != AddressPurpose::RECEIVE || !wallet_address.is_mine) continue;
        const QString address{QString::fromStdString(EncodeDestination(wallet_address.dest))};
        if (address.isEmpty()) continue;

        const bool used{used_addresses.count(address) > 0};
        AddressEntry entry;
        entry.address = address;
        entry.label = QString::fromStdString(wallet_address.name);
        entry.category = SingleUse;
        entry.used = used;
        entry.script_type = ScriptTypeName(wallet_address.dest);
        const auto balance_it{balances.find(address)};
        entry.current_balance = balance_it == balances.end() ? 0 : balance_it->second;
        entry.can_edit_label = true;
        entry.can_create_payment_request = !used;
        snapshot.receive_entries.push_back(std::move(entry));
    }

    return snapshot;
}
