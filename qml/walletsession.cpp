// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/walletsession.h>

#include <interfaces/handler.h>
#include <interfaces/wallet.h>

#include <cassert>
#include <utility>

std::shared_ptr<WalletSession> WalletSession::Create(
    execution::Executor& pool,
    std::unique_ptr<interfaces::Wallet> wallet,
    NodeSession* node_session,
    PreferencesStore* preferences)
{
    if (!wallet) return {};
    return std::shared_ptr<WalletSession>(new WalletSession(pool, std::move(wallet), node_session, preferences));
}

WalletSession::WalletSession(execution::Executor& pool,
                             std::unique_ptr<interfaces::Wallet> wallet,
                             NodeSession* node_session,
                             PreferencesStore* preferences)
    : m_pool(pool),
      m_node_session(node_session),
      m_preferences(preferences),
      m_core_strand(pool),
      m_io_strand(pool),
      m_wallet(std::move(wallet))
{
    if (m_wallet) {
        m_wallet_name = QString::fromStdString(m_wallet->getWalletName());
        m_has_external_signer = m_wallet->hasExternalSigner();
        m_private_keys_disabled = m_wallet->privateKeysDisabled();
    }
}

WalletSession::~WalletSession()
{
    // If close() was already called and drained, m_wallet and m_handlers are
    // already null/empty. Otherwise clean up safely.
    if (!m_handlers.empty()) {
        for (const auto& h : m_handlers) {
            if (h) h->disconnect();
        }
        m_handlers.clear();
    }
    m_wallet.reset();
}

bool WalletSession::postCore(std::function<void(interfaces::Wallet&)> work)
{
    if (!work || m_closing.load(std::memory_order_acquire)) return false;
    return m_core_strand.post([self = shared_from_this(), work = std::move(work)] {
        if (!self->m_wallet) return;
        work(*self->m_wallet);
    });
}

bool WalletSession::postIo(std::function<void()> work)
{
    if (!work || m_closing.load(std::memory_order_acquire)) return false;
    return m_io_strand.post([self = shared_from_this(), work = std::move(work)] {
        work();
    });
}

void WalletSession::registerHandler(std::function<std::unique_ptr<interfaces::Handler>(interfaces::Wallet&)> factory)
{
    if (!factory || m_closing.load(std::memory_order_acquire)) return;
    m_core_strand.post([self = shared_from_this(), factory = std::move(factory)] {
        if (!self->m_wallet) return;
        if (auto handler = factory(*self->m_wallet)) {
            self->m_handlers.push_back(std::move(handler));
        }
    });
}

void WalletSession::close(bool remove_wallet, std::function<void()> on_closed)
{
    if (!m_closing.exchange(true, std::memory_order_acq_rel)) {
        m_core_strand.post([self = shared_from_this(), remove_wallet] {
            for (const auto& h : self->m_handlers) {
                if (h) h->disconnect();
            }
            self->m_handlers.clear();
            if (self->m_wallet) {
                if (remove_wallet) self->m_wallet->remove();
                self->m_wallet.reset();
            }
        });
        m_core_strand.close();
        m_io_strand.close();
    }

    if (!on_closed) return;

    auto remaining = std::make_shared<std::atomic<int>>(2);
    auto done = std::make_shared<std::function<void()>>(std::move(on_closed));
    auto tick = [remaining, done] {
        if (remaining->fetch_sub(1, std::memory_order_acq_rel) == 1 && *done) {
            guithread::PostToGui([done] { (*done)(); });
        }
    };
    m_core_strand.whenDrained(tick);
    m_io_strand.whenDrained(tick);
}

interfaces::Wallet* WalletSession::unsafeWalletForCoreStrand() noexcept
{
    assert(onCoreStrand());
    return m_wallet.get();
}
