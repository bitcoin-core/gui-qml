// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <QtTest/QtTest>
#include <test/mocks/testsession.h>

#include <test/mocks/mocknode.h>
#include <test/qt_test_registry.h>

#include <qml/models/nodemodel.h>
#include <qml/initexecutor.h>
#include <qml/quithandler.h>
#include <qml/shutdowncoordinator.h>

#include <common/args.h>
#include <interfaces/handler.h>
#include <interfaces/node.h>
#include <chainparams.h>
#include <node/interface_ui.h>
#include <util/translation.h>
#include <util/time.h>
#include <validation.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include <QVariantMap>
#include <QEventLoop>
#include <QFile>
#include <QScopeGuard>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QTimer>

namespace {
constexpr int ASYNC_TIMEOUT_MS{5'000};

void DrainNodeModel(NodeModel& model)
{
    if (model.isDrained()) return;
    QEventLoop loop;
    QObject::connect(&model, &NodeModel::workDrained, &loop, &QEventLoop::quit);
    model.beginShutdown();
    while (!model.isDrained()) loop.exec();
}

QString InformationValue(NodeModel& model, const QString& label)
{
    for (const auto& row : model.nodeInformationRows()) {
        const auto values = row.toMap();
        if (values.value(QStringLiteral("label")).toString() == label) return values.value(QStringLiteral("value")).toString();
    }
    return {};
}

std::unique_ptr<interfaces::Handler> MakeNoopHandler()
{
    return interfaces::MakeCleanupHandler([] {});
}

struct MempoolState {
    std::atomic<size_t> count{0};
    std::atomic<size_t> usage_bytes{0};
    std::atomic<size_t> max_bytes{0};
    std::atomic<int> max_usage_calls{0};
};

struct PeerCountState {
    std::atomic<size_t> total{0};
    std::atomic<size_t> inbound{0};
    std::atomic<size_t> outbound{0};
};

void ConfigureNodeModelDefaults(MockNode& node)
{
    node.handle_notify_block_tip_fn = [](interfaces::Node::NotifyBlockTipFn) { return MakeNoopHandler(); };
    node.handle_notify_header_tip_fn = [](interfaces::Node::NotifyHeaderTipFn) { return MakeNoopHandler(); };
    node.handle_notify_num_connections_changed_fn = [](interfaces::Node::NotifyNumConnectionsChangedFn) { return MakeNoopHandler(); };
    node.handle_notify_network_active_changed_fn = [](interfaces::Node::NotifyNetworkActiveChangedFn) { return MakeNoopHandler(); };
    node.handle_notify_alert_changed_fn = [](interfaces::Node::NotifyAlertChangedFn) { return MakeNoopHandler(); };
    node.handle_message_box_fn = [](interfaces::Node::MessageBoxFn) { return MakeNoopHandler(); };
    node.handle_question_fn = [](interfaces::Node::QuestionFn) { return MakeNoopHandler(); };
    node.handle_banned_list_changed_fn = [](interfaces::Node::BannedListChangedFn) { return MakeNoopHandler(); };
    node.get_warnings_fn = [] { return Untranslated(""); };
}

void ConfigurePeerCountGetters(MockNode& node, PeerCountState& peers)
{
    node.get_node_count_fn = [&peers](ConnectionDirection direction) {
        switch (direction) {
        case ConnectionDirection::Both:
            return peers.total.load();
        case ConnectionDirection::In:
            return peers.inbound.load();
        case ConnectionDirection::Out:
            return peers.outbound.load();
        case ConnectionDirection::None:
            return size_t{0};
        }
        return size_t{0};
    };
}

void ConfigureMempoolGetters(MockNode& node, MempoolState& mempool)
{
    node.get_mempool_size_fn = [&mempool] {
        return mempool.count.load();
    };
    node.get_mempool_dynamic_usage_fn = [&mempool] {
        return mempool.usage_bytes.load();
    };
    node.get_mempool_max_usage_fn = [&mempool] {
        ++mempool.max_usage_calls;
        return mempool.max_bytes.load();
    };
}

void WaitForInitialMempoolRefresh(MempoolState& mempool)
{
    QTRY_VERIFY_WITH_TIMEOUT(mempool.max_usage_calls.load() >= 1, ASYNC_TIMEOUT_MS);
    QCoreApplication::processEvents();
}
} // namespace

class NodeModelTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase() { SelectParams(ChainType::REGTEST); }
    void latestNotificationsSurviveStaleInitializationAndReorg();
    void caughtUpInitializationClearsEarlierInitialDownloadNotification();
    void networkCommandsCoalesceDesiredStateWithoutBlockingGui();
    void newerNetworkNotificationSupersedesBlockedCommandResult();
    void statusNotificationBurstUsesOneFollowupSnapshot();
    void overlappingStatusNotificationsPublishEachCompletedSnapshot();
    void networkNotificationSupersedesBlockedStatusSnapshot();
    void refreshMempoolInfoUpdatesProperties();
    void activatingMempoolPollingEmitsSignalsAndRefreshesImmediately();
    void peerCountsInitializeAndRefreshFromDirectionalNodeCounts();
    void disconnectPeerReturnsNodeResult();
    void banPeerRejectsInvalidInputs();
    void banPeerReturnsFalseWithoutDisconnectWhenBackendFails();
    void banPeerDisconnectsAddressAfterSuccessfulBan();
    void networkActionReadyFollowsInitializationAndShutdown_data();
    void networkActionReadyFollowsInitializationAndShutdown();
    void requestShutdownEmitsOnlyOnce();
    void initializationFailureRequestsShutdownWhenCoreWasInterrupted();
    void initializationFailureWithoutCoreInterruptOnlySetsErrorState();
    void initializationSuccessDuringCoreShutdownSkipsReadyState();
    void shutdownUnsubscribesCoreSignalsBeforeDrained();
    void nodeNotificationHandlersUpdateModelThroughQueuedSignals();
    void bannedListNotificationFromGuiThreadIsNotDeliveredReentrantly();
    void notificationsDuringAndAfterShutdownAreIgnored();
    void blockTipUpdatesQueuedAcrossThreadsRetainPayloadValues();
    void initialSyncCompletionIgnoresVerificationEstimateForGenesis();
    void initialSyncCompletionWaitsForStartupCatchUpAndLatches();
    void syncCompletionResetsForLargeHeaderGap_data();
    void syncCompletionResetsForLargeHeaderGap();
    void coalescedTipsDoNotLatchCompletionFromIntermediateHeights();
    void blockSyncActiveFollowsInitializationAndBlockTipState();
    void alertNotificationsRefreshWarningList();
    void headerTipNotificationsExposeHeaderSyncProgress();
    void startupWarningsAreShownOnceAndDoNotBecomeCurrentWarnings();
    void runtimeMessageHandlerOpensAfterInitialization();
    void runtimeQuestionHandlerBlocksForAnswerAndReturnsResult();
    void runtimeStartupQuestionFailureLetsInitializeResultRequestShutdown();
    void runtimeStartupErrorDialogLetsInitializeResultRequestShutdown();
    void runtimeDialogDefaultsToOkWhenNoButtonsAreSpecified();
    void runtimeDialogExposesFullCoreButtonMask();
    void runtimeBlockingDialogsAreQueued();
    void runtimeNonBlockingDialogsAreQueued();
    void initializeFailureShowsStartupWarningsWithoutMakingThemCurrentWarnings();
    void initializeFailureUsesNodeErrorMessages();
    void runawayExceptionSetsFatalStartupError();
    void fatalExceptionExitsWithoutDraining_data();
    void fatalExceptionExitsWithoutDraining();
    void nodeInformationRowsAvoidChainmanBeforeInitialization();
    void nodeInformationRowsExposeDiagnostics();
    void nodeInformationRowsReadCachedStateWhileStatusRefreshIsBlocked();
    void nodeInformationRowsSurviveInvalidDataDir();
    void initEmitsRequestedInitialize();
    void initGuardBlocksSecondEmission();
    void shutdownPollingOnlyRequestsLifecycleControl();
};

void NodeModelTests::refreshMempoolInfoUpdatesProperties()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    mempool.count = 12;
    mempool.usage_bytes = 12'500'000;
    mempool.max_bytes = 300'000'000;

    QSignalSpy mempool_info_spy{&model, &NodeModel::mempoolInfoChanged};
    model.refreshMempoolInfo();

    QTRY_COMPARE_WITH_TIMEOUT(mempool_info_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QCOMPARE(model.mempoolTransactionCount(), 12);
    QCOMPARE(model.mempoolUsageMB(), 12.5);
    QCOMPARE(model.mempoolMaxUsageMB(), 300.0);
}

void NodeModelTests::activatingMempoolPollingEmitsSignalsAndRefreshesImmediately()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    mempool.count = 3;
    mempool.usage_bytes = 4'000'000;
    mempool.max_bytes = 500'000'000;

    QSignalSpy polling_active_spy{&model, &NodeModel::mempoolInfoPollingActiveChanged};
    QSignalSpy mempool_info_spy{&model, &NodeModel::mempoolInfoChanged};
    model.setMempoolInfoPollingActive(true);

    QCOMPARE(model.mempoolInfoPollingActive(), true);
    QCOMPARE(polling_active_spy.count(), 1);
    QCOMPARE(polling_active_spy.takeFirst().at(0).toBool(), true);
    QTRY_COMPARE_WITH_TIMEOUT(mempool_info_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QCOMPARE(model.mempoolTransactionCount(), 3);
    QCOMPARE(model.mempoolUsageMB(), 4.0);
    QCOMPARE(model.mempoolMaxUsageMB(), 500.0);

    model.setMempoolInfoPollingActive(false);
    QCOMPARE(model.mempoolInfoPollingActive(), false);
    QCOMPARE(polling_active_spy.count(), 1);
    QCOMPARE(polling_active_spy.takeFirst().at(0).toBool(), false);
}

void NodeModelTests::peerCountsInitializeAndRefreshFromDirectionalNodeCounts()
{
    MockNode node;
    MempoolState mempool;
    PeerCountState peers;
    interfaces::Node::NotifyNumConnectionsChangedFn connections_changed_fn;

    peers.total = 3;
    peers.inbound = 1;
    peers.outbound = 2;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    ConfigurePeerCountGetters(node, peers);
    node.handle_notify_num_connections_changed_fn = [&](interfaces::Node::NotifyNumConnectionsChangedFn fn) {
        connections_changed_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(connections_changed_fn);
    QTRY_COMPARE_WITH_TIMEOUT(model.numPeers(), 3, ASYNC_TIMEOUT_MS);
    QCOMPARE(model.numInboundPeers(), 1);
    QCOMPARE(model.numOutboundPeers(), 2);

    QSignalSpy peers_spy{&model, &NodeModel::numPeersChanged};
    QSignalSpy inbound_spy{&model, &NodeModel::numInboundPeersChanged};
    QSignalSpy outbound_spy{&model, &NodeModel::numOutboundPeersChanged};

    peers.total = 7;
    peers.inbound = 5;
    peers.outbound = 2;
    connections_changed_fn(7);

    QTRY_COMPARE_WITH_TIMEOUT(peers_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(inbound_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QCOMPARE(outbound_spy.count(), 0);
    QCOMPARE(model.numPeers(), 7);
    QCOMPARE(model.numInboundPeers(), 5);
    QCOMPARE(model.numOutboundPeers(), 2);

    peers.total = 8;
    peers.inbound = 5;
    peers.outbound = 3;
    connections_changed_fn(8);

    QTRY_COMPARE_WITH_TIMEOUT(peers_spy.count(), 2, ASYNC_TIMEOUT_MS);
    QCOMPARE(inbound_spy.count(), 1);
    QTRY_COMPARE_WITH_TIMEOUT(outbound_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QCOMPARE(model.numPeers(), 8);
    QCOMPARE(model.numInboundPeers(), 5);
    QCOMPARE(model.numOutboundPeers(), 3);
}

void NodeModelTests::disconnectPeerReturnsNodeResult()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    std::mutex ids_mutex;
    std::vector<NodeId> disconnected_ids;
    node.disconnect_by_id_fn = [&](NodeId id) {
        std::lock_guard lock{ids_mutex};
        disconnected_ids.push_back(id);
        return id == 7;
    };
    auto snapshot_ids = [&] {
        std::lock_guard lock{ids_mutex};
        return disconnected_ids;
    };
    node.ExpectExactly(node.calls.disconnectById, 2);
    QVERIFY(model.disconnectPeer(7));
    QTRY_COMPARE_WITH_TIMEOUT(snapshot_ids().size(), size_t{1}, ASYNC_TIMEOUT_MS);

    bool second_accepted{false};
    QTRY_VERIFY_WITH_TIMEOUT(second_accepted || (second_accepted = model.disconnectPeer(8)), ASYNC_TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(snapshot_ids().size(), size_t{2}, ASYNC_TIMEOUT_MS);
    QCOMPARE(snapshot_ids(), std::vector<NodeId>({7, 8}));
}

void NodeModelTests::banPeerRejectsInvalidInputs()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    node.ExpectNoCalls(node.calls.ban);
    node.ExpectNoCalls(node.calls.disconnectByAddress);

    QVERIFY(!model.banPeer(QStringLiteral("not an address"), 3600));
    QVERIFY(!model.banPeer(QStringLiteral("127.0.0.1"), 0));
    QVERIFY(!model.banPeer(QStringLiteral("127.0.0.1"), -1));
}

void NodeModelTests::banPeerReturnsFalseWithoutDisconnectWhenBackendFails()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    bool received_expected_ban{false};
    node.ban_fn = [&](const CNetAddr& value, int64_t duration) {
        received_expected_ban = value.ToStringAddr() == "127.0.0.1" && duration == 3600;
        return false;
    };
    node.ExpectExactly(node.calls.ban, 1);
    node.ExpectNoCalls(node.calls.disconnectByAddress);

    QVERIFY(model.banPeer(QStringLiteral("127.0.0.1"), 3600));
    QTRY_COMPARE_WITH_TIMEOUT(node.calls.ban.load(), 1, ASYNC_TIMEOUT_MS);
    QVERIFY(received_expected_ban);
}

void NodeModelTests::banPeerDisconnectsAddressAfterSuccessfulBan()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    bool received_expected_ban{false};
    bool received_expected_disconnect{false};
    node.ban_fn = [&](const CNetAddr& value, int64_t duration) {
        received_expected_ban = value.ToStringAddr() == "127.0.0.1" && duration == 3600;
        return true;
    };
    node.disconnect_by_address_fn = [&](const CNetAddr& value) {
        received_expected_disconnect = value.ToStringAddr() == "127.0.0.1";
        return true;
    };
    node.ExpectExactly(node.calls.ban, 1);
    node.ExpectExactly(node.calls.disconnectByAddress, 1);

    QVERIFY(model.banPeer(QStringLiteral("127.0.0.1"), 3600));
    QTRY_COMPARE_WITH_TIMEOUT(node.calls.disconnectByAddress.load(), 1, ASYNC_TIMEOUT_MS);
    QVERIFY(received_expected_ban);
    QVERIFY(received_expected_disconnect);
}

void NodeModelTests::networkActionReadyFollowsInitializationAndShutdown_data()
{
    QTest::addColumn<bool>("initialize_success");
    QTest::addColumn<bool>("direct_drain");
    QTest::newRow("successful-init-shutdown-request") << true << false;
    QTest::newRow("successful-init-direct-drain") << true << true;
    QTest::newRow("failed-init-shutdown-request") << false << false;
    QTest::newRow("failed-init-direct-drain") << false << true;
}

void NodeModelTests::networkActionReadyFollowsInitializationAndShutdown()
{
    QFETCH(bool, initialize_success);
    QFETCH(bool, direct_drain);
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    TestNodeSession ts{node};
    NodeModel model{ts.session, false};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    QSignalSpy ready{&model, &NodeModel::networkActionReadyChanged};
    QVERIFY(!model.networkActionReady());

    model.initializeResult(initialize_success, {}, false, false);
    QCOMPARE(model.networkActionReady(), initialize_success);
    QCOMPARE(ready.count(), initialize_success ? 1 : 0);

    if (direct_drain) model.beginShutdown();
    else model.requestShutdown();
    QVERIFY(!model.networkActionReady());
    QCOMPARE(ready.count(), initialize_success ? 2 : 1);

    // Repeated shutdown and a late successful initialization cannot enable
    // network controls after a shutdown request or worker retirement.
    const int notifications = ready.count();
    if (direct_drain) model.beginShutdown();
    else model.requestShutdown();
    model.initializeResult(true, {}, false, false);
    QVERIFY(!model.networkActionReady());
    QCOMPARE(ready.count(), notifications);
}

void NodeModelTests::requestShutdownEmitsOnlyOnce()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    QSignalSpy shutdown_spy{&model, &NodeModel::requestedShutdown};
    model.requestShutdown();
    model.requestShutdown();

    QCOMPARE(shutdown_spy.count(), 1);
}

void NodeModelTests::initializationFailureRequestsShutdownWhenCoreWasInterrupted()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.shutdown_requested_fn = [] { return true; };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    QSignalSpy error_state_spy{&model, &NodeModel::errorStateChanged};
    QSignalSpy shutdown_spy{&model, &NodeModel::requestedShutdown};
    QSignalSpy initialized_spy{&model, &NodeModel::nodeInitialized};
    model.initializeResult(false, {}, false, true);

    QCOMPARE(error_state_spy.count(), 1);
    QVERIFY(model.errorState());
    QCOMPARE(shutdown_spy.count(), 1);
    QCOMPARE(initialized_spy.count(), 1);
}

void NodeModelTests::initializationFailureWithoutCoreInterruptOnlySetsErrorState()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.shutdown_requested_fn = [] { return false; };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    QSignalSpy error_state_spy{&model, &NodeModel::errorStateChanged};
    QSignalSpy shutdown_spy{&model, &NodeModel::requestedShutdown};
    QSignalSpy initialized_spy{&model, &NodeModel::nodeInitialized};
    model.initializeResult(false, {});

    QCOMPARE(error_state_spy.count(), 1);
    QVERIFY(model.errorState());
    QCOMPARE(shutdown_spy.count(), 0);
    QCOMPARE(initialized_spy.count(), 1);
}

void NodeModelTests::initializationSuccessDuringCoreShutdownSkipsReadyState()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.shutdown_requested_fn = [] { return true; };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    QSignalSpy shutdown_spy{&model, &NodeModel::requestedShutdown};
    QSignalSpy initialized_spy{&model, &NodeModel::nodeInitialized};
    QSignalSpy ready_state_spy{&model, &NodeModel::chainStateReady};
    model.initializeResult(true, {}, false, true);

    QCOMPARE(shutdown_spy.count(), 1);
    QCOMPARE(initialized_spy.count(), 0);
    QCOMPARE(ready_state_spy.count(), 0);
}

void NodeModelTests::shutdownUnsubscribesCoreSignalsBeforeDrained()
{
    MockNode node;
    MempoolState mempool;
    std::atomic<int> disconnected_handlers{0};
    auto counted_handler = [&] {
        return interfaces::MakeCleanupHandler([&] { ++disconnected_handlers; });
    };

    ConfigureMempoolGetters(node, mempool);
    node.handle_notify_block_tip_fn = [&](interfaces::Node::NotifyBlockTipFn) {
        return counted_handler();
    };
    node.handle_notify_header_tip_fn = [&](interfaces::Node::NotifyHeaderTipFn) {
        return counted_handler();
    };
    node.handle_notify_num_connections_changed_fn = [&](interfaces::Node::NotifyNumConnectionsChangedFn) {
        return counted_handler();
    };
    node.handle_notify_network_active_changed_fn = [&](interfaces::Node::NotifyNetworkActiveChangedFn) {
        return counted_handler();
    };
    node.handle_notify_alert_changed_fn = [&](interfaces::Node::NotifyAlertChangedFn) {
        return counted_handler();
    };
    node.handle_message_box_fn = [&](interfaces::Node::MessageBoxFn) {
        return counted_handler();
    };
    node.handle_question_fn = [&](interfaces::Node::QuestionFn) {
        return counted_handler();
    };
    node.handle_banned_list_changed_fn = [&](interfaces::Node::BannedListChangedFn) {
        return counted_handler();
    };

    TestNodeSession ts{node};
    auto model{std::make_unique<NodeModel>(ts.session)};
    WaitForInitialMempoolRefresh(mempool);

    const int refresh_calls = mempool.max_usage_calls.load();
    model->setMempoolInfoPollingActive(true);
    QTRY_VERIFY_WITH_TIMEOUT(mempool.max_usage_calls.load() > refresh_calls, ASYNC_TIMEOUT_MS);

    QSignalSpy drained{model.get(), &NodeModel::workDrained};
    DrainNodeModel(*model);
    QCOMPARE(drained.count(), 1);
    QCOMPARE(disconnected_handlers.load(), 8);
    model.reset();

}

void NodeModelTests::nodeNotificationHandlersUpdateModelThroughQueuedSignals()
{
    MockNode node;
    MempoolState mempool;
    PeerCountState peers;
    interfaces::Node::NotifyBlockTipFn block_tip_fn;
    interfaces::Node::NotifyNumConnectionsChangedFn connections_changed_fn;
    interfaces::Node::BannedListChangedFn banned_list_changed_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    ConfigurePeerCountGetters(node, peers);
    node.handle_notify_block_tip_fn = [&](interfaces::Node::NotifyBlockTipFn fn) {
        block_tip_fn = std::move(fn);
        return MakeNoopHandler();
    };
    node.handle_notify_num_connections_changed_fn = [&](interfaces::Node::NotifyNumConnectionsChangedFn fn) {
        connections_changed_fn = std::move(fn);
        return MakeNoopHandler();
    };
    node.handle_banned_list_changed_fn = [&](interfaces::Node::BannedListChangedFn fn) {
        banned_list_changed_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(block_tip_fn);
    QVERIFY(connections_changed_fn);
    QVERIFY(banned_list_changed_fn);

    QSignalSpy block_tip_height_spy{&model, &NodeModel::blockTipHeightChanged};
    QSignalSpy verification_progress_spy{&model, &NodeModel::verificationProgressChanged};
    QSignalSpy time_ratio_spy{&model, &NodeModel::blockTipTimeChanged};
    QSignalSpy peers_spy{&model, &NodeModel::numPeersChanged};
    QSignalSpy inbound_peers_spy{&model, &NodeModel::numInboundPeersChanged};
    QSignalSpy outbound_peers_spy{&model, &NodeModel::numOutboundPeersChanged};
    QSignalSpy banned_list_spy{&model, &NodeModel::bannedListChanged};

    block_tip_fn(SynchronizationState::POST_INIT, interfaces::BlockTip{144, 1'700'000'000, uint256{}}, 0.42);
    peers.total = 9;
    peers.inbound = 2;
    peers.outbound = 7;
    connections_changed_fn(9);
    banned_list_changed_fn();

    QTRY_COMPARE_WITH_TIMEOUT(block_tip_height_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(verification_progress_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(time_ratio_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(peers_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(inbound_peers_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(outbound_peers_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(banned_list_spy.count(), 1, ASYNC_TIMEOUT_MS);

    QCOMPARE(model.blockTipHeight(), 144);
    QCOMPARE(model.verificationProgress(), 0.42);
    QCOMPARE(time_ratio_spy.takeFirst().at(0).toInt(), 1'700'000'000);
    QCOMPARE(model.numPeers(), 9);
    QCOMPARE(model.numInboundPeers(), 2);
    QCOMPARE(model.numOutboundPeers(), 7);
}

void NodeModelTests::bannedListNotificationFromGuiThreadIsNotDeliveredReentrantly()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::BannedListChangedFn banned_list_changed_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.handle_banned_list_changed_fn = [&](interfaces::Node::BannedListChangedFn fn) {
        banned_list_changed_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(banned_list_changed_fn);

    QSignalSpy banned_list_spy{&model, &NodeModel::bannedListChanged};

    // A ban list change caused by a GUI action reaches the notification handler
    // on the GUI thread. Delivering it directly would reset the ban list model
    // while the QML handler that triggered it is still running.
    banned_list_changed_fn();
    QCOMPARE(banned_list_spy.count(), 0);

    // Process queued calls only: delivery must not depend on a timer firing.
    QCoreApplication::sendPostedEvents(&model, QEvent::MetaCall);
    QCOMPARE(banned_list_spy.count(), 1);

    // A burst needs only one queued delivery, and a later change must wake the
    // GUI again after the previous batch has been consumed.
    for (int i = 0; i < 100; ++i) banned_list_changed_fn();
    QCoreApplication::sendPostedEvents(&model, QEvent::MetaCall);
    QCOMPARE(banned_list_spy.count(), 2);
    banned_list_changed_fn();
    QCoreApplication::sendPostedEvents(&model, QEvent::MetaCall);
    QCOMPARE(banned_list_spy.count(), 3);
}

void NodeModelTests::notificationsDuringAndAfterShutdownAreIgnored()
{
    for (const bool drain : {false, true}) {
        MockNode node;
        MempoolState mempool;
        std::mutex cb_mutex;
        interfaces::Node::BannedListChangedFn banned_list_changed;
        ConfigureNodeModelDefaults(node);
        ConfigureMempoolGetters(node, mempool);
        node.handle_banned_list_changed_fn = [&](interfaces::Node::BannedListChangedFn fn) {
            std::lock_guard lock(cb_mutex);
            banned_list_changed = std::move(fn);
            return MakeNoopHandler();
        };

        TestNodeSession ts{node};
        auto model{std::make_unique<NodeModel>(ts.session, false)};
        QSignalSpy changed{model.get(), &NodeModel::bannedListChanged};
        interfaces::Node::BannedListChangedFn banned_cb;
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            std::lock_guard lock(cb_mutex);
            if (!banned_list_changed) return false;
            banned_cb = banned_list_changed;
            return true;
        }(), ASYNC_TIMEOUT_MS);
        banned_cb(); // Leave a delivery queued when shutdown starts.

        std::atomic_bool stop{false};
        std::binary_semaphore started{0};
        std::thread worker([&] {
            banned_cb();
            started.release();
            while (!stop.load()) banned_cb();
        });
        const auto join = qScopeGuard([&] {
            stop = true;
            worker.join();
        });
        started.acquire();
        if (drain) DrainNodeModel(*model);
        model.reset();
        QCOMPARE(changed.count(), 0);
        // A backend callback can retain the shared notification state even after
        // the GUI receiver has been destroyed.
        banned_cb();
    }
}

void NodeModelTests::blockTipUpdatesQueuedAcrossThreadsRetainPayloadValues()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::NotifyBlockTipFn block_tip_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.handle_notify_block_tip_fn = [&](interfaces::Node::NotifyBlockTipFn fn) {
        block_tip_fn = std::move(fn);
        return MakeNoopHandler();
    };
    node.handle_notify_num_connections_changed_fn = [](interfaces::Node::NotifyNumConnectionsChangedFn) {
        return MakeNoopHandler();
    };
    node.handle_banned_list_changed_fn = [](interfaces::Node::BannedListChangedFn) {
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(block_tip_fn);

    std::vector<double> seen_progress;
    std::vector<int> seen_heights;
    std::vector<qint64> seen_times;

    QObject::connect(&model, &NodeModel::verificationProgressChanged, &model, [&] {
        seen_progress.push_back(model.verificationProgress());
    });
    QObject::connect(&model, &NodeModel::blockTipHeightChanged, &model, [&] {
        seen_heights.push_back(model.blockTipHeight());
    });
    QObject::connect(&model, &NodeModel::blockTipTimeChanged, &model, [&](qint64 block_time) {
        seen_times.push_back(block_time);
    });

    std::thread worker([&] {
        block_tip_fn(SynchronizationState::INIT_DOWNLOAD, interfaces::BlockTip{123, 1'700'000'001, uint256{}}, 0.51);
        block_tip_fn(SynchronizationState::INIT_DOWNLOAD, interfaces::BlockTip{456, 1'700'000'099, uint256{}}, 0.75);
    });
    worker.join();

    QCoreApplication::sendPostedEvents(&model, QEvent::MetaCall);
    QCOMPARE(seen_progress.size(), size_t{1});
    QTRY_COMPARE_WITH_TIMEOUT(seen_heights.size(), size_t{1}, ASYNC_TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(seen_times.size(), size_t{1}, ASYNC_TIMEOUT_MS);
    QCOMPARE(seen_progress.at(0), 0.75);
    QCOMPARE(seen_heights.at(0), 456);
    QCOMPARE(seen_times.at(0), 1'700'000'099);
    QCOMPARE(model.blockTipHeight(), 456);
    QVERIFY(qFuzzyCompare(model.verificationProgress(), 0.75));
}

void NodeModelTests::blockSyncActiveFollowsInitializationAndBlockTipState()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::NotifyBlockTipFn block_tip_fn;
    bool initial_block_download{true};

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.is_initial_block_download_fn = [&] { return initial_block_download; };
    node.handle_notify_block_tip_fn = [&](interfaces::Node::NotifyBlockTipFn fn) {
        block_tip_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(block_tip_fn);
    QVERIFY(!model.blockSyncActive());
    QVERIFY(!model.initialSyncComplete());

    QSignalSpy block_sync_spy{&model, &NodeModel::blockSyncActiveChanged};
    QSignalSpy sync_complete_spy{&model, &NodeModel::initialSyncCompleteChanged};
    model.initializeResult(true, interfaces::BlockAndHeaderTipInfo{
        .block_height = 0,
        .block_time = 1'700'000'000,
        .header_height = 100,
        .header_time = GetTime(),
        .verification_progress = 0.25,
    }, initial_block_download, false);

    QCOMPARE(block_sync_spy.count(), 1);
    QVERIFY(model.blockSyncActive());
    QVERIFY(!model.initialSyncComplete());
    QCOMPARE(sync_complete_spy.count(), 0);

    block_tip_fn(SynchronizationState::POST_INIT, interfaces::BlockTip{101, 1'700'000'001, uint256{}}, 0.25);
    QTRY_COMPARE_WITH_TIMEOUT(block_sync_spy.count(), 2, ASYNC_TIMEOUT_MS);
    QVERIFY(!model.blockSyncActive());
    QVERIFY(model.initialSyncComplete());
    QCOMPARE(sync_complete_spy.count(), 1);

    block_tip_fn(SynchronizationState::INIT_DOWNLOAD, interfaces::BlockTip{102, 1'700'000'002, uint256{}}, 0.26);
    QTRY_COMPARE_WITH_TIMEOUT(block_sync_spy.count(), 3, ASYNC_TIMEOUT_MS);
    QVERIFY(model.blockSyncActive());
    QVERIFY(model.initialSyncComplete());
    QCOMPARE(sync_complete_spy.count(), 1);
}

void NodeModelTests::initialSyncCompletionIgnoresVerificationEstimateForGenesis()
{
    MockNode node;
    MempoolState mempool;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.is_initial_block_download_fn = [] { return false; };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QSignalSpy sync_complete_spy{&model, &NodeModel::initialSyncCompleteChanged};

    // A valid genesis-only chain can be complete (for example, regtest), and
    // the verification estimate is not a completion predicate.
    model.initializeResult(true, interfaces::BlockAndHeaderTipInfo{
        .block_height = 0,
        .block_time = 1'700'000'000,
        .header_height = 0,
        .header_time = GetTime(),
        .verification_progress = 0.25,
    });

    QVERIFY(!model.blockSyncActive());
    QVERIFY(model.initialSyncComplete());
    QCOMPARE(sync_complete_spy.count(), 1);
}

void NodeModelTests::initialSyncCompletionWaitsForStartupCatchUpAndLatches()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::NotifyBlockTipFn block_tip_fn;
    interfaces::Node::NotifyHeaderTipFn header_tip_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.is_initial_block_download_fn = [] { return false; };
    node.handle_notify_block_tip_fn = [&](interfaces::Node::NotifyBlockTipFn fn) {
        block_tip_fn = std::move(fn);
        return MakeNoopHandler();
    };
    node.handle_notify_header_tip_fn = [&](interfaces::Node::NotifyHeaderTipFn fn) {
        header_tip_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(block_tip_fn);
    QVERIFY(header_tip_fn);
    QSignalSpy sync_complete_spy{&model, &NodeModel::initialSyncCompleteChanged};

    const int64_t stale_header_time{
        GetTime() - 25 * Params().GetConsensus().nPowTargetSpacing};
    model.initializeResult(true, interfaces::BlockAndHeaderTipInfo{
        .block_height = 313'768,
        .block_time = stale_header_time,
        .header_height = 313'768,
        .header_time = stale_header_time,
        .verification_progress = 0.90,
    });

    // Core can latch out of IBD before connecting to a peer when the saved tip
    // is recent by Core's standard. The stale header still keeps the startup
    // transition pending.
    QVERIFY(!model.blockSyncActive());
    QVERIFY(model.headerSyncActive());
    QVERIFY(!model.initialSyncComplete());
    QCOMPARE(sync_complete_spy.count(), 0);

    header_tip_fn(SynchronizationState::POST_INIT,
                  interfaces::BlockTip{313'900, GetTime(), uint256{}},
                  /*presync=*/false);
    QTRY_VERIFY_WITH_TIMEOUT(!model.headerSyncActive(), ASYNC_TIMEOUT_MS);
    QVERIFY(!model.initialSyncComplete());

    block_tip_fn(SynchronizationState::POST_INIT,
                 interfaces::BlockTip{313'899, GetTime(), uint256{}},
                 0.9999);
    QTRY_COMPARE_WITH_TIMEOUT(model.blockTipHeight(), 313'899, ASYNC_TIMEOUT_MS);
    QVERIFY(!model.initialSyncComplete());
    QCOMPARE(sync_complete_spy.count(), 0);

    block_tip_fn(SynchronizationState::POST_INIT,
                 interfaces::BlockTip{313'900, GetTime(), uint256{}},
                 1.0);
    QTRY_VERIFY_WITH_TIMEOUT(model.initialSyncComplete(), ASYNC_TIMEOUT_MS);
    QCOMPARE(sync_complete_spy.count(), 1);

    // A header is normally announced before its block. Once startup sync has
    // completed, that ordinary one-block gap must not regress the clock.
    header_tip_fn(SynchronizationState::POST_INIT,
                  interfaces::BlockTip{313'901, GetTime(), uint256{}},
                  /*presync=*/false);
    block_tip_fn(SynchronizationState::POST_INIT,
                 interfaces::BlockTip{313'901, GetTime(), uint256{}},
                 1.0);
    QTRY_COMPARE_WITH_TIMEOUT(model.blockTipHeight(), 313'901, ASYNC_TIMEOUT_MS);
    QVERIFY(model.initialSyncComplete());
    QCOMPARE(sync_complete_spy.count(), 1);
}

void NodeModelTests::syncCompletionResetsForLargeHeaderGap_data()
{
    QTest::addColumn<bool>("rewind_blocks");
    QTest::newRow("headers-after-sleep") << false;
    QTest::newRow("active-chain-rewind") << true;
}

void NodeModelTests::syncCompletionResetsForLargeHeaderGap()
{
    QFETCH(bool, rewind_blocks);
    MockNode node;
    MempoolState mempool;
    interfaces::Node::NotifyBlockTipFn block_tip_fn;
    interfaces::Node::NotifyHeaderTipFn header_tip_fn;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.is_initial_block_download_fn = [] { return false; };
    node.handle_notify_block_tip_fn = [&](interfaces::Node::NotifyBlockTipFn fn) {
        block_tip_fn = std::move(fn);
        return MakeNoopHandler();
    };
    node.handle_notify_header_tip_fn = [&](interfaces::Node::NotifyHeaderTipFn fn) {
        header_tip_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(block_tip_fn);
    QVERIFY(header_tip_fn);
    model.initializeResult(true, interfaces::BlockAndHeaderTipInfo{
        .block_height = 10'000,
        .block_time = GetTime(),
        .header_height = 10'000,
        .header_time = GetTime(),
        .verification_progress = 1.0,
    });
    QVERIFY(model.initialSyncComplete());
    QSignalSpy sync_complete_spy{&model, &NodeModel::initialSyncCompleteChanged};

    for (const int gap : {1, 24, 25, 200}) {
        if (rewind_blocks) {
            block_tip_fn(SynchronizationState::POST_INIT,
                         interfaces::BlockTip{10'000 - gap, GetTime(), uint256{}}, 0.9999);
        } else {
            header_tip_fn(SynchronizationState::POST_INIT,
                          interfaces::BlockTip{10'000 + gap, GetTime(), uint256{}}, /*presync=*/false);
        }
        if (rewind_blocks) QTRY_COMPARE_WITH_TIMEOUT(model.blockTipHeight(), 10'000 - gap, ASYNC_TIMEOUT_MS);
        else QTRY_COMPARE_WITH_TIMEOUT(InformationValue(model, QStringLiteral("Header height")), QString::number(10'000 + gap), ASYNC_TIMEOUT_MS);
        QVERIFY(!model.blockSyncActive());
        QCOMPARE(model.initialSyncComplete(), gap <= 24);
        QCOMPARE(sync_complete_spy.count(), gap <= 24 ? 0 : 1);
    }

    // After resuming sync, stay there even inside the hysteresis threshold.
    // Completion requires reaching the best known header again.
    const int header_height{rewind_blocks ? 10'000 : 10'200};
    for (const int gap : {24, 1, 0}) {
        block_tip_fn(SynchronizationState::POST_INIT,
                     interfaces::BlockTip{header_height - gap, GetTime(), uint256{}}, 0.9999);
        QTRY_COMPARE_WITH_TIMEOUT(model.blockTipHeight(), header_height - gap, ASYNC_TIMEOUT_MS);
        QCOMPARE(model.initialSyncComplete(), gap == 0);
        QCOMPARE(sync_complete_spy.count(), gap == 0 ? 2 : 1);
    }
}

void NodeModelTests::coalescedTipsDoNotLatchCompletionFromIntermediateHeights()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    std::mutex cb_mutex;
    interfaces::Node::NotifyBlockTipFn block_tip;
    interfaces::Node::NotifyHeaderTipFn header_tip;
    node.handle_notify_block_tip_fn = [&](interfaces::Node::NotifyBlockTipFn callback) {
        std::lock_guard lock(cb_mutex);
        block_tip = std::move(callback);
        return MakeNoopHandler();
    };
    node.handle_notify_header_tip_fn = [&](interfaces::Node::NotifyHeaderTipFn callback) {
        std::lock_guard lock(cb_mutex);
        header_tip = std::move(callback);
        return MakeNoopHandler();
    };
    TestNodeSession ts{node};
    NodeModel model{ts.session, false};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    interfaces::Node::NotifyBlockTipFn block_tip_cb;
    interfaces::Node::NotifyHeaderTipFn header_tip_cb;
    QTRY_VERIFY_WITH_TIMEOUT([&] {
        std::lock_guard lock(cb_mutex);
        if (!block_tip || !header_tip) return false;
        block_tip_cb = block_tip;
        header_tip_cb = header_tip;
        return true;
    }(), ASYNC_TIMEOUT_MS);
    const auto now = GetTime();
    model.initializeResult(true, interfaces::BlockAndHeaderTipInfo{
        .block_height = 100, .block_time = now,
        .header_height = 100, .header_time = now,
        .verification_progress = 1.0,
    }, false, false);
    QVERIFY(model.initialSyncComplete());

    header_tip_cb(SynchronizationState::POST_INIT, interfaces::BlockTip{200, now, uint256{1}}, false);
    QTRY_VERIFY_WITH_TIMEOUT(!model.initialSyncComplete(), ASYNC_TIMEOUT_MS);
    QSignalSpy completion{&model, &NodeModel::initialSyncCompleteChanged};

    // Both callbacks precede the next GUI publication. The shorter replacement
    // chain remains one block behind its best header. Applying header 91 while
    // block 100 is still cached must not latch completion for the final 90/91.
    block_tip_cb(SynchronizationState::POST_INIT, interfaces::BlockTip{90, now, uint256{2}}, 0.9);
    header_tip_cb(SynchronizationState::POST_INIT, interfaces::BlockTip{91, now, uint256{3}}, false);
    QTRY_COMPARE_WITH_TIMEOUT(model.blockTipHeight(), 90, ASYNC_TIMEOUT_MS);
    QCOMPARE(InformationValue(model, QStringLiteral("Header height")), QStringLiteral("91"));
    QVERIFY(!model.initialSyncComplete());
    QCOMPARE(completion.count(), 0);

    block_tip_cb(SynchronizationState::POST_INIT, interfaces::BlockTip{91, now, uint256{3}}, 1.0);
    QTRY_VERIFY_WITH_TIMEOUT(model.initialSyncComplete(), ASYNC_TIMEOUT_MS);
    QCOMPARE(completion.count(), 1);
}

void NodeModelTests::alertNotificationsRefreshWarningList()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::NotifyAlertChangedFn alert_changed_fn;
    std::mutex warnings_mutex;
    bilingual_str warnings{Untranslated("")};

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.get_warnings_fn = [&] { std::lock_guard lock{warnings_mutex}; return warnings; };
    node.handle_notify_alert_changed_fn = [&](interfaces::Node::NotifyAlertChangedFn fn) {
        alert_changed_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(alert_changed_fn);
    QVERIFY(!model.hasWarnings());

    QSignalSpy warnings_spy{&model, &NodeModel::warningsChanged};
    { std::lock_guard lock{warnings_mutex}; warnings = bilingual_str{"first<hr />second", "translated first<hr />translated second"}; }
    alert_changed_fn();

    QTRY_COMPARE_WITH_TIMEOUT(warnings_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QCOMPARE(model.warningList(), QStringList({QStringLiteral("translated first"), QStringLiteral("translated second")}));
    QCOMPARE(model.warnings(), QStringLiteral("translated first<hr />translated second"));
    QVERIFY(model.hasWarnings());
}

void NodeModelTests::headerTipNotificationsExposeHeaderSyncProgress()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::NotifyHeaderTipFn header_tip_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.handle_notify_header_tip_fn = [&](interfaces::Node::NotifyHeaderTipFn fn) {
        header_tip_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(header_tip_fn);

    QSignalSpy header_spy{&model, &NodeModel::headerSyncChanged};
    QSignalSpy block_sync_spy{&model, &NodeModel::blockSyncActiveChanged};
    const int height{100};
    const int64_t block_time{GetTime() - 100 * Params().GetConsensus().nPowTargetSpacing};
    header_tip_fn(SynchronizationState::INIT_DOWNLOAD, interfaces::BlockTip{height, block_time, uint256{}}, /*presync=*/true);

    QTRY_COMPARE_WITH_TIMEOUT(header_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QCOMPARE(block_sync_spy.count(), 0);
    QVERIFY(model.headerSyncActive());
    QVERIFY(model.headerPresync());
    QVERIFY(model.headerSyncProgress() > 0.45);
    QVERIFY(model.headerSyncProgress() < 0.55);
    QVERIFY(!model.blockSyncActive());
}

void NodeModelTests::startupWarningsAreShownOnceAndDoNotBecomeCurrentWarnings()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::MessageBoxFn message_box_fn;
    interfaces::Node::NotifyAlertChangedFn alert_changed_fn;
    std::mutex warnings_mutex;
    bilingual_str warnings{"network warning", "Translated network warning"};

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.get_warnings_fn = [&] { std::lock_guard lock{warnings_mutex}; return warnings; };
    node.handle_notify_alert_changed_fn = [&](interfaces::Node::NotifyAlertChangedFn fn) {
        alert_changed_fn = std::move(fn);
        return MakeNoopHandler();
    };
    node.handle_message_box_fn = [&](interfaces::Node::MessageBoxFn fn) {
        message_box_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    model.addStartupWarnings({QStringLiteral("Translated early startup warning")});
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(alert_changed_fn);
    QVERIFY(message_box_fn);

    QSignalSpy runtime_dialog_spy{&model, &NodeModel::runtimeDialogChanged};
    message_box_fn(
        bilingual_str{"Startup warning", "Translated startup warning"},
        CClientUIInterface::MSG_WARNING);
    QCOMPARE(runtime_dialog_spy.count(), 0);

    model.initializeResult(true, {});

    QCOMPARE(runtime_dialog_spy.count(), 1);
    QVERIFY(model.runtimeDialogVisible());
    QCOMPARE(model.runtimeDialogTitle(), QStringLiteral("Warning"));
    QCOMPARE(model.runtimeDialogMessage(), QStringLiteral("Translated early startup warning\n\nTranslated startup warning"));
    QCOMPARE(model.runtimeDialogButtons(), static_cast<unsigned int>(CClientUIInterface::BTN_OK));

    QTRY_COMPARE_WITH_TIMEOUT(model.warningList(), QStringList({QStringLiteral("Translated network warning")}), ASYNC_TIMEOUT_MS);
    QVERIFY(model.hasWarnings());
    QVERIFY(model.startupError().isEmpty());

    model.answerRuntimeDialog(CClientUIInterface::BTN_OK);
    QCOMPARE(runtime_dialog_spy.count(), 2);
    QVERIFY(!model.runtimeDialogVisible());

    QSignalSpy warnings_spy{&model, &NodeModel::warningsChanged};
    { std::lock_guard lock{warnings_mutex}; warnings = Untranslated(""); }
    alert_changed_fn();

    QTRY_COMPARE_WITH_TIMEOUT(warnings_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QCOMPARE(model.warningList(), QStringList());
    QVERIFY(!model.hasWarnings());
}

void NodeModelTests::runtimeMessageHandlerOpensAfterInitialization()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::MessageBoxFn message_box_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.handle_message_box_fn = [&](interfaces::Node::MessageBoxFn fn) {
        message_box_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(message_box_fn);
    model.initializeResult(true, {});

    std::atomic<bool> finished{false};
    int prompt_count{0};
    QObject::connect(&model, &NodeModel::runtimeDialogChanged, &model, [&] {
        if (!model.runtimeDialogVisible()) return;
        ++prompt_count;
        QCOMPARE(model.runtimeDialogTitle(), QStringLiteral("Error"));
        QCOMPARE(model.runtimeDialogMessage(), QStringLiteral("Translated runtime error"));
        QCOMPARE(model.runtimeDialogButtons(), static_cast<unsigned int>(CClientUIInterface::BTN_OK));
        QTimer::singleShot(0, &model, [&model] {
            model.answerRuntimeDialog(CClientUIInterface::BTN_OK);
        });
    });

    std::thread worker([&] {
        message_box_fn(
            bilingual_str{"Runtime error", "Translated runtime error"},
            CClientUIInterface::MSG_ERROR);
        finished = true;
    });

    QTRY_VERIFY_WITH_TIMEOUT(finished.load(), ASYNC_TIMEOUT_MS);
    worker.join();

    QCOMPARE(prompt_count, 1);
    QVERIFY(!model.runtimeDialogVisible());
}

void NodeModelTests::runtimeQuestionHandlerBlocksForAnswerAndReturnsResult()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::QuestionFn question_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.handle_question_fn = [&](interfaces::Node::QuestionFn fn) {
        question_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(question_fn);

    std::atomic<bool> result{false};
    std::atomic<bool> finished{false};
    int prompt_count{0};
    QObject::connect(&model, &NodeModel::runtimeDialogChanged, &model, [&] {
        if (!model.runtimeDialogVisible()) return;
        ++prompt_count;
        QCOMPARE(model.runtimeDialogTitle(), QStringLiteral("Error"));
        QCOMPARE(model.runtimeDialogMessage(), QStringLiteral("Translated rebuild?"));
        QCOMPARE(model.runtimeDialogButtons(), static_cast<unsigned int>(CClientUIInterface::BTN_OK | CClientUIInterface::BTN_ABORT));
        QVERIFY(model.runtimeDialogQuestion());
        QTimer::singleShot(0, &model, [&model] {
            model.answerRuntimeDialog(CClientUIInterface::BTN_OK);
        });
    });

    std::thread worker([&] {
        result = question_fn(
            bilingual_str{"Rebuild?", "Translated rebuild?"},
            "Non interactive",
            CClientUIInterface::MSG_ERROR | CClientUIInterface::BTN_ABORT);
        finished = true;
    });

    QTRY_VERIFY_WITH_TIMEOUT(finished.load(), ASYNC_TIMEOUT_MS);
    worker.join();

    QCOMPARE(prompt_count, 1);
    QVERIFY(result.load());
    QVERIFY(!model.runtimeDialogVisible());
}

void NodeModelTests::runtimeStartupQuestionFailureLetsInitializeResultRequestShutdown()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::QuestionFn question_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.handle_question_fn = [&](interfaces::Node::QuestionFn fn) {
        question_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(question_fn);

    QSignalSpy shutdown_spy{&model, &NodeModel::requestedShutdown};
    QSignalSpy faulted_spy{&model, &NodeModel::errorStateChanged};
    QSignalSpy startup_error_spy{&model, &NodeModel::startupErrorChanged};
    QSignalSpy initialized_spy{&model, &NodeModel::nodeInitialized};

    std::atomic<bool> result{true};
    std::atomic<bool> finished{false};
    int prompt_count{0};
    QObject::connect(&model, &NodeModel::runtimeDialogChanged, &model, [&] {
        if (!model.runtimeDialogVisible()) return;
        ++prompt_count;
        QCOMPARE(model.runtimeDialogMessage(), QStringLiteral("Translated rebuild?"));
        QCOMPARE(model.runtimeDialogButtons(), static_cast<unsigned int>(CClientUIInterface::BTN_OK | CClientUIInterface::BTN_ABORT));
        QTimer::singleShot(0, &model, [&model] {
            model.answerRuntimeDialog(CClientUIInterface::BTN_ABORT);
        });
    });

    std::thread worker([&] {
        result = question_fn(
            bilingual_str{"Rebuild?", "Translated rebuild?"},
            "Non interactive",
            CClientUIInterface::MSG_ERROR | CClientUIInterface::BTN_ABORT);
        finished = true;
    });

    QTRY_VERIFY_WITH_TIMEOUT(finished.load(), ASYNC_TIMEOUT_MS);
    worker.join();

    QCOMPARE(prompt_count, 1);
    QVERIFY(!result.load());
    QCOMPARE(shutdown_spy.count(), 0);
    QVERIFY(!model.runtimeDialogVisible());

    model.initializeResult(false, {});
    QCOMPARE(shutdown_spy.count(), 1);
    QCOMPARE(initialized_spy.count(), 1);
    QCOMPARE(faulted_spy.count(), 0);
    QCOMPARE(startup_error_spy.count(), 0);
    QVERIFY(!model.errorState());
    QVERIFY(model.startupError().isEmpty());
}

void NodeModelTests::runtimeStartupErrorDialogLetsInitializeResultRequestShutdown()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::MessageBoxFn message_box_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.handle_message_box_fn = [&](interfaces::Node::MessageBoxFn fn) {
        message_box_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(message_box_fn);

    QSignalSpy shutdown_spy{&model, &NodeModel::requestedShutdown};
    QSignalSpy faulted_spy{&model, &NodeModel::errorStateChanged};
    QSignalSpy startup_error_spy{&model, &NodeModel::startupErrorChanged};
    QSignalSpy initialized_spy{&model, &NodeModel::nodeInitialized};

    std::atomic<bool> finished{false};
    int prompt_count{0};
    QObject::connect(&model, &NodeModel::runtimeDialogChanged, &model, [&] {
        if (!model.runtimeDialogVisible()) return;
        ++prompt_count;
        QCOMPARE(model.runtimeDialogTitle(), QStringLiteral("Error"));
        QCOMPARE(model.runtimeDialogMessage(), QStringLiteral("Translated failed to initialize"));
        QCOMPARE(model.runtimeDialogButtons(), static_cast<unsigned int>(CClientUIInterface::BTN_OK));
        QTimer::singleShot(0, &model, [&model] {
            model.answerRuntimeDialog(CClientUIInterface::BTN_OK);
        });
    });

    std::thread worker([&] {
        message_box_fn(
            bilingual_str{"Failed to initialize", "Translated failed to initialize"},
            CClientUIInterface::MSG_ERROR);
        finished = true;
    });

    QTRY_VERIFY_WITH_TIMEOUT(finished.load(), ASYNC_TIMEOUT_MS);
    worker.join();

    QCOMPARE(prompt_count, 1);
    QCOMPARE(shutdown_spy.count(), 0);
    QVERIFY(!model.runtimeDialogVisible());

    model.initializeResult(false, {});
    QCOMPARE(shutdown_spy.count(), 1);
    QCOMPARE(initialized_spy.count(), 1);
    QCOMPARE(faulted_spy.count(), 0);
    QCOMPARE(startup_error_spy.count(), 0);
    QVERIFY(!model.errorState());
    QVERIFY(model.startupError().isEmpty());
}

void NodeModelTests::runtimeDialogDefaultsToOkWhenNoButtonsAreSpecified()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::MessageBoxFn message_box_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.handle_message_box_fn = [&](interfaces::Node::MessageBoxFn fn) {
        message_box_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(message_box_fn);
    model.initializeResult(true, {});

    std::atomic<bool> finished{false};
    QObject::connect(&model, &NodeModel::runtimeDialogChanged, &model, [&] {
        if (!model.runtimeDialogVisible()) return;
        QCOMPARE(model.runtimeDialogButtons(), static_cast<unsigned int>(CClientUIInterface::BTN_OK));
        QTimer::singleShot(0, &model, [&model] {
            model.answerRuntimeDialog(CClientUIInterface::BTN_OK);
        });
    });

    std::thread worker([&] {
        message_box_fn(
            bilingual_str{"Information", "Translated information"},
            CClientUIInterface::ICON_INFORMATION | CClientUIInterface::MODAL);
        finished = true;
    });

    QTRY_VERIFY_WITH_TIMEOUT(finished.load(), ASYNC_TIMEOUT_MS);
    worker.join();

    QVERIFY(!model.runtimeDialogVisible());
}

void NodeModelTests::runtimeDialogExposesFullCoreButtonMask()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::MessageBoxFn message_box_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.handle_message_box_fn = [&](interfaces::Node::MessageBoxFn fn) {
        message_box_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(message_box_fn);
    model.initializeResult(true, {});

    const unsigned int full_button_mask{CClientUIInterface::BTN_MASK};
    std::atomic<bool> finished{false};
    QObject::connect(&model, &NodeModel::runtimeDialogChanged, &model, [&] {
        if (!model.runtimeDialogVisible()) return;
        QCOMPARE(model.runtimeDialogButtons(), full_button_mask);
        QVERIFY(model.runtimeDialogButtons() & CClientUIInterface::BTN_IGNORE);
        QVERIFY(model.runtimeDialogButtons() & CClientUIInterface::BTN_HELP);
        QVERIFY(model.runtimeDialogButtons() & CClientUIInterface::BTN_RESET);
        QTimer::singleShot(0, &model, [&model] {
            model.answerRuntimeDialog(CClientUIInterface::BTN_RESET);
        });
    });

    std::thread worker([&] {
        message_box_fn(
            bilingual_str{"Full button mask", "Translated full button mask"},
            CClientUIInterface::ICON_WARNING | CClientUIInterface::MODAL | full_button_mask);
        finished = true;
    });

    QTRY_VERIFY_WITH_TIMEOUT(finished.load(), ASYNC_TIMEOUT_MS);
    worker.join();

    QVERIFY(!model.runtimeDialogVisible());
}

void NodeModelTests::runtimeBlockingDialogsAreQueued()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::QuestionFn question_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.handle_question_fn = [&](interfaces::Node::QuestionFn fn) {
        question_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(question_fn);
    model.initializeResult(true, {});

    QStringList prompts;
    bool first_result{false};
    bool second_result{true};

    QObject::connect(&model, &NodeModel::runtimeDialogChanged, &model, [&] {
        if (!model.runtimeDialogVisible()) return;

        prompts.push_back(model.runtimeDialogMessage());
        if (model.runtimeDialogMessage() == QStringLiteral("Translated first?")) {
            QTimer::singleShot(0, &model, [&model] {
                model.answerRuntimeDialog(CClientUIInterface::BTN_OK);
            });
            second_result = question_fn(
                bilingual_str{"Second?", "Translated second?"},
                "Non interactive",
                CClientUIInterface::MSG_ERROR | CClientUIInterface::BTN_ABORT);
        } else if (model.runtimeDialogMessage() == QStringLiteral("Translated second?")) {
            QTimer::singleShot(0, &model, [&model] {
                model.answerRuntimeDialog(CClientUIInterface::BTN_ABORT);
            });
        }
    });

    first_result = question_fn(
        bilingual_str{"First?", "Translated first?"},
        "Non interactive",
        CClientUIInterface::MSG_ERROR | CClientUIInterface::BTN_ABORT);

    QCOMPARE(prompts, QStringList({QStringLiteral("Translated first?"), QStringLiteral("Translated second?")}));
    QVERIFY(first_result);
    QVERIFY(!second_result);
    QVERIFY(!model.runtimeDialogVisible());
}

void NodeModelTests::runtimeNonBlockingDialogsAreQueued()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::MessageBoxFn message_box_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.handle_message_box_fn = [&](interfaces::Node::MessageBoxFn fn) {
        message_box_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(message_box_fn);
    model.initializeResult(true, {});

    QSignalSpy runtime_dialog_spy{&model, &NodeModel::runtimeDialogChanged};
    message_box_fn(
        bilingual_str{"First", "Translated first"},
        CClientUIInterface::ICON_INFORMATION);
    QCOMPARE(runtime_dialog_spy.count(), 1);
    QVERIFY(model.runtimeDialogVisible());
    QCOMPARE(model.runtimeDialogMessage(), QStringLiteral("Translated first"));

    message_box_fn(
        bilingual_str{"Second", "Translated second"},
        CClientUIInterface::ICON_WARNING);
    QCOMPARE(runtime_dialog_spy.count(), 1);
    QVERIFY(model.runtimeDialogVisible());
    QCOMPARE(model.runtimeDialogMessage(), QStringLiteral("Translated first"));

    model.answerRuntimeDialog(CClientUIInterface::BTN_OK);
    QCOMPARE(runtime_dialog_spy.count(), 2);
    QVERIFY(model.runtimeDialogVisible());
    QCOMPARE(model.runtimeDialogMessage(), QStringLiteral("Translated second"));

    model.answerRuntimeDialog(CClientUIInterface::BTN_OK);
    QCOMPARE(runtime_dialog_spy.count(), 3);
    QVERIFY(!model.runtimeDialogVisible());
}

void NodeModelTests::initializeFailureShowsStartupWarningsWithoutMakingThemCurrentWarnings()
{
    MockNode node;
    MempoolState mempool;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.get_warnings_fn = [] { return bilingual_str{"pre-release warning", "Translated pre-release warning"}; };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    model.addStartupWarnings({QStringLiteral("Translated startup warning")});
    WaitForInitialMempoolRefresh(mempool);

    QSignalSpy faulted_spy{&model, &NodeModel::errorStateChanged};
    QSignalSpy startup_error_spy{&model, &NodeModel::startupErrorChanged};
    model.initializeResult(false, {});

    QCOMPARE(faulted_spy.count(), 1);
    QCOMPARE(startup_error_spy.count(), 1);
    QVERIFY(model.errorState());
    QTRY_COMPARE_WITH_TIMEOUT(model.warningList(), QStringList({QStringLiteral("Translated pre-release warning")}), ASYNC_TIMEOUT_MS);
    QCOMPARE(model.startupError(), QStringLiteral("Startup warnings:\nTranslated startup warning\n\nNode initialization failed."));
}

void NodeModelTests::initializeFailureUsesNodeErrorMessages()
{
    MockNode node;
    MempoolState mempool;
    interfaces::Node::MessageBoxFn message_box_fn;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.get_warnings_fn = [] { return bilingual_str{"pre-release warning", "Translated pre-release warning"}; };
    node.handle_message_box_fn = [&](interfaces::Node::MessageBoxFn fn) {
        message_box_fn = std::move(fn);
        return MakeNoopHandler();
    };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    QVERIFY(message_box_fn);

    QSignalSpy runtime_dialog_spy{&model, &NodeModel::runtimeDialogChanged};

    std::atomic<bool> finished{false};
    std::thread worker([&] {
        message_box_fn(
            bilingual_str{"Unable to bind original", "Translated unable to bind"},
            CClientUIInterface::ICON_ERROR);
        message_box_fn(
            bilingual_str{"Failed to listen original", "Translated failed to listen"},
            CClientUIInterface::ICON_ERROR);
        finished = true;
    });

    QTRY_VERIFY_WITH_TIMEOUT(finished.load(), ASYNC_TIMEOUT_MS);
    worker.join();
    QCoreApplication::processEvents(QEventLoop::AllEvents, ASYNC_TIMEOUT_MS);
    QCOMPARE(runtime_dialog_spy.count(), 0);

    QSignalSpy faulted_spy{&model, &NodeModel::errorStateChanged};
    QSignalSpy startup_error_spy{&model, &NodeModel::startupErrorChanged};
    model.initializeResult(false, {});

    QCOMPARE(faulted_spy.count(), 1);
    QCOMPARE(startup_error_spy.count(), 1);
    QVERIFY(model.errorState());
    QTRY_COMPARE_WITH_TIMEOUT(model.warningList(), QStringList({QStringLiteral("Translated pre-release warning")}), ASYNC_TIMEOUT_MS);
    QCOMPARE(model.startupError(), QStringLiteral("Translated unable to bind\n\nTranslated failed to listen"));
}

void NodeModelTests::runawayExceptionSetsFatalStartupError()
{
    MockNode node;
    MempoolState mempool;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    model.handleRunawayException(QStringLiteral("std::runtime_error: boom"));
    QVERIFY(model.errorState());
    QVERIFY(model.fatalException());
    QVERIFY(model.startupError().contains(QStringLiteral("can no longer continue safely")));
    QVERIFY(model.startupError().endsWith(QStringLiteral("std::runtime_error: boom")));
}

void NodeModelTests::fatalExceptionExitsWithoutDraining_data()
{
    QTest::addColumn<QString>("phase");
    QTest::addColumn<bool>("native_quit");
    for (const auto* phase : {"initialize", "interrupt", "shutdown", "unknown", "empty", "pending-poll"}) {
        for (const bool native_quit : {false, true}) {
            const QByteArray tag = QByteArray{phase} + (native_quit ? "-quit" : "-dialog");
            QTest::newRow(tag.constData()) << QString::fromLatin1(phase) << native_quit;
        }
    }
}

void NodeModelTests::fatalExceptionExitsWithoutDraining()
{
    QFETCH(QString, phase);
    QFETCH(bool, native_quit);
    if (!qEnvironmentVariableIsSet("BITCOIN_QML_FATAL_EXCEPTION_CHILD")) {
        QSKIP("Executed by bitcoinqml_fatal_exception_tests in child processes.");
    }
    QCOMPARE(std::atexit([] { std::_Exit(93); }), 0);

    MockNode node;
    ConfigureNodeModelDefaults(node);
    std::atomic_bool core_shutdown{false};
    const auto fail = [&]() -> void {
        core_shutdown = true;
        if (phase == "unknown") throw 42;
        throw std::runtime_error(phase == "empty" ? "" : "fatal test exception");
    };
    node.app_init_main_fn = [&](interfaces::BlockAndHeaderTipInfo*) -> bool { fail(); return false; };
    node.start_shutdown_fn = [&] { if (phase == "interrupt") fail(); };
    node.app_shutdown_fn = [&] { if (phase == "shutdown") fail(); };
    QSemaphore poll_entered, release_poll;
    node.shutdown_requested_fn = [&] {
        if (phase == "pending-poll") {
            poll_entered.release();
            release_poll.acquire();
        }
        return core_shutdown.load();
    };

    const bool backend_ready{false};
    TestNodeSession ts{node};
    NodeModel model{ts.session, backend_ready};
    QmlInitExecutor executor{ts.session};
    QmlShutdownCoordinator coordinator{executor};
    QmlQuitHandler quit_handler;
    connect(&quit_handler, &QmlQuitHandler::quitRequested, &model, &NodeModel::requestShutdown);
    connect(&model, &NodeModel::requestedShutdown, &coordinator, &QmlShutdownCoordinator::requestShutdown);
    connect(&executor, &QmlInitExecutor::runawayException, &model, &NodeModel::handleRunawayException);
    connect(&coordinator, &QmlShutdownCoordinator::finished, this, [] { std::_Exit(86); });

    QSemaphore entered, release;
    ts.pool.post([&] { entered.release(); release.acquire(); });
    if (!entered.tryAcquire(1, 5'000)) std::_Exit(87);
    const auto request_quit = [] {
        QEvent quit{QEvent::Quit};
        QCoreApplication::sendEvent(QCoreApplication::instance(), &quit);
    };
    connect(&model, &NodeModel::startupErrorChanged, this, [&] {
        const QString detail = phase == "unknown" ? QStringLiteral("Unknown exception")
            : phase == "empty" ? QString{} : QStringLiteral("fatal test exception");
        if (!model.fatalException() || !model.errorState()
            || !model.startupError().contains(QStringLiteral("can no longer continue safely"))
            || !model.startupError().contains(detail)) std::_Exit(88);
        // An in-flight poll must not acknowledge the fatal notification when
        // its reply arrives after shutdown polling has been stopped.
        if (phase == "pending-poll") release_poll.release();
        constexpr int acknowledgement_after_shutdown_poll_ms{300};
        QTimer::singleShot(acknowledgement_after_shutdown_poll_ms, this, [&] {
            if (phase == "interrupt" && node.calls.appShutdown.load() != 0) std::_Exit(89);
            std::puts("fatal notification acknowledged");
            std::fflush(stdout);
            if (native_quit) request_quit();
            else model.requestShutdown();
            std::_Exit(90);
        });
    });
    model.startShutdownPolling();
    if (phase == "pending-poll") {
        QTRY_VERIFY_WITH_TIMEOUT(poll_entered.available() > 0, ASYNC_TIMEOUT_MS);
    }
    if (phase == "interrupt" || phase == "shutdown") {
        if (native_quit) request_quit();
        else model.requestShutdown();
    } else {
        executor.initialize();
    }
    QTimer::singleShot(5'000, this, [] { std::_Exit(91); });
    QEventLoop loop;
    loop.exec();
    std::_Exit(92);
}

void NodeModelTests::nodeInformationRowsAvoidChainmanBeforeInitialization()
{
    MockNode node;
    MempoolState mempool;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    node.ExpectNoCalls(node.calls.getHeaderTip);
    node.ExpectNoCalls(node.calls.getNumBlocks);
    node.ExpectNoCalls(node.calls.getLastBlockTime);
    node.ExpectNoCalls(node.calls.getNetLocalAddresses);
    node.ExpectNoCalls(node.calls.getNetworkActive);

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    const QVariantList rows = model.nodeInformationRows();
    QVERIFY(!rows.empty());

    bool saw_unknown_network_active{false};
    for (const QVariant& row : rows) {
        const QVariantMap map{row.toMap()};
        saw_unknown_network_active |=
            map.value(QStringLiteral("label")).toString() == QStringLiteral("Network active") &&
            map.value(QStringLiteral("value")).toString() == QStringLiteral("Unknown");
    }
    QVERIFY(saw_unknown_network_active);
}

void NodeModelTests::nodeInformationRowsExposeDiagnostics()
{
    MockNode node;
    MempoolState mempool;
    PeerCountState peers;

    peers.total = 3;
    peers.inbound = 1;
    peers.outbound = 2;

    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    ConfigurePeerCountGetters(node, peers);
    node.get_num_blocks_fn = [] { return 321; };
    node.get_header_tip_fn = [](int& height, int64_t& block_time) {
        height = 333;
        block_time = 1'700'000'333;
        return true;
    };
    node.get_last_block_time_fn = [] { return int64_t{1'700'000'321}; };
    node.get_network_active_fn = [] { return true; };
    node.get_net_local_addresses_fn = [] { return std::map<CNetAddr, LocalServiceInfo>{}; };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);
    model.initializeResult(true, interfaces::BlockAndHeaderTipInfo{
        .block_height = 320,
        .block_time = 1'700'000'321,
        .header_height = 333,
        .header_time = 1'700'000'333,
        .verification_progress = 0.5,
    });

    QTRY_COMPARE_WITH_TIMEOUT(model.numPeers(), 3, ASYNC_TIMEOUT_MS);
    const QVariantList rows = model.nodeInformationRows();
    QVERIFY(!rows.empty());

    bool saw_peer_counts{false};
    for (const QVariant& row : rows) {
        const QVariantMap map{row.toMap()};
        const QString value{map.value(QStringLiteral("value")).toString()};
        saw_peer_counts |= value == QStringLiteral("3 total (1 inbound, 2 outbound)");
    }
    QTRY_VERIFY_WITH_TIMEOUT(InformationValue(model, QStringLiteral("Network active")) == QStringLiteral("Yes"), ASYNC_TIMEOUT_MS);
    QVERIFY(saw_peer_counts);
}

void NodeModelTests::initEmitsRequestedInitialize()
{
    MockNode node;
    ConfigureNodeModelDefaults(node);
    TestNodeSession ts{node};
    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });

    QSignalSpy spy{&model, &NodeModel::requestedInitialize};
    model.startNodeInitializionThread();
    QCOMPARE(spy.count(), 1);
}

void NodeModelTests::initGuardBlocksSecondEmission()
{
    MockNode node;
    ConfigureNodeModelDefaults(node);
    TestNodeSession ts{node};
    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });

    QSignalSpy spy{&model, &NodeModel::requestedInitialize};
    model.startNodeInitializionThread();
    model.startNodeInitializionThread();
    QCOMPARE(spy.count(), 1);
}

void NodeModelTests::shutdownPollingOnlyRequestsLifecycleControl()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    node.shutdown_requested_fn = [] { return true; };

    TestNodeSession ts{node};

    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    WaitForInitialMempoolRefresh(mempool);

    QSignalSpy shutdown_spy{&model, &NodeModel::requestedShutdown};
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    node.ExpectExactly(node.calls.startShutdown, 0);

    model.startShutdownPolling();

    QTRY_COMPARE_WITH_TIMEOUT(shutdown_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QCOMPARE(node.calls.startShutdown.load(), 0);

    model.requestShutdown();
    QCOMPARE(shutdown_spy.count(), 1);
}


void NodeModelTests::latestNotificationsSurviveStaleInitializationAndReorg()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    std::mutex cb_mutex;
    interfaces::Node::NotifyBlockTipFn block;
    interfaces::Node::NotifyHeaderTipFn header;
    node.handle_notify_block_tip_fn = [&](interfaces::Node::NotifyBlockTipFn callback) {
        std::lock_guard lock(cb_mutex);
        block = std::move(callback);
        return MakeNoopHandler();
    };
    node.handle_notify_header_tip_fn = [&](interfaces::Node::NotifyHeaderTipFn callback) {
        std::lock_guard lock(cb_mutex);
        header = std::move(callback);
        return MakeNoopHandler();
    };
    TestNodeSession ts{node};
    NodeModel model{ts.session, false};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    interfaces::Node::NotifyBlockTipFn block_cb;
    interfaces::Node::NotifyHeaderTipFn header_cb;
    QTRY_VERIFY_WITH_TIMEOUT([&] {
        std::lock_guard lock(cb_mutex);
        if (!block || !header) return false;
        block_cb = block;
        header_cb = header;
        return true;
    }(), ASYNC_TIMEOUT_MS);
    const auto now = GetTime();
    block_cb(SynchronizationState::POST_INIT, interfaces::BlockTip{200, now, uint256{1}}, 0.9);
    header_cb(SynchronizationState::POST_INIT, interfaces::BlockTip{200, now, uint256{1}}, false);
    model.initializeResult(true, interfaces::BlockAndHeaderTipInfo{
        .block_height = 100, .block_time = now - 100,
        .header_height = 100, .header_time = now - 100,
        .verification_progress = 0.1,
    }, true, false);
    QCOMPARE(model.blockTipHeight(), 200);
    QCOMPARE(model.verificationProgress(), 0.9);
    QVERIFY(!model.blockSyncActive());
    QCOMPARE(InformationValue(model, QStringLiteral("Header height")), QStringLiteral("200"));
    QSignalSpy times{&model, &NodeModel::blockTipTimeChanged};
    for (int id = 2; id < 10'002; ++id) {
        block_cb(SynchronizationState::INIT_DOWNLOAD, interfaces::BlockTip{200, now + id, uint256{static_cast<uint8_t>(id)}}, 0.8);
    }
    block_cb(SynchronizationState::POST_INIT, interfaces::BlockTip{199, now + 10, uint256{10}}, 0.7);
    QTRY_COMPARE_WITH_TIMEOUT(model.blockTipHeight(), 199, ASYNC_TIMEOUT_MS);
    QCOMPARE(times.count(), 1);
    QCOMPARE(times.at(0).at(0).toLongLong(), now + 10);
    QCOMPARE(model.verificationProgress(), 0.7);
    QVERIFY(!model.blockSyncActive());
    model.initializeResult(true, {}, true, false);
    QCOMPARE(model.blockTipHeight(), 199);
    QCOMPARE(model.verificationProgress(), 0.7);
    QVERIFY(!model.blockSyncActive());
    QCOMPARE(node.calls.isInitialBlockDownload.load(), 0);
    QCOMPARE(node.calls.shutdownRequested.load(), 0);
}


void NodeModelTests::caughtUpInitializationClearsEarlierInitialDownloadNotification()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    std::mutex cb_mutex;
    interfaces::Node::NotifyBlockTipFn block;
    node.handle_notify_block_tip_fn = [&](interfaces::Node::NotifyBlockTipFn callback) {
        std::lock_guard lock(cb_mutex);
        block = std::move(callback);
        return MakeNoopHandler();
    };
    TestNodeSession ts{node};
    NodeModel model{ts.session, false};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    interfaces::Node::NotifyBlockTipFn block_cb;
    QTRY_VERIFY_WITH_TIMEOUT([&] {
        std::lock_guard lock(cb_mutex);
        if (!block) return false;
        block_cb = block;
        return true;
    }(), ASYNC_TIMEOUT_MS);
    const auto now = GetTime();
    // LoadChainTip reports INIT_DOWNLOAD even when the existing chain is caught up.
    block_cb(SynchronizationState::INIT_DOWNLOAD, interfaces::BlockTip{200, now, uint256{1}}, 1.0);
    model.initializeResult(true, interfaces::BlockAndHeaderTipInfo{
        .block_height = 200, .block_time = now,
        .header_height = 200, .header_time = now,
        .verification_progress = 1.0,
    }, false, false);
    QCOMPARE(model.blockTipHeight(), 200);
    QVERIFY(!model.blockSyncActive());
    QVERIFY(model.initialSyncComplete());
    QCOMPARE(node.calls.isInitialBlockDownload.load(), 0);
    QCOMPARE(node.calls.shutdownRequested.load(), 0);
}

void NodeModelTests::networkCommandsCoalesceDesiredStateWithoutBlockingGui()
{
    struct NetworkNode final : MockNode {
        std::function<void(bool)> set_active;
        void setNetworkActive(bool active) override { set_active(active); }
    } node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    QSemaphore entered;
    QSemaphore release;
    std::atomic_bool active{true};
    std::atomic_bool off_gui{true};
    std::atomic_int commands{0};
    std::vector<bool> requested_states;
    const auto gui_thread = QThread::currentThread();
    node.get_network_active_fn = [&] { return active.load(); };
    node.set_active = [&](bool requested) {
        if (QThread::currentThread() == gui_thread) off_gui = false;
        requested_states.push_back(requested);
        if (++commands == 1) {
            entered.release();
            release.acquire();
        }
        active = requested;
    };
    TestNodeSession ts{node};
    NodeModel model{ts.session, false};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    const auto unblock = qScopeGuard([&] { release.release(); });
    QSignalSpy status_ready{&model, &NodeModel::nodeInformationChanged};
    model.initializeResult(true, {}, false, false);
    QTRY_VERIFY_WITH_TIMEOUT(!status_ready.isEmpty(), ASYNC_TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(InformationValue(model, QStringLiteral("Network active")), QStringLiteral("Yes"), ASYNC_TIMEOUT_MS);
    QSignalSpy pending{&model, &NodeModel::networkActionPendingChanged};
    model.setPause(true);
    QTRY_VERIFY_WITH_TIMEOUT(entered.available() > 0, ASYNC_TIMEOUT_MS);
    QVERIFY(model.networkActionPending());
    for (int i = 0; i < 100; ++i) model.setPause(i % 2 == 0);
    bool heartbeat{false};
    QTimer::singleShot(0, &model, [&] { heartbeat = true; });
    QTRY_VERIFY_WITH_TIMEOUT(heartbeat, ASYNC_TIMEOUT_MS);
    QCOMPARE(commands.load(), 1);
    QCOMPARE(pending.count(), 1);
    release.release();
    QTRY_VERIFY_WITH_TIMEOUT(!model.networkActionPending(), ASYNC_TIMEOUT_MS);
    QCOMPARE(commands.load(), 2);
    QCOMPARE(requested_states, std::vector<bool>({false, true}));
    QCOMPARE(pending.count(), 2);
    QVERIFY(!model.pause());
    QVERIFY(model.networkActionError().isEmpty());
    QVERIFY(off_gui.load());
    model.beginShutdown();
    model.setPause(true);
    QCOMPARE(commands.load(), 2);
}


void NodeModelTests::newerNetworkNotificationSupersedesBlockedCommandResult()
{
    struct NetworkNode final : MockNode {
        std::function<void(bool)> set_active;
        void setNetworkActive(bool active) override { set_active(active); }
    } node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    QSemaphore entered;
    QSemaphore release;
    std::atomic_bool active{true};
    std::atomic_bool gate_next_read{false};
    std::mutex cb_mutex;
    interfaces::Node::NotifyNetworkActiveChangedFn network_changed;
    node.handle_notify_network_active_changed_fn = [&](interfaces::Node::NotifyNetworkActiveChangedFn callback) {
        std::lock_guard lock(cb_mutex);
        network_changed = std::move(callback);
        return MakeNoopHandler();
    };
    node.set_active = [&](bool requested) {
        active = requested;
        gate_next_read = true;
    };
    node.get_network_active_fn = [&] {
        const bool captured = active.load();
        if (gate_next_read.exchange(false)) {
            entered.release();
            release.acquire();
        }
        return captured;
    };
    TestNodeSession ts{node};
    NodeModel model{ts.session, false};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    const auto unblock = qScopeGuard([&] { release.release(); });
    QSignalSpy status_ready{&model, &NodeModel::nodeInformationChanged};
    model.initializeResult(true, {}, false, false);
    QTRY_VERIFY_WITH_TIMEOUT(!status_ready.isEmpty(), ASYNC_TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(InformationValue(model, QStringLiteral("Local addresses")), QStringLiteral("None"), ASYNC_TIMEOUT_MS);
    QCOMPARE(InformationValue(model, QStringLiteral("Network active")), QStringLiteral("Yes"));
    interfaces::Node::NotifyNetworkActiveChangedFn network_changed_cb;
    QTRY_VERIFY_WITH_TIMEOUT([&] {
        std::lock_guard lock(cb_mutex);
        if (!network_changed) return false;
        network_changed_cb = network_changed;
        return true;
    }(), ASYNC_TIMEOUT_MS);
    model.setPause(true);
    QTRY_VERIFY_WITH_TIMEOUT(entered.available() > 0, ASYNC_TIMEOUT_MS);
    QVERIFY(model.networkActionPending());
    // An RPC command resumes networking after this command captured inactive.
    QSignalSpy information{&model, &NodeModel::nodeInformationChanged};
    active = true;
    network_changed_cb(true);
    QTRY_VERIFY_WITH_TIMEOUT(!information.isEmpty(), ASYNC_TIMEOUT_MS);
    QVERIFY(!model.pause());
    release.release();
    QTRY_VERIFY_WITH_TIMEOUT(!model.networkActionPending(), ASYNC_TIMEOUT_MS);
    QVERIFY(!model.pause());
    QCOMPARE(InformationValue(model, QStringLiteral("Network active")), QStringLiteral("Yes"));
    QVERIFY(model.networkActionError().isEmpty());
}


void NodeModelTests::statusNotificationBurstUsesOneFollowupSnapshot()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    QSemaphore entered;
    QSemaphore release;
    std::atomic_int version{0};
    std::atomic_bool off_gui{true};
    const auto gui_thread = QThread::currentThread();
    std::mutex cb_mutex;
    interfaces::Node::NotifyNumConnectionsChangedFn connections_changed;
    interfaces::Node::NotifyAlertChangedFn warnings_changed;
    node.handle_notify_num_connections_changed_fn = [&](interfaces::Node::NotifyNumConnectionsChangedFn callback) {
        std::lock_guard lock(cb_mutex);
        connections_changed = std::move(callback);
        return MakeNoopHandler();
    };
    node.handle_notify_alert_changed_fn = [&](interfaces::Node::NotifyAlertChangedFn callback) {
        std::lock_guard lock(cb_mutex);
        warnings_changed = std::move(callback);
        return MakeNoopHandler();
    };
    node.get_node_count_fn = [&](ConnectionDirection direction) {
        if (QThread::currentThread() == gui_thread) off_gui = false;
        const size_t count = version.load() == 0 ? 1 : (direction == ConnectionDirection::In ? 9 : 4);
        if (node.calls.getNodeCount.load() == 1) {
            entered.release();
            release.acquire();
        }
        return count;
    };
    node.get_warnings_fn = [&] {
        if (QThread::currentThread() == gui_thread) off_gui = false;
        return Untranslated(version.load() == 0 ? "Old warning" : "Latest warning");
    };
    TestNodeSession ts{node};
    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    const auto unblock = qScopeGuard([&] { release.release(); });
    QTRY_VERIFY_WITH_TIMEOUT(entered.available() > 0, ASYNC_TIMEOUT_MS);
    interfaces::Node::NotifyNumConnectionsChangedFn connections_changed_cb;
    interfaces::Node::NotifyAlertChangedFn warnings_changed_cb;
    QTRY_VERIFY_WITH_TIMEOUT([&] {
        std::lock_guard lock(cb_mutex);
        if (!connections_changed || !warnings_changed) return false;
        connections_changed_cb = connections_changed;
        warnings_changed_cb = warnings_changed;
        return true;
    }(), ASYNC_TIMEOUT_MS);
    QCOMPARE(model.numPeers(), 0);
    QVERIFY(model.warnings().isEmpty());
    version = 1;
    for (int notification = 1; notification <= 10'000; ++notification) {
        connections_changed_cb(notification);
        warnings_changed_cb();
    }
    bool heartbeat{false};
    QTimer::singleShot(0, &model, [&] { heartbeat = true; });
    QTRY_VERIFY_WITH_TIMEOUT(heartbeat, ASYNC_TIMEOUT_MS);
    QCoreApplication::sendPostedEvents(&model, QEvent::MetaCall);
    QCOMPARE(node.calls.getNodeCount.load(), 1);
    QCOMPARE(node.calls.getWarnings.load(), 0);
    release.release();
    QTRY_COMPARE_WITH_TIMEOUT(model.numPeers(), 10'000, ASYNC_TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(model.numInboundPeers(), 9, ASYNC_TIMEOUT_MS);
    QCOMPARE(model.numOutboundPeers(), 4);
    QCOMPARE(model.warnings(), QStringLiteral("Latest warning"));
    QCOMPARE(node.calls.getNodeCount.load(), 4);
    QCOMPARE(node.calls.getWarnings.load(), 2);
    QVERIFY(off_gui.load());
}

void NodeModelTests::overlappingStatusNotificationsPublishEachCompletedSnapshot()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    QSemaphore entered;
    QSemaphore release;
    std::atomic_int snapshots{0};
    std::mutex cb_mutex;
    interfaces::Node::NotifyNumConnectionsChangedFn connections_changed;
    interfaces::Node::NotifyAlertChangedFn warnings_changed;
    node.handle_notify_num_connections_changed_fn = [&](interfaces::Node::NotifyNumConnectionsChangedFn callback) {
        std::lock_guard lock(cb_mutex);
        connections_changed = std::move(callback);
        return MakeNoopHandler();
    };
    node.handle_notify_alert_changed_fn = [&](interfaces::Node::NotifyAlertChangedFn callback) {
        std::lock_guard lock(cb_mutex);
        warnings_changed = std::move(callback);
        return MakeNoopHandler();
    };
    node.get_node_count_fn = [&](ConnectionDirection direction) {
        if (direction == ConnectionDirection::In) {
            ++snapshots;
            entered.release();
            release.acquire();
            return static_cast<size_t>(snapshots.load());
        }
        return static_cast<size_t>(2 * snapshots.load());
    };
    node.get_warnings_fn = [&] {
        return Untranslated(QStringLiteral("Status %1").arg(snapshots.load()).toStdString());
    };
    TestNodeSession ts{node};
    NodeModel model{ts.session};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    const auto unblock = qScopeGuard([&] { release.release(5); });
    QTRY_VERIFY_WITH_TIMEOUT(entered.available() > 0, ASYNC_TIMEOUT_MS);
    entered.acquire();
    interfaces::Node::NotifyNumConnectionsChangedFn connections_changed_cb;
    interfaces::Node::NotifyAlertChangedFn warnings_changed_cb;
    QTRY_VERIFY_WITH_TIMEOUT([&] {
        std::lock_guard lock(cb_mutex);
        if (!connections_changed || !warnings_changed) return false;
        connections_changed_cb = connections_changed;
        warnings_changed_cb = warnings_changed;
        return true;
    }(), ASYNC_TIMEOUT_MS);
    for (int completed = 1; completed <= 3; ++completed) {
        // Every query overlaps newer notifications; there is never a quiet
        // interval in which the old implementation would publish a result.
        connections_changed_cb(100 + completed);
        warnings_changed_cb();
        QCoreApplication::sendPostedEvents(&model, QEvent::MetaCall);
        release.release();
        QTRY_VERIFY_WITH_TIMEOUT(entered.available() > 0, ASYNC_TIMEOUT_MS);
        entered.acquire();
        QCOMPARE(model.numInboundPeers(), completed);
        QCOMPARE(model.numOutboundPeers(), 2 * completed);
        QCOMPARE(model.numPeers(), 100 + completed);
        QCOMPARE(model.warnings(), QStringLiteral("Status %1").arg(completed));
        QCOMPARE(snapshots.load(), completed + 1);
    }
    release.release();
    QTRY_COMPARE_WITH_TIMEOUT(model.numInboundPeers(), 4, ASYNC_TIMEOUT_MS);
    QCOMPARE(model.numOutboundPeers(), 8);
    QCOMPARE(model.numPeers(), 103);
    QCOMPARE(model.warnings(), QStringLiteral("Status 4"));
}

void NodeModelTests::networkNotificationSupersedesBlockedStatusSnapshot()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);
    QSemaphore entered;
    QSemaphore release;
    std::atomic_bool active{true};
    std::atomic_int queries{0};
    std::mutex cb_mutex;
    interfaces::Node::NotifyNetworkActiveChangedFn network_changed;
    node.handle_notify_network_active_changed_fn = [&](interfaces::Node::NotifyNetworkActiveChangedFn callback) {
        std::lock_guard lock(cb_mutex);
        network_changed = std::move(callback);
        return MakeNoopHandler();
    };
    node.get_network_active_fn = [&] {
        const bool result = active.load();
        if (++queries == 1) {
            entered.release();
            release.acquire();
        }
        return result;
    };
    TestNodeSession ts{node};
    NodeModel model{ts.session, false};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    const auto unblock = qScopeGuard([&] { release.release(); });
    model.initializeResult(true, {}, false, false);
    QTRY_VERIFY_WITH_TIMEOUT(entered.available() > 0, ASYNC_TIMEOUT_MS);
    interfaces::Node::NotifyNetworkActiveChangedFn network_changed_cb;
    QTRY_VERIFY_WITH_TIMEOUT([&] {
        std::lock_guard lock(cb_mutex);
        if (!network_changed) return false;
        network_changed_cb = network_changed;
        return true;
    }(), ASYNC_TIMEOUT_MS);
    active = false;
    network_changed_cb(false);
    QTRY_VERIFY_WITH_TIMEOUT(model.pause(), ASYNC_TIMEOUT_MS);
    QSignalSpy pause_changes{&model, &NodeModel::pauseChanged};
    release.release();
    QTRY_VERIFY_WITH_TIMEOUT(queries.load() >= 2, ASYNC_TIMEOUT_MS);
    QCoreApplication::processEvents();
    QVERIFY(model.pause());
    QCOMPARE(pause_changes.count(), 0);
}

void NodeModelTests::nodeInformationRowsReadCachedStateWhileStatusRefreshIsBlocked()
{
    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);

    QSemaphore entered;
    QSemaphore release;
    std::atomic_int queries{0};
    node.get_network_active_fn = [&] {
        if (++queries == 2) {
            entered.release();
            release.acquire();
        }
        return true;
    };

    TestNodeSession ts{node};
    NodeModel model{ts.session, false};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    const auto unblock = qScopeGuard([&] { release.release(); });

    model.initializeResult(true, {}, false, false);
    QTRY_COMPARE_WITH_TIMEOUT(queries.load(), 1, ASYNC_TIMEOUT_MS);

    // Trigger a second status refresh that blocks on the worker thread.
    model.setPause(true);
    QTRY_VERIFY_WITH_TIMEOUT(entered.available() > 0, ASYNC_TIMEOUT_MS);

    // nodeInformationRows() must return immediately from cached GUI state without waiting on Core.
    const QVariantList rows = model.nodeInformationRows();
    QVERIFY(!rows.isEmpty());
    QCOMPARE(queries.load(), 2);

    release.release();
}

void NodeModelTests::nodeInformationRowsSurviveInvalidDataDir()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString regtest_blocker = temp_dir.filePath(QStringLiteral("regtest"));
    {
        QFile file{regtest_blocker};
        QVERIFY(file.open(QIODevice::WriteOnly));
    }

    const std::string previous_datadir = gArgs.GetArg("-datadir", "");
    const auto restore_datadir = qScopeGuard([&] {
        if (previous_datadir.empty()) {
            gArgs.ClearArgs();
        } else {
            gArgs.ForceSetArg("-datadir", previous_datadir);
        }
        gArgs.ClearPathCache();
    });

    MockNode node;
    MempoolState mempool;
    ConfigureNodeModelDefaults(node);
    ConfigureMempoolGetters(node, mempool);

    TestNodeSession ts{node};
    NodeModel model{ts.session, false};
    const auto drain = qScopeGuard([&] { DrainNodeModel(model); });
    model.initializeResult(true, {}, false, false);

    // Valid datadir with a regular file at <datadir>/regtest makes
    // GetBlocksDirPath() throw fs::filesystem_error in fs::create_directories().
    gArgs.ForceSetArg("-datadir", temp_dir.path().toStdString());
    gArgs.ClearPathCache();
    QCOMPARE(InformationValue(model, QStringLiteral("Blocks dir")), QStringLiteral("Unknown"));

    // A regular file as -datadir makes GetDataDirNet() return an empty path.
    gArgs.ForceSetArg("-datadir", regtest_blocker.toStdString());
    gArgs.ClearPathCache();
    QCOMPARE(InformationValue(model, QStringLiteral("Datadir")), QStringLiteral("Unknown"));
}

#ifdef BITCOINQML_NO_TEST_MAIN
BITCOINQML_REGISTER_QT_TEST(NodeModelTests)
#else
QTEST_MAIN(NodeModelTests)
#endif
#include "test_nodemodel.moc"
