// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_WALLETLOADING_H
#define BITCOIN_QML_WALLETLOADING_H

#include <qml/walletopening.h>
#include <QPointer>
#include <QString>

#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class WalletModel;
namespace interfaces { class Wallet; }

namespace walletloading {
// Claim the wallet only after the manager accepts a new opening.
using TakeWallet = std::function<walletopening::Source(std::unique_ptr<interfaces::Handler>&)>;

/** Owns a load notification until the manager accepts it. */
class ObservedLoad final {
public:
    struct Info {
        std::string name;
        bool external{false}, watch_only{false};
    };
    struct Status {
        const std::shared_ptr<std::atomic<uint64_t>> unloaded;
        explicit Status(std::shared_ptr<std::atomic<uint64_t>> flag) : unloaded(std::move(flag)) {}
        std::optional<Info> publishedInfo() const;
    private:
        friend class ObservedLoad;
        mutable std::mutex mutex;
        std::optional<Info> info;
        bool claimed{false};
    };

    ObservedLoad(std::unique_ptr<interfaces::Wallet> wallet, std::unique_ptr<interfaces::Handler> handler,
                 std::shared_ptr<std::atomic<uint64_t>> unloaded, bool read_keys);
    ~ObservedLoad();
    std::shared_ptr<const Status> status() const { return m_status; }
    Info describe(const std::function<std::string(interfaces::Wallet&)>& read_name);
    std::unique_ptr<interfaces::Wallet> take(std::unique_ptr<interfaces::Handler>& handler);

private:
    std::unique_ptr<interfaces::Wallet> m_wallet;
    std::unique_ptr<interfaces::Handler> m_handler;
    const std::shared_ptr<Status> m_status;
    const bool m_read_keys;
    std::mutex m_describe_mutex;
};
// An exact Native backend release result, independent of retained text details.
class Release final {
public:
    void whenReleased(std::function<void()> callback);
    void release();
private:
    std::mutex m_mutex;
    bool m_released{false};
    std::list<std::function<void()>> m_notifications;
};
class LoadWatcher final {
public:
    explicit LoadWatcher(std::shared_ptr<walletopening::NativeEventClock> clock) : m_clock(std::move(clock)) { m_entries.reserve(64); }
    bool capture(const std::shared_ptr<ObservedLoad>& wallet, uint64_t sequence);
    struct Observed {
        std::shared_ptr<ObservedLoad> wallet;
        walletopening::NativeEvents events;
        ObservedLoad::Info info;
    };
    Observed find(const QString& id, const std::function<QString(interfaces::Wallet&)>& read_name) const;
    walletopening::NativeEvents resolve(const QString& id, const std::function<QString(interfaces::Wallet&)>& read_name) const;
    void fail() { m_failed = true; }
    bool failed() const { return m_failed.load(); }
private:
    struct Entry { std::weak_ptr<ObservedLoad> wallet; std::shared_ptr<const ObservedLoad::Status> status; uint64_t sequence; };
    const std::shared_ptr<walletopening::NativeEventClock> m_clock;
    mutable std::mutex m_mutex;
    std::vector<Entry> m_entries;
    std::atomic_bool m_failed{false};
};
struct WalletListReservation {
    explicit WalletListReservation(std::shared_ptr<Release> release, std::shared_ptr<LoadWatcher> observed) : backend_release(std::move(release)), load_watcher(std::move(observed)) {}
    virtual ~WalletListReservation() = default;
    const std::shared_ptr<Release> backend_release;
    const std::shared_ptr<LoadWatcher> load_watcher;
};
enum class Availability { Available, Closed, Unavailable };
struct Result {
    QPointer<WalletModel> wallet;
    Availability availability{Availability::Unavailable};
    QString error;
};
// GUI-only bounded update callback. Neither the Core effect nor its Domain
// owner includes or calls a concrete controller/manager or touches a QObject.
class WalletListUpdater {
public:
    virtual ~WalletListUpdater() = default;
    virtual std::shared_ptr<WalletListReservation> reserveCreation() = 0;
    virtual Result publishCreation(const std::shared_ptr<WalletListReservation>& reservation,
        TakeWallet take, const QString& wallet_id, walletopening::NativeEvents load_watcher) = 0;
    virtual Result publishWithLifetime(const std::shared_ptr<WalletListReservation>& reservation,
        TakeWallet take, const QString& id, walletopening::NativeEvents load_watcher, std::shared_ptr<Release>) { return publishCreation(reservation, std::move(take), id, std::move(load_watcher)); }
    virtual void finishCreation(const std::shared_ptr<WalletListReservation>& reservation) = 0;
    virtual bool containsExact(WalletModel* wallet) const = 0;
};
} // namespace walletloading
#endif // BITCOIN_QML_WALLETLOADING_H
