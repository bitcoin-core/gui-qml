// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_WALLETSESSION_H
#define BITCOIN_QML_WALLETSESSION_H

#include <qml/asynctask.h>
#include <qml/executor.h>
#include <qml/guithread.h>
#include <qml/strand.h>

#include <consensus/amount.h>
#include <outputtype.h>
#include <policy/feerate.h>
#include <policy/policy.h>

#include <QString>

#include <atomic>
#include <cassert>
#include <concepts>
#include <functional>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace interfaces {
class Handler;
class Wallet;
} // namespace interfaces

class NodeSession;
class PreferencesStore;

// Sole owner and single-writer gateway for one open interfaces::Wallet.
// All Core wallet access is serialized FIFO on m_core_strand. Registered
// handlers are disconnected and m_wallet is destroyed directly on m_core_strand
// during close() (optionally calling wallet->remove() when unloading from Core).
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

    // Run a single-flight AsyncTask bound to m_core_strand with guaranteed-valid
    // interfaces::Wallet& access. Skips on_done if the wallet closed before execution.
    template <typename Work, typename Done, typename Failed = std::function<void(std::exception_ptr)>>
    bool run(execution::AsyncTask& task, Work work, Done on_done, Failed on_failed = {})
    {
        assert(&task.executor() == &m_core_strand);
        if (m_closing.load(std::memory_order_acquire)) return false;

        constexpr bool takes_cancel = std::invocable<Work&, interfaces::Wallet&, const std::atomic_bool&>;
        using Result = std::conditional_t<
            takes_cancel,
            std::invoke_result<Work&, interfaces::Wallet&, const std::atomic_bool&>,
            std::invoke_result<Work&, interfaces::Wallet&>>::type;

        auto self = shared_from_this();
        if constexpr (std::is_void_v<Result>) {
            return task.run(
                [self = std::move(self), work = std::move(work)](const std::atomic_bool& cancelled) mutable -> bool {
                    if (!self->m_wallet) return false;
                    if constexpr (takes_cancel) work(*self->m_wallet, cancelled);
                    else work(*self->m_wallet);
                    return true;
                },
                [on_done = std::move(on_done)](bool ran) mutable {
                    if (ran) on_done();
                },
                std::move(on_failed));
        } else {
            return task.run(
                [self = std::move(self), work = std::move(work)](const std::atomic_bool& cancelled) mutable -> std::optional<Result> {
                    if (!self->m_wallet) return std::nullopt;
                    if constexpr (takes_cancel) return work(*self->m_wallet, cancelled);
                    else return work(*self->m_wallet);
                },
                [on_done = std::move(on_done)](std::optional<Result> result) mutable {
                    if (result.has_value()) on_done(std::move(*result));
                },
                std::move(on_failed));
        }
    }

    // Register a Core wallet notification handler on the core strand.
    // Automatically disconnected on the core strand before wallet teardown.
    void registerHandler(std::function<std::unique_ptr<interfaces::Handler>(interfaces::Wallet&)> factory);

    // Begin async close: disconnect all handlers on core strand, optionally call
    // wallet->remove() if remove_wallet is true, destroy interfaces::Wallet on
    // core strand, close the strand, and invoke on_closed on the GUI thread.
    void close(bool remove_wallet = false, std::function<void()> on_closed = {});

    bool isClosing() const noexcept { return m_closing.load(std::memory_order_acquire); }
    const QString& walletName() const noexcept { return m_wallet_name; }
    bool hasExternalSigner() const noexcept { return m_has_external_signer; }
    bool privateKeysDisabled() const noexcept { return m_private_keys_disabled; }
    bool isMultiKey() const noexcept { return m_is_multi_key; }
    bool isExternalSignerKeyScheme() const noexcept { return m_is_external_signer_key_scheme; }
    bool initialIsCrypted() const noexcept { return m_initial_is_crypted; }
    bool initialIsLocked() const noexcept { return m_initial_is_locked; }
    bool canGetAddresses() const noexcept { return m_can_get_addresses; }
    bool taprootEnabled() const noexcept { return m_taproot_enabled; }
    OutputType defaultAddressType() const noexcept { return m_default_address_type; }
    const std::vector<OutputType>& supportedReceiveAddressTypes() const noexcept { return m_supported_receive_address_types; }
    std::optional<OutputType> configuredAddressType() const noexcept { return m_configured_address_type; }
    CAmount initialBalance() const noexcept { return m_initial_balance; }
    CAmount initialAvailableBalance() const noexcept { return m_initial_available_balance; }
    CAmount minimumRelayFeePerKvB() const noexcept { return m_minimum_relay_fee_per_kvb; }
    CFeeRate dustRelayFee() const noexcept { return m_dust_relay_fee; }
    const QString& savedReceiveAddressType() const noexcept { return m_saved_receive_address_type; }

    execution::Strand& coreStrand() noexcept { return m_core_strand; }
    execution::Executor& pool() noexcept { return m_pool; }
    NodeSession* nodeSession() noexcept { return m_node_session; }
    PreferencesStore* preferences() noexcept { return m_preferences; }

    // Debug/TSan assertion helper: true iff running on this session's core strand.
    bool onCoreStrand() const noexcept { return m_core_strand.onCurrentThread(); }

private:
    WalletSession(execution::Executor& pool,
                  std::unique_ptr<interfaces::Wallet> wallet,
                  NodeSession* node_session,
                  PreferencesStore* preferences);

    execution::Executor& m_pool;
    NodeSession* m_node_session{nullptr};
    PreferencesStore* m_preferences{nullptr};
    execution::Strand m_core_strand;
    std::unique_ptr<interfaces::Wallet> m_wallet;
    std::vector<std::unique_ptr<interfaces::Handler>> m_handlers;
    QString m_wallet_name;
    bool m_has_external_signer{false};
    bool m_private_keys_disabled{false};
    bool m_is_multi_key{false};
    bool m_is_external_signer_key_scheme{false};
    bool m_initial_is_crypted{false};
    bool m_initial_is_locked{false};
    bool m_can_get_addresses{false};
    bool m_taproot_enabled{false};
    OutputType m_default_address_type{OutputType::BECH32};
    std::vector<OutputType> m_supported_receive_address_types;
    std::optional<OutputType> m_configured_address_type;
    CAmount m_initial_balance{0};
    CAmount m_initial_available_balance{0};
    CAmount m_minimum_relay_fee_per_kvb{DEFAULT_MIN_RELAY_TX_FEE};
    CFeeRate m_dust_relay_fee{DUST_RELAY_TX_FEE};
    QString m_saved_receive_address_type;
    std::atomic_bool m_closing{false};
};

#endif // BITCOIN_QML_WALLETSESSION_H
