// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/desktoprequestservice.h>
#include <bitcoin-build-config.h> // IWYU pragma: keep
#include <qml/desktoprequestargs.h>
#include <qml/models/desktoprequestmodel.h>
#ifdef ENABLE_WALLET
#include <qml/models/bitcoinurimodel.h>
#endif
#include <test/mocks/manualexecutionenvironment.h>
#include <test/mocks/manualstartupexecution.h>
#include <test/qt_test_registry.h>
#include <QtTest/QtTest>
#include <QFileOpenEvent>
#include <QScopeGuard>

namespace {
desktoprequest::Input Input(int id, QString value = QStringLiteral("bitcoin:request"))
{
    return {QString::number(id), desktoprequest::Kind::Text, std::move(value), desktoprequest::Origin::Arguments};
}
}
class DesktopRequestTests : public QObject {
    Q_OBJECT
private Q_SLOTS:
    void forwardingSnapshotMergesEarlyInputsWithoutAnAcceptedPrefix()
    {
        desktoprequest::Queue queue;
        QVERIFY(queue.acceptWork({Input(1)}));
        const auto snapshot = queue.prepareForwarding({Input(2), Input(1)});
        QVERIFY(snapshot); QCOMPARE(snapshot.inputs.size(), size_t{2});
        QCOMPARE(snapshot.inputs[0].producer_key, QStringLiteral("1"));
        QCOMPARE(snapshot.inputs[1].producer_key, QStringLiteral("2"));
        QVERIFY(queue.snapshot().phase == desktoprequest::Phase::Forwarding);
        queue.readiness(1, true); QVERIFY(!queue.deliver(10));
        QVERIFY(queue.acceptWork({Input(3)}).error == desktoprequest::Error::Closed);
        QCOMPARE(queue.lookup(QStringLiteral("1"))->inspection, uint64_t{0});
        desktoprequest::Queue full;
        std::vector<desktoprequest::Input> before;
        for (int id = 1; id <= 15; ++id) before.push_back(Input(id));
        QVERIFY(full.acceptWork(before));
        const auto rejected = full.prepareForwarding({Input(16), Input(17)});
        QVERIFY(rejected.error == desktoprequest::Error::Capacity); QVERIFY(rejected.inputs.empty());
        QCOMPARE(full.snapshot().pending, size_t{15}); QVERIFY(!full.lookup(QStringLiteral("16")));
        full.stop(); QVERIFY(full.snapshot().phase == desktoprequest::Phase::Stopped);
        desktoprequest::Queue active;
        QVERIFY(active.acceptWork({Input(1)})); active.readiness(1, true);
        const auto original = active.deliver(5); QVERIFY(original);
        QVERIFY(active.prepareForwarding({Input(2)}).error == desktoprequest::Error::Invalid);
        QVERIFY(active.accepted(original->key, 99));
    }
    void forwardingFenceOrdersEarlierAdmissionsAndRefusesLateCapture()
    {
        ManualStartupExecution transport;
        auto queue = std::make_shared<execution::SerialQueue>(transport.executor().makeQueue(execution::Queue::Utility));
        auto owner = desktoprequest::Service::Create({}, {}, queue); QVERIFY(owner);
        bool early_admitted{false};
        QVERIFY(owner->acceptWork({Input(1)}, [&](auto started) { early_admitted = static_cast<bool>(started); }));
        desktoprequest::ForwardingSnapshot captured;
        QVERIFY(owner->prepareForwarding({Input(2)}, [&](auto snapshot) { captured = std::move(snapshot); }));
        QVERIFY(!owner->acceptWork({Input(3)}, {}));
        QVERIFY(!owner->readiness(1, true));
        transport.drain(); QVERIFY(early_admitted); QVERIFY(captured);
        QCOMPARE(captured.inputs.size(), size_t{2});
        QCOMPARE(captured.inputs.front().producer_key, QStringLiteral("1"));
        QCOMPARE(captured.inputs.back().producer_key, QStringLiteral("2"));
        QVERIFY(owner->stop()); transport.drain(); owner.reset(); transport.drain();
        QVERIFY(transport.quiescent());
    }
    void actualQtFileOpenQueuesBeforeReadinessAndFencesLateEvents()
    {
        ManualStartupExecution commands;
        std::deque<std::function<void()>> gui;
        const auto post = [&](auto turn) { gui.push_back(std::move(turn)); };
        const auto drain = [&] {
            do {
                commands.drain();
                while (!gui.empty()) { auto turn = std::move(gui.front()); gui.pop_front(); turn(); }
            } while (!commands.quiescent());
        };
        DesktopRequestModel model{commands.executor(), post, false};
        const auto finish = qScopeGuard([&] { model.close(); drain(); });
        model.installFileOpenHandler();
        QFileOpenEvent link{QUrl{QStringLiteral("bitcoin:request?amount=1")}};
        QVERIFY(QCoreApplication::sendEvent(QCoreApplication::instance(), &link));
        QCOMPARE(model.pendingCount(), 0); // The event handler does not decide/admit on GUI.
        drain(); QCOMPARE(model.pendingCount(), 1); QVERIFY(!model.canInspect());
        QVERIFY(!model.error().isEmpty()); // Compiled/runtime wallet absence is explicit.
        QFileOpenEvent relative{QStringLiteral("relative-to-a-later-directory.psbt")};
        QVERIFY(QCoreApplication::sendEvent(QCoreApplication::instance(), &relative));
        drain(); QCOMPARE(model.pendingCount(), 1); // Never reinterpret an OS path against a later working directory.
        model.dismiss(); drain(); QCOMPARE(model.pendingCount(), 0);
        QFileOpenEvent invalid{QUrl{}};
        QVERIFY(QCoreApplication::sendEvent(QCoreApplication::instance(), &invalid));
        drain(); QVERIFY(!model.error().isEmpty()); QVERIFY(model.canDismiss());
        model.dismiss(); drain(); QVERIFY(model.error().isEmpty());
        model.close();
        QFileOpenEvent late{QUrl{QStringLiteral("bitcoin:late")}};
        QVERIFY(QCoreApplication::sendEvent(QCoreApplication::instance(), &late));
        drain(); QCOMPARE(model.pendingCount(), 0);
        QVERIFY(model.state() == DesktopRequestModel::State::Stopped);
        QVERIFY(commands.quiescent());
    }
    void actualArgumentsKeepCoreOptionsBeforeRequestsOnly()
    {
        QByteArray executable{"bitcoin-core-app"}, option{"-regtest"}, uri{"bitcoin:request"}, injected{"-platform"};
        char* valid[]{executable.data(), option.data(), uri.data()};
        const auto parsed = desktoprequest::ParseArguments(3, valid, QStringLiteral("process"), QStringLiteral("/captured"));
        QVERIFY(parsed.error.isEmpty()); QCOMPARE(parsed.options_argc, 2);
        QCOMPARE(parsed.requests.size(), size_t{1}); QCOMPARE(parsed.requests.front().value, QStringLiteral("bitcoin:request"));
        char* invalid[]{executable.data(), option.data(), uri.data(), injected.data()};
        const auto refused = desktoprequest::ParseArguments(4, invalid, QStringLiteral("process"), QStringLiteral("/captured"));
        QVERIFY(!refused.error.isEmpty()); QVERIFY(refused.requests.empty());
    }
    void argumentFilesUseCapturedDirectoryAndRejectRemoteAndInvalidUtf8()
    {
        QByteArray executable{"bitcoin-core-app"}, path{"draft.psbt"}, remote{"file://other-host/draft.psbt"}, invalid{1, static_cast<char>(0xff)};
        char* arguments[]{executable.data(), path.data()};
        const auto parsed = desktoprequest::ParseArguments(2, arguments, QStringLiteral("process"), QStringLiteral("/captured"));
        QVERIFY(parsed.error.isEmpty()); QVERIFY(parsed.requests.front().kind == desktoprequest::Kind::File);
        QCOMPARE(parsed.requests.front().value, QStringLiteral("/captured/draft.psbt"));
        arguments[1] = remote.data();
        QVERIFY(!desktoprequest::ParseArguments(2, arguments, QStringLiteral("process"), QStringLiteral("/captured")).error.isEmpty());
        arguments[1] = invalid.data();
        QVERIFY(!desktoprequest::ParseArguments(2, arguments, QStringLiteral("process"), QStringLiteral("/captured")).error.isEmpty());
    }
#ifdef ENABLE_WALLET
    void nativeAdmissionFenceBeatsAHeldReadyProjection_data()
    {
        QTest::addColumn<bool>("hold_factory");
        QTest::newRow("before-domain-handoff") << false;
        QTest::newRow("after-domain-before-gui-factory") << true;
    }
    void nativeAdmissionFenceBeatsAHeldReadyProjection()
    {
        QFETCH(bool, hold_factory);
        ManualStartupExecution commands;
        ManualStartupExecution worker;
        std::deque<std::function<void()>> gui;
        const auto post = [&](auto turn) { gui.push_back(std::move(turn)); };
        const auto drain = [&] {
            do {
                worker.drain();
                commands.drain();
                while (!gui.empty()) { auto turn = std::move(gui.front()); gui.pop_front(); turn(); }
            } while (!worker.quiescent() || !commands.quiescent());
        };
        BitcoinUriModel factory; factory.setServices(post, &commands.executor());
        DesktopRequestModel model{worker.executor(), post, true}; model.setFactory(&factory);
        const auto finish = qScopeGuard([&] { model.close(); factory.close(); drain(); });
        const auto native_closed = std::make_shared<std::atomic_bool>(false);
        model.setClosedFlag(native_closed);
        model.setReady(true); drain();
        QVERIFY(model.state() == DesktopRequestModel::State::Ready);
        if (hold_factory) {
            QVERIFY(model.service()->acceptWork({Input(1)}, {}));
            worker.drain(); // Utility has posted the factory handoff; GUI remains held.
            QVERIFY(!model.hasPendingRequest()); QVERIFY(!gui.empty());
        }
        native_closed->store(true); // The terminal phase's GUI notification is deliberately held.
        if (!hold_factory) QVERIFY(model.service()->acceptWork({Input(1)}, {}));
        drain();
        QVERIFY(!model.hasPendingRequest()); QCOMPARE(model.pendingCount(), 1);
        QVERIFY(model.state() == DesktopRequestModel::State::WaitingReady);
        model.inspectNext(); drain(); // An explicit retry still cannot bypass Native admission.
        QVERIFY(!model.hasPendingRequest());
        QObject control_view;
        auto* control = factory.requestImport({paymentimport::Input::Kind::Text, QStringLiteral("bitcoin:control")}, {}, &control_view);
        QVERIFY(control); QCOMPARE(control->requestId(), quint64{1}); // Neither rejected handoff called the Source factory.
        delete control; model.close(); factory.close(); drain();
        QVERIFY(commands.quiescent());
    }
    void retainedFacadeDoesNotHoldPhysicalShutdownAfterStop()
    {
        ManualStartupExecution commands;
        ManualStartupExecution worker;
        std::deque<std::function<void()>> gui;
        const auto post = [&](auto turn) { gui.push_back(std::move(turn)); };
        const auto drain = [&] {
            do {
                worker.drain();
                commands.drain();
                while (!gui.empty()) { auto turn = std::move(gui.front()); gui.pop_front(); turn(); }
            } while (!worker.quiescent() || !commands.quiescent());
        };
        BitcoinUriModel factory; factory.setServices(post, &commands.executor());
        DesktopRequestModel model{worker.executor(), post, true}; model.setFactory(&factory);
        const auto finish = qScopeGuard([&] { model.close(); factory.close(); drain(); });
        QVERIFY(model.service()->acceptWork({Input(1)}, {})); model.setReady(true); drain();
        model.inspectNext(); drain(); QVERIFY(model.pendingRequest());
        const QPointer<PaymentImportOperation> inspection{model.pendingRequest()};
        QSignalSpy changed{&model, &DesktopRequestModel::changed};
        QSignalSpy inspection_changed{inspection.data(), &PaymentImportOperation::changed};
        int drained{0};
        const auto guarded_drain = qScopeGuard([&] { model.close(); drain(); });
        model.whenDrained([&] { ++drained; });
        model.close();
        QCOMPARE(drained, 0);
        QCOMPARE(changed.count(), 0); QCOMPARE(inspection_changed.count(), 0);
        factory.close(); drain();
        QVERIFY(inspection); // The cached presentation deliberately remains alive.
        QCOMPARE(drained, 1);
        QVERIFY(commands.quiescent());
    }
    void creationReceiptSurvivesProjectionLossAndCannotCreateTwice()
    {
        ManualStartupExecution commands;
        BitcoinUriModel factory; factory.setServices({}, &commands.executor());
        QObject context;
        const auto creation_result = std::make_shared<paymentimport::CreationResult>();
        auto* operation = factory.requestImport({paymentimport::Input::Kind::Text, QStringLiteral("bitcoin:invalid")}, {}, &context, creation_result);
        QVERIFY(operation); const auto original = operation->requestId();
        QVERIFY(creation_result->state() == paymentimport::CreationResult::State::Accepted); QCOMPARE(creation_result->source(), original);
        QVERIFY(!factory.requestImport({paymentimport::Input::Kind::Text, QStringLiteral("bitcoin:another")}, {}, &context, creation_result));
        delete operation;
        commands.drain();
        QVERIFY(creation_result->state() == paymentimport::CreationResult::State::Accepted); QCOMPARE(creation_result->source(), original);
        const auto unused = std::make_shared<paymentimport::CreationResult>(); unused->withdraw();
        QVERIFY(!factory.requestImport({paymentimport::Input::Kind::Text, QStringLiteral("bitcoin:unused")}, {}, &context, unused));
        QVERIFY(unused->state() == paymentimport::CreationResult::State::NotAccepted);
        factory.close(); commands.drain();
    }
    void facadeDefersInspectionUntilReadyAndRetainsOriginalFactoryReceipt()
    {
        ManualStartupExecution commands;
        ManualStartupExecution worker;
        std::deque<std::function<void()>> gui;
        const auto post = [&](auto turn) { gui.push_back(std::move(turn)); };
        const auto drain = [&] {
            do {
                worker.drain();
                commands.drain();
                while (!gui.empty()) { auto turn = std::move(gui.front()); gui.pop_front(); turn(); }
            } while (!worker.quiescent() || !commands.quiescent());
        };
        BitcoinUriModel factory; factory.setServices(post, &commands.executor());
        DesktopRequestModel model{worker.executor(), post, true}; model.setFactory(&factory);
        const auto finish = qScopeGuard([&] { model.close(); factory.close(); drain(); });
        QVERIFY(model.service()->acceptWork({Input(1)}, {})); drain();
        QCOMPARE(model.pendingCount(), 1); QVERIFY(!model.canInspect()); model.inspectNext(); drain();
        QVERIFY(!model.pendingRequest());
        model.setReady(true); drain(); QVERIFY(model.pendingRequest()); QCOMPARE(model.pendingCount(), 0);
        const auto original = model.pendingRequest()->requestId();
        QObject recipient_view;
        auto* operation = model.takePendingRequest(&recipient_view); QVERIFY(operation); QCOMPARE(operation->requestId(), original);
        QVERIFY(!model.pendingRequest());
        auto original_owner = model.service();
        model.close(); factory.close(); delete operation; drain();
        std::optional<desktoprequest::DeliveryResult> creation_result;
        QVERIFY(original_owner->lookup(QStringLiteral("1"), [&](auto value) { creation_result = value; })); drain();
        QVERIFY(creation_result); QCOMPARE(creation_result->inspection, static_cast<uint64_t>(original));
        original_owner.reset(); drain();
        QVERIFY(commands.quiescent());
    }
    void automaticInspectionKeepsOneOwnedPresentation_data()
    {
        QTest::addColumn<bool>("before_ack");
        QTest::newRow("close-after-receipt") << false;
        QTest::newRow("close-reentrantly-before-receipt") << true;
    }
    void automaticInspectionKeepsOneOwnedPresentation()
    {
        QFETCH(bool, before_ack);
        ManualStartupExecution commands;
        ManualStartupExecution worker;
        std::deque<std::function<void()>> gui;
        const auto post = [&](auto turn) { gui.push_back(std::move(turn)); };
        const auto drain = [&] {
            do {
                worker.drain();
                commands.drain();
                while (!gui.empty()) { auto turn = std::move(gui.front()); gui.pop_front(); turn(); }
            } while (!worker.quiescent() || !commands.quiescent());
        };
        BitcoinUriModel factory; factory.setServices(post, &commands.executor());
        DesktopRequestModel model{worker.executor(), post, true}; model.setFactory(&factory);
        const auto finish = qScopeGuard([&] { model.close(); factory.close(); drain(); });
        bool retired_first{false}; quint64 first{0};
        if (before_ack) QObject::connect(&model, &DesktopRequestModel::pendingRequestChanged, &model, [&] {
            if (!retired_first && model.pendingRequest()) {
                retired_first = true; first = model.pendingRequest()->requestId(); model.closePendingRequest();
            }
        });
        QVERIFY(model.service()->acceptWork({Input(1), Input(2)}, {})); model.setReady(true); drain();
        if (!before_ack) {
            QVERIFY(model.pendingRequest()); first = model.pendingRequest()->requestId();
            QCOMPARE(model.pendingCount(), 1); model.inspectNext(); drain();
            QCOMPARE(model.pendingRequest()->requestId(), first);
            model.closePendingRequest(); drain();
        }
        QCOMPARE(first, quint64{1}); QVERIFY(model.pendingRequest());
        QCOMPARE(model.pendingRequest()->requestId(), quint64{2}); QCOMPARE(model.pendingCount(), 0);
        model.close(); factory.close(); drain();
        QVERIFY(commands.quiescent());
    }
#endif
    void failedBatchHasNoAcceptedPrefixOrConsumedIdentity()
    {
        desktoprequest::Queue queue;
        std::vector<desktoprequest::Input> full;
        for (int index = 1; index <= 15; ++index) full.push_back(Input(index));
        QVERIFY(queue.acceptWork(full));
        QVERIFY(queue.acceptWork({Input(16), Input(17)}).error == desktoprequest::Error::Capacity);
        QCOMPARE(queue.snapshot().pending, size_t{15});
        QVERIFY(!queue.lookup(QStringLiteral("16")));
        const auto last = queue.acceptWork({Input(16)}); QVERIFY(last);
        QCOMPARE(last.receipts.front().delivery, uint64_t{16});
        const auto duplicate = queue.acceptWork({Input(16)}); QVERIFY(duplicate);
        QCOMPARE(duplicate.receipts.front().delivery, uint64_t{16});
        QVERIFY(queue.acceptWork({Input(16, QStringLiteral("bitcoin:different"))}).error == desktoprequest::Error::Invalid);
        QCOMPARE(queue.snapshot().pending, size_t{16});
    }
    void unaccountedDeliverySurvivesReadinessAndStop()
    {
        desktoprequest::Queue queue; QVERIFY(queue.acceptWork({Input(1)}));
        queue.readiness(1, true);
        const auto original = queue.deliver(41); QVERIFY(original);
        QVERIFY(queue.unknown(original->key));
        for (int index = 2; index <= 16; ++index) QVERIFY(queue.acceptWork({Input(index)}));
        QVERIFY(!queue.deliver(99));
        auto wrong = original->key; ++wrong.route;
        QVERIFY(!queue.accepted(wrong, 100));
        QVERIFY(queue.snapshot().active == original->key);
        queue.stop();
        QVERIFY(queue.snapshot().phase == desktoprequest::Phase::Stopping);
        QCOMPARE(queue.snapshot().pending, size_t{1});
        QVERIFY(queue.lookup(QStringLiteral("2"))->status == desktoprequest::Status::DroppedOnStop);
        QVERIFY(queue.accepted(original->key, 700));
        QVERIFY(queue.snapshot().phase == desktoprequest::Phase::Stopped);
        QCOMPARE(queue.lookup(QStringLiteral("1"))->inspection, uint64_t{700});
        QVERIFY(queue.acceptWork({Input(17)}).error == desktoprequest::Error::Closed);
    }
    void byteBudgetAndOldReadinessCannotAuthorizeDelivery()
    {
        desktoprequest::Queue queue;
        std::vector<desktoprequest::Input> batch;
        for (int index = 1; index <= 4; ++index)
            batch.push_back(Input(index, QString(desktoprequest::Queue::MAX_INPUT_CHARS, QLatin1Char{'x'})));
        QVERIFY(queue.acceptWork(batch));
        QVERIFY(queue.acceptWork({Input(5)}).error == desktoprequest::Error::Capacity);
        queue.readiness(2, false); queue.readiness(1, true); QVERIFY(!queue.deliver(4));
        queue.readiness(3, true);
        const auto active = queue.deliver(4); QVERIFY(active);
        QVERIFY(queue.rejected(active->key));
        QCOMPARE(queue.snapshot().pending, size_t{4}); QVERIFY(!queue.deliver(5));
        queue.readiness(4, true);
        const auto retry = queue.deliver(5); QVERIFY(retry);
        QCOMPARE(retry->key.delivery, active->key.delivery);
        QVERIFY(retry->key.route != active->key.route);
        QVERIFY(!queue.accepted(active->key, 1));
    }
    void sharedStopDrainsAfterTheOriginalInspectionReply()
    {
        desktoprequest::Snapshot snapshot;
        int drained{0}, creations{0}, queries{0}, retirements{0};
        desktoprequest::Handler::Completed original_reply, query_reply;
        ManualStartupExecution worker;
        auto queue = std::make_shared<execution::SerialQueue>(worker.executor().makeQueue(execution::Queue::Utility));
        auto owner = desktoprequest::Service::Create({}, [&](auto value) { snapshot = value; }, queue);
        auto output_handler = std::make_shared<desktoprequest::Handler>();
        output_handler->identity = 1;
        output_handler->inspect = [&](desktoprequest::Delivery, auto done) {
            ++creations;
            original_reply = std::move(done);
            return execution::SubmitResult{};
        };
        output_handler->query = [&](desktoprequest::DeliveryKey, auto done) {
            ++queries;
            query_reply = std::move(done);
            return execution::SubmitResult{};
        };
        output_handler->dispose = [&](desktoprequest::DeliveryKey) { ++retirements; };
        const auto finish = qScopeGuard([&] {
            if (owner) { owner->stop(); owner.reset(); }
            worker.drain();
            if (original_reply) original_reply({desktoprequest::Knowledge::NotAccepted, 0});
            if (query_reply) query_reply({desktoprequest::Knowledge::NotAccepted, 0});
            worker.drain();
        });

        QVERIFY(owner);
        QVERIFY(owner->acceptWork({Input(1)}, {}));
        QVERIFY(owner->readiness(1, true));
        QVERIFY(owner->review(output_handler));
        while (!original_reply) QVERIFY(worker.step(execution::Queue::Utility));
        QVERIFY(original_reply);
        QCOMPARE(snapshot.phase, desktoprequest::Phase::Delivering);
        QVERIFY(owner->stop());
        queue->whenDrained([&] { ++drained; });
        owner.reset();
        worker.drain();
        QCOMPARE(snapshot.phase, desktoprequest::Phase::Stopping);
        QCOMPARE(drained, 0);
        QCOMPARE(creations, 1);
        QCOMPARE(queries, 1);
        QCOMPARE(retirements, 1);

        original_reply({desktoprequest::Knowledge::Accepted, 91});
        QCOMPARE(drained, 0);
        worker.drain();
        QCOMPARE(snapshot.phase, desktoprequest::Phase::Stopped);
        QCOMPARE(drained, 1);
        QVERIFY(query_reply);
        const auto sequence = snapshot.sequence;
        query_reply({desktoprequest::Knowledge::NotAccepted, 0});
        original_reply({desktoprequest::Knowledge::NotAccepted, 0});
        worker.drain();
        QCOMPARE(snapshot.sequence, sequence);
        QCOMPARE(drained, 1);
        QVERIFY(worker.quiescent());
    }
    void lostFactoryAcknowledgmentQueriesOnlyTheOriginalSink()
    {
        ManualStartupExecution transport;
        auto queue = std::make_shared<execution::SerialQueue>(transport.executor().makeQueue(execution::Queue::Utility));
        desktoprequest::Services::Time now{};
        desktoprequest::Snapshot snapshot;
        auto actor = desktoprequest::Service::Create({[&] { return now; }, {}, std::chrono::milliseconds{10}},
            [&](auto value) { snapshot = value; }, queue);
        QVERIFY(actor);
        auto output_handler = std::make_shared<desktoprequest::Handler>();
        int created{0}, queried{0}, disposed{0};
        uint64_t inspect_target{0}, query_target{0}, retired_target{0};
        desktoprequest::Handler::Completed late;
        output_handler->identity = 10;
        output_handler->inspect = [&](auto delivery, auto reply) {
            ++created; late = std::move(reply); inspect_target = delivery.key.target;
            return execution::SubmitResult{};
        };
        output_handler->query = [&](auto key, auto reply) {
            ++queried; query_target = key.target;
            reply({desktoprequest::Knowledge::Accepted, 900}); return execution::SubmitResult{};
        };
        output_handler->dispose = [&](auto key) { ++disposed; retired_target = key.target; };
        QVERIFY(actor->acceptWork({Input(1)}, {})); QVERIFY(actor->readiness(1, true)); QVERIFY(actor->review(output_handler));
        transport.drain(); QCOMPARE(created, 1);
        QVERIFY(snapshot.phase == desktoprequest::Phase::Delivering);
        now += std::chrono::milliseconds{11}; QVERIFY(actor->tick()); transport.drain();
        QVERIFY(snapshot.phase == desktoprequest::Phase::RecheckingDelivery);
        auto other = std::make_shared<desktoprequest::Handler>(*output_handler); other->identity = 99;
        QVERIFY(actor->readiness(2, true)); QVERIFY(actor->review(other)); transport.drain();
        QCOMPARE(created, 1);
        QVERIFY(actor->stop()); transport.drain();
        QCOMPARE(queried, 1); QCOMPARE(disposed, 1);
        QCOMPARE(inspect_target, uint64_t{10}); QCOMPARE(query_target, uint64_t{10}); QCOMPARE(retired_target, uint64_t{10});
        QVERIFY(snapshot.phase == desktoprequest::Phase::Stopped);
        late({desktoprequest::Knowledge::NotAccepted, 0}); transport.drain();
        QVERIFY(snapshot.phase == desktoprequest::Phase::Stopped);
        std::optional<desktoprequest::DeliveryResult> creation_result;
        QVERIFY(actor->lookup(QStringLiteral("1"), [&](auto value) { creation_result = value; })); transport.drain();
        QVERIFY(creation_result); QCOMPARE(creation_result->inspection, uint64_t{900});
        late = {}; output_handler.reset(); other.reset(); actor.reset(); transport.drain();
        QVERIFY(transport.quiescent());
    }
};
BITCOINQML_REGISTER_QT_TEST(DesktopRequestTests)
#include <test_desktoprequest.moc>
