// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/threadpool.h>
#include <qml/walletsession.h>
#include <test/mocks/mockwallet.h>
#include <test/qt_test_registry.h>

#include <QtTest/QtTest>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <vector>

namespace {
class TrackingHandler final : public interfaces::Handler
{
public:
    explicit TrackingHandler(std::atomic<bool>& disconnected, std::atomic<bool>& wallet_destroyed)
        : m_disconnected(disconnected), m_wallet_destroyed(wallet_destroyed) {}

    void disconnect() override
    {
        // Handler disconnect must always happen BEFORE wallet destruction.
        if (!m_wallet_destroyed.load(std::memory_order_acquire)) {
            m_disconnected.store(true, std::memory_order_release);
        }
    }

private:
    std::atomic<bool>& m_disconnected;
    std::atomic<bool>& m_wallet_destroyed;
};

class LifecycleWallet final : public MockWallet
{
public:
    LifecycleWallet(std::string name, std::atomic<bool>& destroyed, std::atomic<std::thread::id>& destroyed_thread, std::atomic<bool>& removed)
        : m_name(std::move(name)), m_destroyed(destroyed), m_destroyed_thread(destroyed_thread), m_removed(removed) {}

    ~LifecycleWallet() override
    {
        m_destroyed_thread.store(std::this_thread::get_id(), std::memory_order_release);
        m_destroyed.store(true, std::memory_order_release);
    }

    std::string getWalletName() override { return m_name; }

    void remove() override
    {
        m_removed.store(true, std::memory_order_release);
    }

private:
    std::string m_name;
    std::atomic<bool>& m_destroyed;
    std::atomic<std::thread::id>& m_destroyed_thread;
    std::atomic<bool>& m_removed;
};
} // namespace

class WalletSessionTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void serializesCoreWorkAndCleansUpOffGuiOnClose()
    {
        execution::ThreadPool pool{execution::ThreadPool::Config{.min_threads = 2}};
        const auto gui_thread = std::this_thread::get_id();

        std::atomic<bool> handler_disconnected{false};
        std::atomic<bool> wallet_destroyed{false};
        std::atomic<bool> wallet_removed{false};
        std::atomic<std::thread::id> destroyed_thread{};

        auto wallet = std::make_unique<LifecycleWallet>("test-wallet", wallet_destroyed, destroyed_thread, wallet_removed);
        auto session = WalletSession::Create(pool, std::move(wallet));
        QVERIFY(session != nullptr);
        QCOMPARE(session->walletName(), QStringLiteral("test-wallet"));
        QVERIFY(!session->onCoreStrand());

        session->registerHandler([&](interfaces::Wallet&) {
            return std::make_unique<TrackingHandler>(handler_disconnected, wallet_destroyed);
        });

        std::vector<int> order;
        for (int i = 1; i <= 5; ++i) {
            QVERIFY(session->postCore([&, i](interfaces::Wallet&) {
                QVERIFY(session->onCoreStrand());
                order.push_back(i);
            }));
        }

        bool closed_on_gui{false};
        session->close(/*remove_wallet=*/true, [&] {
            closed_on_gui = guithread::IsOnGuiThread();
        });
        QVERIFY(session->isClosing());
        QVERIFY(!session->postCore([](interfaces::Wallet&) {}));

        QTRY_VERIFY_WITH_TIMEOUT(closed_on_gui, 2000);
        QCOMPARE(order, (std::vector<int>{1, 2, 3, 4, 5}));
        QVERIFY(handler_disconnected.load());
        QVERIFY(wallet_removed.load());
        QVERIFY(wallet_destroyed.load());
        QVERIFY(destroyed_thread.load() != gui_thread);
    }
};

BITCOINQML_REGISTER_QT_TEST(WalletSessionTests)

#include "test_walletsession.moc"
