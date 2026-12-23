// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <QtTest/QtTest>
#include <test/mocks/testsession.h>

#include <chainparams.h>
#include <node/interface_ui.h>
#include <qml/models/banlistmodel.h>
#include <qml/models/blockclockmodel.h>
#include <qml/models/blockclockhistory.h>
#include <qml/models/debuglogmodel.h>
#include <qml/models/networktraffictower.h>
#include <qml/models/nodemodel.h>
#include <qml/models/peerlistmodel.h>
#include <qml/models/rpcconsolemodel.h>
#include <test/mocks/mocknode.h>
#include <util/translation.h>

#include <QScopeGuard>
#include <QSemaphore>
#include <QThread>
#include <QTimer>
#include <QTemporaryDir>

#include <atomic>

#ifndef BITCOINQML_NO_TEST_MAIN
const TranslateFn G_TRANSLATION_FUN{nullptr};
#endif

class ShutdownProducersTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void producerJoinsIncludeDeferredCleanup_data()
    {
        QTest::addColumn<int>("producer");
        QTest::addColumn<bool>("destroy_owner_before_join_completion");
        for (int producer = 0; producer < 4; ++producer) {
            for (bool destroy_owner_before_join_completion : {false, true}) {
                const QByteArray name = QByteArray::number(producer) + (destroy_owner_before_join_completion ? "-deleted" : "-drained");
                QTest::newRow(name.constData()) << producer << destroy_owner_before_join_completion;
            }
        }
    }

    void producerJoinsIncludeDeferredCleanup()
    {
        QFETCH(int, producer);
        QFETCH(bool, destroy_owner_before_join_completion);
        SelectParams(ChainType::REGTEST);
        MockNode node;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        TestNodeSession ts{node};
        std::unique_ptr<QObject> model;
        std::function<void()> stop;
        switch (producer) {
        case 0: {
            auto* instance = new NodeModel(ts.session);
            model.reset(instance);
            stop = [instance] { instance->beginShutdown(); };
            break;
        }
        case 1: {
            auto* instance = new NetworkTrafficTower(ts.session);
            model.reset(instance);
            stop = [instance] { instance->beginShutdown(); };
            break;
        }
        case 2: {
            auto* instance = new RpcConsoleModel(ts.session);
            model.reset(instance);
            stop = [instance] { instance->beginShutdown(); };
            break;
        }
        case 3: {
            auto* instance = new DebugLogModel(ts.pool, fs::PathFromString(directory.filePath("debug.log").toStdString()));
            model.reset(instance);
            stop = [instance] { instance->stop(); };
            break;
        }
        }
        QVERIFY(model);
        QCOMPARE(model->findChild<QThread*>(), nullptr);
        QSignalSpy drained(model.get(), producer == 0 ? SIGNAL(workDrained()) : SIGNAL(drained()));
        QVERIFY(drained.isValid());
        stop();
        if (destroy_owner_before_join_completion) {
            model.reset();
            ts.pool.stopAndJoin();
        } else {
            QTRY_COMPARE(drained.size(), 1);
        }
    }

    void backendQueriesWaitForSuccessfulInitialization()
    {
        SelectParams(ChainType::REGTEST);
        MockNode node;
        const bool backend_ready{false};
        TestNodeSession ts{node};
    NodeModel model(ts.session, backend_ready);
        QVERIFY(model.nodeInformationRows().isEmpty());
        PeerListModel peers(ts.session, nullptr, backend_ready);
        BanListModel bans(ts.session, nullptr, backend_ready);
        connect(&model, &NodeModel::chainStateReady, &peers, &PeerListModel::backendInitialized);
        connect(&model, &NodeModel::chainStateReady, &bans, &BanListModel::backendInitialized);
        model.setMempoolInfoPollingActive(true);
        model.refreshMempoolInfo();
        peers.startAutoRefresh();
        peers.refresh();
        bans.refresh();
        model.setPause(true);
        QVERIFY(!model.disconnectPeer(1));
        model.initializeResult(false, {});
        QVERIFY(model.nodeInformationRows().isEmpty());
        QTest::qWait(30);
        QCOMPARE(node.calls.getMempoolSize.load(), 0);
        QCOMPARE(node.calls.getNodeCount.load(), 0);
        QCOMPARE(node.calls.getNodesStats.load(), 0);
        QCOMPARE(node.calls.getBanned.load(), 0);
        QVERIFY(!peers.findChild<QTimer*>()->isActive());

        model.initializeResult(true, {});
        QTRY_VERIFY(node.calls.getMempoolSize.load() > 0);
        QTRY_VERIFY(node.calls.getNodeCount.load() > 0);
        QTRY_VERIFY(node.calls.getNodesStats.load() >= 1);
        QTRY_COMPARE(node.calls.getBanned.load(), 1);
        QVERIFY(peers.findChild<QTimer*>()->isActive());
        QSignalSpy drained(&model, &NodeModel::workDrained);
        model.beginShutdown();
        peers.beginShutdown();
        bans.beginShutdown();
        QTRY_COMPARE(drained.size(), 1);
        const int mempool_queries = node.calls.getMempoolSize.load();
        const int peer_queries = node.calls.getNodesStats.load();
        const int ban_queries = node.calls.getBanned.load();
        model.initializeResult(true, {});
        model.refreshMempoolInfo();
        peers.backendInitialized();
        bans.backendInitialized();
        QCOMPARE(node.calls.getMempoolSize.load(), mempool_queries);
        QCOMPARE(node.calls.getNodesStats.load(), peer_queries);
        QCOMPARE(node.calls.getBanned.load(), ban_queries);
    }

    void stoppedViewsDoNotRestartBackendQueries()
    {
        SelectParams(ChainType::REGTEST);
        MockNode node;
        TestNodeSession ts{node};
    PeerListModel peers(ts.session, nullptr);
        BanListModel bans(ts.session);
        auto history = std::make_shared<BlockClockHistory>();
        BlockClockModel clock(history);
        history->initialize({});
        clock.refreshHistory();
        peers.beginShutdown();
        bans.beginShutdown();
        clock.stop();
        const int peer_queries = node.calls.getNodesStats.load();
        const int ban_queries = node.calls.getBanned.load();
        peers.startAutoRefresh();
        peers.refresh();
        bans.refresh();
        QVERIFY(!bans.unbanAt(0));
        clock.refreshHistory();
        clock.updateCurrentTime(QDateTime::currentDateTime().addDays(1));
        QVERIFY(!clock.timerActive());
        const auto* timer = peers.findChild<QTimer*>();
        QVERIFY(timer);
        QVERIFY(!timer->isActive());
        QCOMPARE(node.calls.getNodesStats.load(), peer_queries);
        QCOMPARE(node.calls.getBanned.load(), ban_queries);
        QVERIFY(history->retentionStart().has_value());
    }

    void nodeHandlersRetireOffGuiBeforeDrain()
    {
        SelectParams(ChainType::REGTEST);
        struct Handler final : interfaces::Handler {
            QSemaphore& entered;
            QSemaphore& release;
            std::atomic<bool>& gui_call;
            QThread* gui;
            Handler(QSemaphore& entered, QSemaphore& release, std::atomic<bool>& gui_call, QThread* gui)
                : entered(entered), release(release), gui_call(gui_call), gui(gui) {}
            void disconnect() override {
                gui_call = QThread::currentThread() == gui;
                entered.release();
                release.acquire();
            }
        };
        QSemaphore entered;
        QSemaphore release;
        std::atomic<bool> gui_call{false};
        MockNode node;
        QThread* const gui_thread = QThread::currentThread();
        node.handle_notify_alert_changed_fn = [&](interfaces::Node::NotifyAlertChangedFn) {
            return std::make_unique<Handler>(entered, release, gui_call, gui_thread);
        };
        TestNodeSession ts{node};
        NodeModel model(ts.session);
        const auto unblock = qScopeGuard([&] { release.release(); });
        QSignalSpy drained(&model, &NodeModel::workDrained);
        model.beginShutdown();
        QTRY_VERIFY(entered.available() > 0);
        bool heartbeat{false};
        QTimer::singleShot(0, &model, [&] { heartbeat = true; });
        QTRY_VERIFY(heartbeat);
        QCOMPARE(drained.size(), 0);
        QVERIFY(!gui_call.load());
        QVERIFY(model.nodeInformationRows().isEmpty());
        QVERIFY(!model.disconnectPeer(1));
        release.release();
        QTRY_COMPARE(drained.size(), 1);
    }


    void shutdownDismissesBlockingBackendQuestion()
    {
        SelectParams(ChainType::REGTEST);
        MockNode node;
        std::mutex question_mutex;
        interfaces::Node::QuestionFn question;
        node.handle_question_fn = [&](interfaces::Node::QuestionFn callback) {
            std::lock_guard lock(question_mutex);
            question = std::move(callback);
            return interfaces::MakeCleanupHandler([] {});
        };
        TestNodeSession ts{node};
        NodeModel model(ts.session);
        interfaces::Node::QuestionFn question_cb;
        QTRY_VERIFY([&] {
            std::lock_guard lock(question_mutex);
            if (!question) return false;
            question_cb = question;
            return true;
        }());
        QSignalSpy requested(&model, &NodeModel::requestedShutdown);
        QTimer::singleShot(0, &model, &NodeModel::requestShutdown);
        QVERIFY(!question_cb(Untranslated("Continue?"), "Continue?", CClientUIInterface::BTN_OK | CClientUIInterface::BTN_CANCEL));
        QCOMPARE(requested.size(), 1);
        QVERIFY(!model.runtimeDialogVisible());
        QVERIFY(!question_cb(Untranslated("Late question"), "Late question", CClientUIInterface::BTN_OK));
        QVERIFY(!model.runtimeDialogVisible());
        model.beginShutdown();
        QTRY_VERIFY(model.isDrained());
    }
};

#ifdef BITCOINQML_NO_TEST_MAIN
#include <test/qt_test_registry.h>
BITCOINQML_REGISTER_QT_TEST(ShutdownProducersTests)
#else
QTEST_MAIN(ShutdownProducersTests)
#endif
#include "test_shutdownproducers.moc"
