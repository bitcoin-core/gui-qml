// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_WALLETSESSION_H
#define BITCOIN_QML_WALLETSESSION_H

#include <qml/executor.h>
#include <qml/guithread.h>
#include <qml/strand.h>

#include <QString>

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

namespace interfaces {
class Handler;
class Wallet;
} // namespace interfaces

class NodeSession;
class PreferencesStore;

// Sole owner and single-writer gateway for one open interfaces::Wallet.
// All Core wallet access is serialized FIFO on m_core_strand; file I/O (backup,
// CSV export, PSBT read/write) runs on m_io_strand. Registered handlers are
// disconnected and m_wallet is destroyed directly on m_core_strand during
// close() (optionally calling wallet->remove() when unloading from Core).
class WalletSession final : public std::enable_shared_from_this<WalletSession>
{
public:
    static std::shared_ptr<WalletSession> Create(
        execution::Executor& pool,
        std::unique_ptr<interfaces::Wallet> wallet,
        NodeSession* node_session = nullptr,
        PreferencesStore* preferences = nullptr);

    ~WalletSession();

    WalletSession(const WalletSession&) = delete;
    WalletSession& operator=(const WalletSession&) = delete;

    // Schedule read or mutation work on the single-writer core strand.
    bool postCore(std::function<void(interfaces::Wallet&)> work);

    // Schedule non-Core disk/file work on the wallet's I/O strand.
    bool postIo(std::function<void()> work);

    // Register a Core wallet notification handler on the core strand.
    // Automatically disconnected on the core strand before wallet teardown.
    void registerHandler(std::function<std::unique_ptr<interfaces::Handler>(interfaces::Wallet&)> factory);

    // Begin async close: disconnect all handlers on core strand, optionally call
    // wallet->remove() if remove_wallet is true, destroy interfaces::Wallet on
    // core strand, close both strands, and invoke on_closed on the GUI thread.
    void close(bool remove_wallet = false, std::function<void()> on_closed = {});

    bool isClosing() const noexcept { return m_closing.load(std::memory_order_acquire); }
    const QString& walletName() const noexcept { return m_wallet_name; }
    bool hasExternalSigner() const noexcept { return m_has_external_signer; }
    bool privateKeysDisabled() const noexcept { return m_private_keys_disabled; }

    execution::Strand& coreStrand() noexcept { return m_core_strand; }
    execution::Strand& ioStrand() noexcept { return m_io_strand; }
    execution::Executor& pool() noexcept { return m_pool; }
    NodeSession* nodeSession() noexcept { return m_node_session; }
    PreferencesStore* preferences() noexcept { return m_preferences; }

    // Debug/TSan assertion helper: true iff running on this session's core strand.
    bool onCoreStrand() const noexcept { return m_core_strand.onCurrentThread(); }

    // Direct access strictly for AsyncTasks running on m_core_strand (asserts onCoreStrand()).
    interfaces::Wallet* unsafeWalletForCoreStrand() noexcept;

    // Transitional bridge strictly for WalletQmlModel sub-paths migrated in Phases 4-6.
    interfaces::Wallet* transitionalWallet() noexcept { return m_wallet.get(); }

private:
    WalletSession(execution::Executor& pool,
                  std::unique_ptr<interfaces::Wallet> wallet,
                  NodeSession* node_session,
                  PreferencesStore* preferences);

    execution::Executor& m_pool;
    NodeSession* m_node_session{nullptr};
    PreferencesStore* m_preferences{nullptr};
    execution::Strand m_core_strand;
    execution::Strand m_io_strand;
    std::unique_ptr<interfaces::Wallet> m_wallet;
    std::vector<std::unique_ptr<interfaces::Handler>> m_handlers;
    QString m_wallet_name;
    bool m_has_external_signer{false};
    bool m_private_keys_disabled{false};
    std::atomic_bool m_closing{false};
};

#endif // BITCOIN_QML_WALLETSESSION_H
