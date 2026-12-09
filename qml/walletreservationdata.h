// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_WALLETRESERVATIONDATA_H
#define BITCOIN_QML_WALLETRESERVATIONDATA_H

#include <qml/walletopeningstate.h>

#include <addresstype.h>
#include <consensus/amount.h>

#include <QString>

#include <functional>
#include <atomic>
#include <memory>
#include <optional>

namespace interfaces { class Wallet; }
namespace walletrequests {
struct Draft {
    QString address, label, message, note, address_type;
    CAmount amount{0};
};
struct AddressRequest {
    const walletopening::Opening opening;
    const uint64_t reservation_id, view, view_revision;
    const Draft draft;
    const bool next, explicit_type, create, select;
    const bool remember_type{false};
    // Bounded revocation incoming. Store still owns generation/bind decisions
    // and the actual outcome of a write accepted before revocation.
    const std::shared_ptr<std::atomic_bool> revoked{std::make_shared<std::atomic_bool>(false)};
};
inline void RevokeAddressRequest(const std::shared_ptr<const AddressRequest>& intent)
{
    if (intent) intent->revoked->store(true);
}
struct ReservedAddress {
    CTxDestination destination;
    QString address, address_type, label;
    bool persisted{false};
};
struct StoredAddress {
    QString address;
    bool disposed{false}, ok{true};
};
struct ReservationStorage {
    std::function<StoredAddress(interfaces::Wallet&, const QString&)> read;
    std::function<bool(interfaces::Wallet&, const QString&)> write;
    std::function<bool(interfaces::Wallet&, const QString&)> dispose;
    std::function<bool(interfaces::Wallet&, const QString&)> clear;
};
ReservationStorage SettingsReservationStorage(std::optional<QString> canonical_identity = {});
} // namespace walletrequests

#endif // BITCOIN_QML_WALLETRESERVATIONDATA_H
