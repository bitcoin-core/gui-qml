// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <QtTest/QtTest>

#include <qml/models/psbtqmlmodel.h>
#include <qml/asyncjoin.h>
#include <qml/models/walletmodel.h>
#include <qml/executor.h>
#include <qml/guithread.h>
#include <qml/retainedvalue.h>
#include <test/mocks/psbtfile.h>
#include <test/mocks/mocknode.h>
#include <test/mocks/manualstartupexecution.h>
#include <test/mocks/mockwallet.h>
#include <test/mocks/walletsession.h>
#include <test/mocks/psbtfeefixture.h>

#include <chainparams.h>
#include <key_io.h>
#include <node/types.h>
#include <primitives/transaction.h>
#include <psbt.h>
#include <script/script.h>

#include <QClipboard>
#include <QFile>
#include <QGuiApplication>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {
psbtfee::Services ManualPsbtServices(ManualStartupExecution& worker,
                                    std::deque<std::function<void()>>& publications)
{
    psbtfee::Services services;
    services.core = std::make_shared<execution::SerialQueue>(worker.executor().makeQueue(execution::Queue::Core));
    services.utility = std::make_shared<execution::SerialQueue>(worker.executor().makeQueue(execution::Queue::Utility));
    const auto values = std::make_shared<execution::ValueCleanupQueue>(services.utility);
    services.value_cleanup = [values](auto cleanup) { return values->hold(std::move(cleanup)); };
    services.post = [&publications](auto callback) { publications.push_back(std::move(callback)); };
    return services;
}

const auto VALID_MAINNET_ADDRESS = QStringLiteral("1BoatSLRHtKNngkdXEeobR76b53LETtpyT");

class PsbtTestWallet : public StubWallet
{
public:
    bool private_keys_disabled{false};
    size_t signable{1};
    bool encrypted{false},locked{false};int unlock_calls{0},lock_calls{0};
    std::string expected_password,observed_password;QThread* unlock_thread{nullptr};
    bool isCrypted() override{return encrypted;}
    bool isLocked() override{return locked;}
    bool lock() override{++lock_calls;locked=true;return true;}
    util::Expected<void,wallet::WalletError> unlock(const SecureString& password) override{
        ++unlock_calls;unlock_thread=QThread::currentThread();observed_password.assign(password.data(),password.size());
        if(observed_password!=expected_password)return util::Unexpected{wallet::WalletError{wallet::WalletErrorCode::PassphraseIncorrect,Untranslated("incorrect test password")}};
        locked=false;return {};
    }
    std::optional<common::PSBTError> fill_error;
    std::vector<bool> sign_args;
    std::function<void(PartiallySignedTransaction&)> on_sign;
    std::function<void(PartiallySignedTransaction&)> on_inspect;
    std::vector<bool> derivation_args;
    QThread* effect_thread{nullptr};
    int private_accesses{0};
    wallet::CWallet* wallet() override { ++private_accesses; throw std::runtime_error("Private wallet access forbidden"); }

    std::optional<common::PSBTError> fillPSBT(const common::PSBTFillOptions& options,
                                              size_t* n_signed,
                                              PartiallySignedTransaction& psbt,
                                              bool& complete) override
    {
        effect_thread = QThread::currentThread();
        sign_args.push_back(options.sign);
        derivation_args.push_back(options.bip32_derivs);
        if (n_signed) {
            *n_signed = signable;
        }
        if (options.sign && on_sign) on_sign(psbt);
        if (!options.sign && on_inspect) on_inspect(psbt);
        complete = FinalizePSBT(psbt);
        return fill_error;
    }

    bool privateKeysDisabled() override { return private_keys_disabled; }
};

PartiallySignedTransaction MakeUnsignedPsbt()
{
    auto psbt = psbtfeefixture::Legacy(2, false);
    for (auto& input : psbt.inputs) { input.final_script_sig.clear(); input.final_script_witness.SetNull(); }
    psbt.inputs.erase(psbt.inputs.begin() + 1, psbt.inputs.end());
    psbt.inputs[0].non_witness_utxo = nullptr;
    CMutableTransaction previous;
    previous.vin.emplace_back(COutPoint{Txid::FromUint256(uint256::ONE), 0});
    previous.vout.emplace_back(2'000, CScript{} << OP_DROP << OP_TRUE);
    const auto parent = MakeTransactionRef(previous);
    psbt.inputs[0].prev_txid = parent->GetHash();
    psbt.inputs[0].prev_out = 0;
    psbt.inputs[0].non_witness_utxo = parent;
    psbt.outputs[0].amount = 1'500;
    return psbt;
}

PartiallySignedTransaction MakeCompletePsbt()
{
    CMutableTransaction previous_tx;
    previous_tx.vin.emplace_back(COutPoint{Txid::FromUint256(uint256::ONE), 0});
    previous_tx.vout.emplace_back(2'000, CScript{} << OP_DROP << OP_TRUE);
    const CTransactionRef previous{MakeTransactionRef(previous_tx)};

    CMutableTransaction tx;
    tx.vin.emplace_back(COutPoint{previous->GetHash(), 0});
    tx.vout.emplace_back(1'500, GetScriptForDestination(DecodeDestination(VALID_MAINNET_ADDRESS.toStdString())));

    PartiallySignedTransaction psbt{tx, /*version=*/2};
    psbt.inputs[0].non_witness_utxo = previous;
    psbt.inputs[0].final_script_sig = CScript{} << std::vector<unsigned char>{};
    return psbt;
}

void Configure(PsbtQmlModel& model, const std::shared_ptr<PsbtTestWallet>& wallet)
{
    auto executor = std::make_shared<execution::Executor>(execution::Executor::Config{});
    auto opening = MakeWalletSession(*executor, [] {});
    const auto started = opening->start(wallet);
    QVERIFY(started);
    model.configureSession(opening, {{}, guithread::QueuedPost()});
    QObject::connect(&model, &QObject::destroyed, [opening, executor] {
        const auto drained = JoinThreadAfterDrain([executor] { executor->stopAndJoin(); }, qApp, [] {});
        opening->stop(false, drained);
    });
}
bool AwaitIdle(PsbtQmlModel& model)
{
    return QTest::qWaitFor([&] { return !model.busy(); }, 5000);
}
QString AwaitLoad(PsbtQmlModel& model, const QString& path)
{
    const auto operation_id = model.requestLoadFromFile(path);
    if (!operation_id || !AwaitIdle(model) || model.operationId() != operation_id) return QStringLiteral("Load did not complete");
    return model.phase() == PsbtQmlModel::Phase::Ready ? QString{} : model.error();
}
} // namespace

class PsbtQmlModelTests : public QObject
{
    Q_OBJECT
    std::unique_ptr<ECC_Context> m_ecc_context;

private Q_SLOTS:
    void unverifiedSigningResultHasIndependentExportAndLifetime()
    {
        const auto fixture = psbtfeefixture::Contribution(false, false);
        const auto wallet = std::make_shared<PsbtTestWallet>();
        int signs{0};
        wallet->on_sign = [returned = fixture.returned, &signs](auto& document) { ++signs; document = returned; };
        ManualStartupExecution transport;
        auto opening = MakeWalletSession(transport.executor(), [] {});
        QVERIFY(opening->start(wallet)); transport.drain(); opening->take();
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto original_path = directory.filePath("original.psbt");
        QCOMPARE(WritePsbtFile(fixture.original, original_path), QString{});
        std::deque<std::function<void()>> publications;
        const auto publish = [&] {
            while (!publications.empty()) { auto turn = std::move(publications.front()); publications.pop_front(); turn(); }
        };
        {
            PsbtQmlModel model{true, nullptr};
            model.configureSession(opening, {{}, [&](auto turn) { publications.push_back(std::move(turn)); }});
            QVERIFY(model.requestLoadFromFile(original_path)); transport.drain(); publish();
            QVERIFY(model.loaded()); QVERIFY(model.canSign());
            const auto generation = model.documentGeneration();
            QVERIFY(model.requestSign());
            QCOMPARE(signs, 0);
            QVERIFY(transport.step(execution::Queue::Core));
            QCOMPARE(signs, 1);
            QVERIFY(model.busy());
            QVERIFY(model.unverifiedResultId().isEmpty());
            transport.drain(); publish();
            QCOMPARE(model.phase(), PsbtQmlModel::Phase::Unverified);
            QCOMPARE(model.documentGeneration(), generation);
            QVERIFY(!model.canSign()); QVERIFY(!model.canBroadcast()); QVERIFY(!model.signaturesVerified());
            const auto result_id = model.unverifiedResultId();
            QVERIFY(!result_id.isEmpty());
            QVERIFY(!model.canSign()); QVERIFY(!model.canBroadcast());
            model.clear();
            QVERIFY(model.unverifiedResultId().isEmpty());
            QCOMPARE(signs, 1); QCOMPARE(wallet->private_accesses, 0);
        }
        opening->stop(false, {}); transport.drain();
        QVERIFY(transport.quiescent());
    }
    void documentOwnerRetiresWithoutGuiDelivery_data()
    {
        QTest::addColumn<int>("when");
        QTest::newRow("native-held") << 0;
        QTest::newRow("analysis-owned-gui-held") << 1;
        QTest::newRow("published-document") << 2;
    }
    void documentOwnerRetiresWithoutGuiDelivery()
    {
        QFETCH(int, when);
        using execution::Queue;
        ManualStartupExecution worker;
        const auto core = std::make_shared<execution::SerialQueue>(worker.executor().makeQueue(Queue::Core));
        const auto utility = std::make_shared<execution::SerialQueue>(worker.executor().makeQueue(Queue::Utility));
        const auto values = std::make_shared<execution::ValueCleanupQueue>(
            std::make_shared<execution::SerialQueue>(worker.executor().makeQueue(Queue::Utility)));
        std::deque<std::function<void()>> publications;
        PsbtQmlModel model{false, nullptr};
        const auto drain = qScopeGuard([&] { model.close(); worker.drain(); });
        model.setFeeServices({{}, [&](auto callback) { publications.push_back(std::move(callback)); },
            {}, core, utility, [values](auto cleanup) { return values->hold(std::move(cleanup)); }});
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("retained-document.psbt");
        QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});
        const auto operation_id = model.requestLoadFromFile(path);
        QVERIFY(operation_id);
        if (when) {
            QVERIFY(!worker.step(Queue::Core));
            QVERIFY(worker.step(Queue::Utility));
            QVERIFY(worker.step(Queue::Core));
            QVERIFY(publications.empty());
            worker.drain();
            QCOMPARE(publications.size(), size_t{1});
            QVERIFY(!model.loaded());
            if (when == 2) {
                auto publish = std::move(publications.front()); publications.pop_front(); publish();
                QVERIFY(model.loaded());
            }
        }
        model.close();
        const auto disposed = std::make_shared<bool>(false);
        values->close([disposed] { *disposed = true; });
        QVERIFY(!values->hold([] {}));
        worker.drain();
        QVERIFY(*disposed);
        // The facade and its queued GUI callback are still alive. Neither may
        // retain the document owner's cleanup reservation or its Native value.
        QVERIFY(worker.quiescent());
        QVERIFY(!model.loaded());
        QVERIFY(!model.canSign());
        QVERIFY(!model.canBroadcast());
        while (!publications.empty()) {
            auto publish = std::move(publications.front()); publications.pop_front(); publish();
        }
        QCOMPARE(model.phase(), PsbtQmlModel::Phase::Closed);
        QCOMPARE(model.requestLoadFromFile(path), quint64{0});
        QVERIFY(worker.quiescent());
    }

    void manualReadRetainsOriginalDocumentAndPresentation_data()
    {
        QTest::addColumn<int>("change");
        const std::array names{"continue", "clear", "error", "close", "detach", "replace", "node-change", "destroy"};
        for (int index = 0; index < int(names.size()); ++index) QTest::newRow(names[index]) << index;
    }
    void manualReadRetainsOriginalDocumentAndPresentation()
    {
        QFETCH(int, change);
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        MockNode node;
        auto model = std::make_unique<PsbtQmlModel>(false, nullptr);
        model->setFeeServices(ManualPsbtServices(transport, publications));
        QTemporaryDir directory; QVERIFY(directory.isValid());
        auto original = MakeCompletePsbt();
        auto replacement = original;
        replacement.outputs[0].amount = 1'250;
        const auto original_path = directory.filePath("original.psbt");
        const auto replacement_path = directory.filePath("replacement.psbt");
        QCOMPARE(WritePsbtFile(original, original_path), QString{});
        QCOMPARE(WritePsbtFile(replacement, replacement_path), QString{});
        const auto first = model->requestLoadFromFile(original_path);
        QVERIFY(first);
        const auto initial_generation = model->documentGeneration();
        model->retryUpdate(); // An outcome cannot publish before Core has run.
        QVERIFY(!model->loaded());
        QVERIFY(model->busy());
        QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(transport.step(execution::Queue::Core));
        QVERIFY(publications.empty());
        transport.drain();
        QCOMPARE(publications.size(), size_t{1});
        QVERIFY(!model->loaded());
        if (change == 1) model->clear();
        else if (change == 2) model->setError(QStringLiteral("A newer import was rejected"));
        else if (change == 3) model->close();
        else if (change == 4) model->detachWallet();
        else if (change == 5) QVERIFY(model->requestLoadFromFile(replacement_path) > first);
        else if (change == 6) model->setNode(&node);
        else if (change == 7) model.reset();
        while (!publications.empty()) {
            auto publish = std::move(publications.front()); publications.pop_front(); publish();
        }
        if (change == 5) {
            QVERIFY(!model->loaded());
            transport.drain();
            while (!publications.empty()) {
                auto publish = std::move(publications.front()); publications.pop_front(); publish();
            }
            QVERIFY(model->loaded());
            QCOMPARE(PsbtQmlModel::SerializePsbtRaw(*model->psbt()), PsbtQmlModel::SerializePsbtRaw(replacement));
        } else if (change == 0) {
            QVERIFY(model->loaded());
            QCOMPARE(model->documentGeneration(), initial_generation);
            QCOMPARE(PsbtQmlModel::SerializePsbtRaw(*model->psbt()), PsbtQmlModel::SerializePsbtRaw(original));
        } else if (model) {
            QVERIFY(!model->loaded());
            QVERIFY(!model->canSign());
            QVERIFY(!model->canBroadcast());
            if (change == 2) QCOMPARE(model->error(), QStringLiteral("A newer import was rejected"));
            if (change == 3 || change == 4) QCOMPARE(model->phase(), PsbtQmlModel::Phase::Closed);
        }
        model.reset();
        transport.drain();
        QVERIFY(transport.quiescent());
    }
    void summaryWindowIsBoundedAndUsesCurrentSnapshot()
    {
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        PsbtQmlModel model{false, nullptr};
        model.setFeeServices(ManualPsbtServices(transport, publications));
        const auto publish_all = [&] { while (!publications.empty()) { auto callback = std::move(publications.front()); publications.pop_front(); callback(); } };
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("summary.psbt");
        QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});
        model.requestSummaryWindow(-1, 4); model.requestSummaryWindow(1, 0);
        QCOMPARE(model.summaryOffset(), 0); QCOMPARE(model.summaryCount(), 0);
        QVERIFY(model.requestLoadFromFile(path)); transport.drain(); publish_all();
        const auto complete = model.summary(); QVERIFY(!complete.empty());
        QCOMPARE(model.summaryCount(), complete.size());
        QVERIFY(!model.summaryPending()); QVERIFY(model.summaryError().isEmpty());
        model.requestSummaryWindow(1, 1);
        QCOMPARE(model.summaryOffset(), 1); QVERIFY(model.summaryPending()); QVERIFY(model.summary().empty());
        transport.drain(); publish_all();
        QCOMPARE(model.summary(), complete.mid(1, 1)); QVERIFY(!model.summaryPending());
        model.requestSummaryWindow(0, 1000); QVERIFY(model.summaryPending());
        transport.drain(); publish_all();
        QCOMPARE(model.summary(), complete.mid(0, 128));
        model.requestSummaryWindow(1000, 2); QVERIFY(model.summaryPending());
        transport.drain(); publish_all();
        QVERIFY(model.summary().empty()); QVERIFY(!model.summaryPending()); QVERIFY(model.summaryError().isEmpty());
        model.setMatchedTxid(QStringLiteral("matched-original")); QCOMPARE(model.matchedTxid(), QStringLiteral("matched-original"));
        model.clear(); QVERIFY(model.summary().empty()); QCOMPARE(model.matchedTxid(), QString{});
        QVERIFY(!model.document()); QVERIFY(!model.psbt());
        model.refreshState(); model.retryUpdate(); QVERIFY(!model.busy());
        model.close(); transport.drain(); QVERIFY(transport.quiescent());
    }
    void summaryPageSupersedesNativeHeldOldWindow()
    {
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        PsbtQmlModel model{false, nullptr};
        model.setFeeServices(ManualPsbtServices(transport, publications));
        const auto publish_all = [&] { while (!publications.empty()) { auto callback = std::move(publications.front()); publications.pop_front(); callback(); } };
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("summary-stale.psbt");
        QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});
        QVERIFY(model.requestLoadFromFile(path)); transport.drain(); publish_all(); transport.drain();
        const auto original = model.summary(); QVERIFY(original.size() > 2);

        model.requestSummaryWindow(0, 1);
        QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(publications.empty());
        QCOMPARE(transport.queuedCount(), size_t{1});
        model.requestSummaryWindow(1, 1);
        QVERIFY(model.summaryPending()); QVERIFY(model.summary().empty());
        transport.drain();
        QCOMPARE(publications.size(), size_t{1}); // Coalesced read publishes the latest page once.
        publish_all();
        QCOMPARE(model.summaryOffset(), 1);
        QCOMPARE(model.summary(), original.mid(1, 1));
        QVERIFY(!model.summaryPending()); QVERIFY(model.summaryError().isEmpty());
        model.close(); transport.drain(); QVERIFY(transport.quiescent());
    }
    void summaryPageWithHeldGuiPublicationUsesLatestRequest()
    {
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        PsbtQmlModel model{false, nullptr};
        model.setFeeServices(ManualPsbtServices(transport, publications));
        const auto publish_all = [&] { while (!publications.empty()) { auto callback = std::move(publications.front()); publications.pop_front(); callback(); } };
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("summary-held-gui.psbt");
        QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});
        QVERIFY(model.requestLoadFromFile(path)); transport.drain(); publish_all();
        const auto original = model.summary(); QVERIFY(original.size() > 2);

        model.requestSummaryWindow(0, 1); transport.drain();
        QCOMPARE(publications.size(), size_t{1});
        model.requestSummaryWindow(2, 1); transport.drain();
        QCOMPARE(publications.size(), size_t{1}); // The held notice now carries the latest query result.
        QVERIFY(model.summaryPending()); QVERIFY(model.summary().empty());
        publish_all();
        QCOMPARE(model.summaryOffset(), 2);
        QCOMPARE(model.summary(), original.mid(2, 1));
        QVERIFY(!model.summaryPending());
        model.close(); transport.drain(); QVERIFY(transport.quiescent());
    }
    void busyNodeReplacementKeepsSummaryPagingLive_data()
    {
        QTest::addColumn<bool>("page_notice_held");
        QTest::newRow("original-page-notice-already-acknowledged") << false;
        QTest::newRow("original-page-notice-delivered-after-node-replacement") << true;
    }
    void busyNodeReplacementKeepsSummaryPagingLive()
    {
        QFETCH(bool, page_notice_held);
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        MockNode first_node, replacement_node;
        QTemporaryDir directory; QVERIFY(directory.isValid());
        PsbtQmlModel model{false, &first_node};
        model.setFeeServices(ManualPsbtServices(transport, publications));
        const auto publish_all = [&] {
            while (!publications.empty()) { auto callback = std::move(publications.front()); publications.pop_front(); callback(); }
        };
        const auto cleanup = qScopeGuard([&] { model.close(); transport.drain(); publish_all(); });
        const auto path = directory.filePath("summary-node-context.psbt");
        QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});
        QVERIFY(model.requestLoadFromFile(path)); transport.drain(); publish_all();
        const auto original = model.summary(); QVERIFY(original.size() > 2);
        const auto original_generation = model.documentGeneration();

        model.requestSummaryWindow(0, 1); transport.drain();
        QCOMPARE(publications.size(), size_t{1});
        if (!page_notice_held) { publish_all(); QVERIFY(!model.summaryPending()); }
        model.refreshState(QStringLiteral("original Node inspection"));
        QVERIFY(model.busy());
        const auto original_inspection = model.operationId();
        model.setNode(&replacement_node);
        QVERIFY(model.documentGeneration() != original_generation);
        const auto replacement_generation = model.documentGeneration();
        transport.drain();
        QCOMPARE(publications.size(), page_notice_held ? size_t{2} : size_t{1});
        auto inspection = std::move(publications.back()); publications.pop_back(); inspection();
        QVERIFY(!model.busy());
        QCOMPARE(model.phase(), PsbtQmlModel::Phase::Stale);
        QCOMPARE(model.operationId(), original_inspection);
        publish_all(); // The old page may not publish into the replacement context.
        QCOMPARE(model.documentGeneration(), replacement_generation);

        model.requestSummaryWindow(1, 1);
        QVERIFY(model.summaryPending()); transport.drain(); publish_all();
        QVERIFY2(!model.summaryPending(), "A supported new page cannot retain a retired Node generation's notification");
        QCOMPARE(model.summaryOffset(), 1);
        QCOMPARE(model.summary(), original.mid(1, 1));
        QVERIFY(model.summaryError().isEmpty());
        QCOMPARE(model.documentGeneration(), replacement_generation);
        model.close(); transport.drain(); publish_all();
        QVERIFY(transport.quiescent());
    }
    void sameGenerationRefreshRejectsRetiredSummaryPage()
    {
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        PsbtQmlModel model{false, nullptr};
        model.setFeeServices(ManualPsbtServices(transport, publications));
        const auto publish_all = [&] { while (!publications.empty()) { auto callback = std::move(publications.front()); publications.pop_front(); callback(); } };
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("summary-same-generation-refresh.psbt");
        QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});
        QVERIFY(model.requestLoadFromFile(path)); transport.drain(); publish_all();
        const auto original = model.summary(); QVERIFY(original.size() > 1);
        const auto generation = model.documentGeneration();

        model.requestSummaryWindow(1, 1);
        transport.drain(); // Hold the old page's GUI notification.
        QCOMPARE(publications.size(), size_t{1});
        model.refreshState(QStringLiteral("same-generation refresh"));
        QVERIFY(model.busy());
        transport.drain();
        QCOMPARE(publications.size(), size_t{2});
        QCOMPARE(model.documentGeneration(), generation);

        auto refreshed = std::move(publications.back());
        publications.pop_back();
        refreshed(); // Replace the immutable summary source before the old GUI notice.
        QCOMPARE(model.status(), QStringLiteral("same-generation refresh"));
        QCOMPARE(model.summaryOffset(), 0);
        QCOMPARE(model.summary(), original);
        QVERIFY(!model.summaryPending()); QVERIFY(model.summaryError().isEmpty());

        auto disposed = std::move(publications.front());
        publications.pop_front();
        disposed(); // The old query shares the document generation, but not its page epoch.
        QCOMPARE(model.documentGeneration(), generation);
        QCOMPARE(model.summaryOffset(), 0);
        QCOMPARE(model.summary(), original);
        QVERIFY(!model.summaryPending()); QVERIFY(model.summaryError().isEmpty());
        QVERIFY(publications.empty());
        model.close(); transport.drain(); QVERIFY(transport.quiescent());
    }
    void closeWithSummaryOutcomeHeldDrainsWhileFacadeLives()
    {
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        PsbtQmlModel model{false, nullptr};
        model.setFeeServices(ManualPsbtServices(transport, publications));
        const auto publish_all = [&] { while (!publications.empty()) { auto callback = std::move(publications.front()); publications.pop_front(); callback(); } };
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("summary-close.psbt");
        QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});
        QVERIFY(model.requestLoadFromFile(path)); transport.drain(); publish_all(); transport.drain();
        model.requestSummaryWindow(1, 1);
        QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(publications.empty());
        QCOMPARE(transport.queuedCount(), size_t{1});
        model.close(); // Keep the facade alive while its already-admitted page drains.
        QVERIFY(!model.loaded()); QVERIFY(model.summary().empty()); QVERIFY(!model.summaryPending());
        transport.drain(); publish_all();
        QVERIFY(publications.empty());
        QVERIFY(transport.quiescent());
        QVERIFY(!model.loaded()); QVERIFY(model.summary().empty()); QVERIFY(!model.summaryPending());
    }
    void acceptedSummarySurvivesUtilityQueueClosure()
    {
        ManualStartupExecution worker;
        std::deque<std::function<void()>> publications;
        auto services = ManualPsbtServices(worker, publications);
        const auto utility = services.utility;
        PsbtQmlModel model{false, nullptr};
        model.setFeeServices(std::move(services));
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("summary.psbt");
        QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});
        QVERIFY(model.requestLoadFromFile(path));
        worker.drain();
        QCOMPARE(publications.size(), size_t{1});
        auto loaded = std::move(publications.front());
        publications.pop_front();
        loaded();
        const auto expected = model.summary().mid(1, 1);
        QCOMPARE(expected.size(), 1);

        model.requestSummaryWindow(1, 1);
        QVERIFY(model.summaryPending());
        utility->close();
        worker.drain();
        QVERIFY(model.summaryPending());
        QCOMPARE(publications.size(), size_t{1});
        publications.front()();
        QVERIFY(!model.summaryPending());
        QCOMPARE(model.summary(), expected);
        model.close();
        worker.drain();
        QVERIFY(worker.quiescent());
    }
    void failedSummaryPageAdmissionIsVisibleAndRetryable()
    {
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        PsbtQmlModel model{false, nullptr};
        model.setFeeServices(ManualPsbtServices(transport, publications));
        const auto publish_all = [&] { while (!publications.empty()) { auto callback = std::move(publications.front()); publications.pop_front(); callback(); } };
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("summary-retry.psbt");
        QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});
        QVERIFY(model.requestLoadFromFile(path)); transport.drain(); publish_all();
        const auto expected = model.summary().mid(1, 1);

        transport.reject_utility = true;
        model.requestSummaryWindow(1, 1);
        QVERIFY(model.summaryPending());
        publish_all();
        QVERIFY(!model.summaryPending()); QVERIFY(model.summary().empty()); QVERIFY(!model.summaryError().isEmpty());

        model.requestSummaryWindow(1, 1);
        transport.drain(); publish_all();
        QVERIFY(!model.summaryPending()); QVERIFY(model.summaryError().isEmpty());
        QCOMPARE(model.summary(), expected);
        model.close(); transport.drain(); QVERIFY(transport.quiescent());
    }
    void manualClipboardRequiresCurrentGuiInterest_data()
    {
        QTest::addColumn<int>("change");
        const std::array names{"continue", "clear", "error", "close", "detach", "node-change", "destroy"};
        for (int change = 0; change < int(names.size()); ++change) QTest::newRow(names[change]) << change;
    }
    void manualClipboardRequiresCurrentGuiInterest()
    {
        QFETCH(int, change);
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        MockNode node;
        QTemporaryDir directory; QVERIFY(directory.isValid());
        auto model = std::make_unique<PsbtQmlModel>(false,nullptr);
        const auto previous_clipboard = QGuiApplication::clipboard()->text();
        const auto publish_all = [&] { while (!publications.empty()) { auto turn = std::move(publications.front()); publications.pop_front(); turn(); } };
        const auto cleanup = qScopeGuard([&] {
            model.reset(); transport.drain(); publish_all(); transport.drain();
            QGuiApplication::clipboard()->setText(previous_clipboard);
        });
        model->setFeeServices(ManualPsbtServices(transport, publications));
        const auto document = MakeCompletePsbt();
        const auto path = directory.filePath("copy-original.psbt");
        QCOMPARE(WritePsbtFile(document,path),QString{});
        QVERIFY(model->requestLoadFromFile(path)); transport.drain(); publish_all(); transport.drain();
        QVERIFY(model->loaded());
        const auto sentinel = QStringLiteral("unchanged before the GUI handoff");
        QGuiApplication::clipboard()->setText(sentinel);
        const auto operation_id = model->requestCopyToClipboard(); QVERIFY(operation_id);
        QVERIFY(!model->requestCopyToClipboard());
        QCOMPARE(QGuiApplication::clipboard()->text(),sentinel);
        QVERIFY(!transport.step(execution::Queue::Core));
        QCOMPARE(QGuiApplication::clipboard()->text(),sentinel);
        while (publications.empty()) QVERIFY(transport.step(execution::Queue::Utility));
        QCOMPARE(QGuiApplication::clipboard()->text(),sentinel);
        QCOMPARE(publications.size(),size_t{1});
        if (change == 1) model->clear();
        else if (change == 2) model->setError(QStringLiteral("A newer error owns the UI"));
        else if (change == 3) model->close();
        else if (change == 4) model->detachWallet();
        else if (change == 5) model->setNode(&node);
        else if (change == 6) model.reset();
        publish_all(); transport.drain();
        if (change == 0) {
            const auto decoded = DecodeBase64PSBT(QGuiApplication::clipboard()->text().toStdString());
            QVERIFY(decoded);
            QCOMPARE(PsbtQmlModel::SerializePsbtRaw(*decoded),PsbtQmlModel::SerializePsbtRaw(document));
            QCOMPARE(model->phase(),PsbtQmlModel::Phase::Ready);
            QCOMPARE(model->status(),QStringLiteral("PSBT copied to clipboard."));
        } else QCOMPARE(QGuiApplication::clipboard()->text(),sentinel);
        if (change == 2) QCOMPARE(model->error(),QStringLiteral("A newer error owns the UI"));
        model.reset(); transport.drain(); QVERIFY(transport.quiescent());
    }

    void manualClipboardNativeHandoffMayDestroyObserver()
    {
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        QTemporaryDir directory; QVERIFY(directory.isValid());
        auto model = std::make_unique<PsbtQmlModel>(false,nullptr);
        int finished{0}; bool destroy_on_handoff{false};
        QMetaObject::Connection clipboard_connection,finished_connection;
        const auto previous_clipboard = QGuiApplication::clipboard()->text();
        const auto publish_all = [&] { while (!publications.empty()) { auto turn = std::move(publications.front()); publications.pop_front(); turn(); } };
        const auto cleanup = qScopeGuard([&] {
            QObject::disconnect(clipboard_connection); QObject::disconnect(finished_connection);
            model.reset(); transport.drain(); publish_all(); transport.drain();
            QGuiApplication::clipboard()->setText(previous_clipboard);
        });
        model->setFeeServices(ManualPsbtServices(transport, publications));
        const auto document = MakeCompletePsbt(); const auto path = directory.filePath("handoff.psbt");
        QCOMPARE(WritePsbtFile(document,path),QString{});
        QVERIFY(model->requestLoadFromFile(path)); transport.drain(); publish_all(); transport.drain();
        QGuiApplication::clipboard()->setText(QStringLiteral("before native handoff"));
        finished_connection = connect(model.get(),&PsbtQmlModel::finished,this,[&] { ++finished; });
        clipboard_connection = connect(QGuiApplication::clipboard(),&QClipboard::dataChanged,this,[&] {
            if (destroy_on_handoff) model.reset();
        });
        QVERIFY(model->requestCopyToClipboard());
        transport.drain(); QVERIFY(model); QCOMPARE(finished,0);
        destroy_on_handoff = true;
        publish_all(); transport.drain();
        QVERIFY(!model); QCOMPARE(finished,0);
        const auto decoded = DecodeBase64PSBT(QGuiApplication::clipboard()->text().toStdString());
        QVERIFY(decoded);
        QCOMPARE(PsbtQmlModel::SerializePsbtRaw(*decoded),PsbtQmlModel::SerializePsbtRaw(document));
        QVERIFY(transport.quiescent());
    }

    void manualAdmissionFailuresStartNoDocumentEffect_data()
    {
        QTest::addColumn<int>("mode");
        const std::array names{"no-document", "closed-model", "core-rejected", "file-read-rejected", "", "wallet-without-opening", "closed-opening"};
        for (int mode : {0, 1, 2, 3, 5, 6}) QTest::newRow(names[mode]) << mode;
    }
    void manualAdmissionFailuresStartNoDocumentEffect()
    {
        QFETCH(int, mode);
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        auto wallet = std::make_shared<PsbtTestWallet>();
        std::shared_ptr<walletopening::Session> opening;
        QTemporaryDir directory; QVERIFY(directory.isValid());
        auto model = std::make_unique<PsbtQmlModel>(mode == 5 || mode == 6,nullptr);
        const auto publish_all = [&] { while (!publications.empty()) { auto turn = std::move(publications.front()); publications.pop_front(); turn(); } };
        const auto cleanup = qScopeGuard([&] {
            model.reset(); if (opening) opening->stop(false, {}); transport.drain(); publish_all(); transport.drain();
        });
        const auto post = [&](auto turn) { publications.push_back(std::move(turn)); };
        if (mode == 6) {
            opening = MakeWalletSession(transport.executor(), [] {});
            QVERIFY(opening->start(wallet)); transport.drain(); opening->take();
            model->configureSession(opening,{{},post});
            opening->close();
        } else model->setFeeServices(ManualPsbtServices(transport, publications));
        const auto submissions_before = transport.coreSubmissions();
        const auto document = MakeCompletePsbt(); const auto path = directory.filePath("not-read.psbt");
        QCOMPARE(WritePsbtFile(document,path),QString{});
        const auto generation = model->documentGeneration();
        QVERIFY(!model->requestSign()); QVERIFY(!model->requestBroadcast());
        QVERIFY(!model->requestCopyToClipboard()); QVERIFY(!model->requestSignWithPassphrase(QStringLiteral("unused")));
        QCOMPARE(model->documentGeneration(),generation);
        if (mode == 1) model->close();
        if (mode == 2) transport.reject_core = true;
        if (mode == 3) transport.reject_utility = true;
        if (mode != 0) {
            const auto operation_id = model->requestLoadFromFile(path);
            QCOMPARE(bool(operation_id),mode != 1 && mode != 6);
        }
        if (mode == 2) { transport.drain(); publish_all(); }
        QVERIFY(!model->busy()); QVERIFY(!model->loaded());
        QVERIFY(!model->canSign()); QVERIFY(!model->canBroadcast());
        QVERIFY(wallet->sign_args.empty()); QCOMPARE(wallet->private_accesses,0);
        QVERIFY(!QFile::exists(directory.filePath("not-written.psbt")));
        if (mode == 2) QCOMPARE(model->error(),QStringLiteral("The PSBT action did not start."));
        if (mode == 3) QCOMPARE(model->error(),QStringLiteral("The PSBT action could not start. Try again."));
        if (mode == 5) QCOMPARE(model->error(),QStringLiteral("The wallet session is unavailable."));
        if (mode == 1) QCOMPARE(model->phase(),PsbtQmlModel::Phase::Closed);
        model.reset(); if (opening) opening->stop(false, {}); transport.drain(); publish_all(); transport.drain();
        QCOMPARE(transport.coreSubmissions()-submissions_before,mode == 2 ? size_t{1} : size_t{0});
        QVERIFY(transport.quiescent());
    }

    void detachedPsbtReadsOnUtilityAndInspectsTheCapturedDocumentOnCore()
    {
        using execution::Queue;
        ManualStartupExecution worker;
        const auto core = std::make_shared<execution::SerialQueue>(worker.executor().makeQueue(Queue::Core));
        const auto utility = std::make_shared<execution::SerialQueue>(worker.executor().makeQueue(Queue::Utility));
        std::deque<std::function<void()>> publications;
        const auto publish = [&] {
            while (!publications.empty()) {
                auto turn = std::move(publications.front());
                publications.pop_front();
                turn();
            }
        };
        PsbtQmlModel model{false, nullptr};
        const auto cleanup = qScopeGuard([&] { model.close(); worker.drain(); publish(); });
        auto values = std::make_shared<execution::ValueCleanupQueue>(utility);
        model.setFeeServices({{}, [&](auto turn) { publications.push_back(std::move(turn)); }, {}, core, utility, [values](auto cleanup) { return values->hold(std::move(cleanup)); }});
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("detached.psbt");
        const auto original = MakeCompletePsbt();
        QCOMPARE(WritePsbtFile(original, path), QString{});

        QVERIFY(model.requestLoadFromFile(path));
        QVERIFY(!worker.step(Queue::Core));
        QVERIFY(worker.step(Queue::Utility));
        QVERIFY(QFile::remove(path));
        QVERIFY(worker.step(Queue::Core));
        QVERIFY(!model.loaded());
        QVERIFY(worker.step(Queue::Utility));
        QVERIFY(!model.loaded());
        while (worker.step(Queue::Utility)) QVERIFY(!model.loaded());
        publish();
        QVERIFY(model.loaded());
        QCOMPARE(PsbtQmlModel::SerializePsbtRaw(*model.psbt()), PsbtQmlModel::SerializePsbtRaw(original));
        QCOMPARE(worker.coreSubmissions(), size_t{1});

        model.requestSummaryWindow(0, 1);
        QVERIFY(model.summaryPending());
        QVERIFY(!worker.step(Queue::Core));
        QVERIFY(worker.step(Queue::Utility));
        QVERIFY(model.summaryPending());
        while (worker.step(Queue::Utility)) QVERIFY(model.summaryPending());
        publish();
        QVERIFY(!model.summaryPending());
        QVERIFY(model.summaryError().isEmpty());
        QCOMPARE(model.summary().size(), 1);
        model.close();
        worker.drain();
        publish();
        worker.drain();
        QVERIFY(worker.quiescent());

        // The standalone wallet facade still offers a file request when no
        // wallet is loaded and drains its detached PSBT aliases on shutdown.
        WalletModel detached;
        QCOMPARE(WritePsbtFile(original, path), QString{});
        const auto request = detached.requestImportPsbtFromFile(path);
        QVERIFY(request);
        QVERIFY(detached.psbtActionBusy());
        QTRY_VERIFY(!detached.psbtActionBusy());
        QCOMPARE(detached.psbtActionId(), request);
        QCOMPARE(detached.psbtActionState(), WalletModel::PsbtActionState::PsbtFailed);
        QCOMPARE(detached.psbtActionError(), QStringLiteral("No wallet is loaded."));
        QVERIFY(!detached.currentTransaction());

        auto* standalone = detached.importedPsbt();
        QCOMPARE(AwaitLoad(*standalone, path), QString{});
        const auto serialized = PsbtQmlModel::SerializePsbtRaw(original);
        auto document = standalone->document();
        QVERIFY(document);
        detached.beginShutdown();
        QCoreApplication::processEvents();
        QVERIFY(!detached.shutdownComplete());
        QCOMPARE(PsbtQmlModel::SerializePsbtRaw(*document), serialized);
        document.reset();
        QTRY_VERIFY(detached.shutdownComplete());
    }

    void walletPsbtDocumentUsesSessionWithSchedulerClosed()
    {
        using execution::Queue;
        ManualStartupExecution worker;
        auto opening = MakeWalletSession(worker.executor(), [] {});
        PsbtQmlModel model{true, nullptr};
        bool drained{false};
        const auto cleanup = qScopeGuard([&] {
            model.close();
            opening->stop(false, [&] { drained = true; });
            worker.drain();
            QVERIFY(drained);
        });
        QVERIFY(opening->start(std::make_shared<PsbtTestWallet>()));
        worker.drain();
        opening->take();
        model.configureSession(opening, {{}, guithread::QueuedPost()});
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("wallet.psbt");
        const auto original = MakeUnsignedPsbt();
        QCOMPARE(WritePsbtFile(original, path), QString{});
        QVERIFY(model.requestLoadFromFile(path));
        QVERIFY(model.busy());
        worker.drain();
        QTRY_VERIFY(model.loaded() && model.canSign());
        QCOMPARE(PsbtQmlModel::SerializePsbtRaw(*model.psbt()), PsbtQmlModel::SerializePsbtRaw(original));
        worker.drain();
        model.requestSummaryWindow(0, 1);
        QVERIFY(model.summaryPending());
        QVERIFY(!worker.step(Queue::Core));
        QVERIFY(worker.step(Queue::Utility));
        QTRY_VERIFY(!model.summaryPending());
        QVERIFY(model.summaryError().isEmpty());
        QCOMPARE(model.summary().size(), 1);

        worker.reject_utility = true;
        model.requestSummaryWindow(0, 1);
        QTRY_VERIFY(!model.summaryPending());
        QVERIFY(!model.summaryError().isEmpty());
        model.requestSummaryWindow(0, 1);
        worker.drain();
        QTRY_VERIFY(!model.summaryPending());
        QVERIFY(model.summaryError().isEmpty());
        QCOMPARE(model.summary().size(), 1);

        auto document = model.document();
        QVERIFY(document);
        model.close();
        opening->stop(false, [&] { drained = true; });
        worker.drain();
        QVERIFY(!drained);
        QCOMPARE(PsbtQmlModel::SerializePsbtRaw(*document), PsbtQmlModel::SerializePsbtRaw(original));
        document.reset();
        worker.drain();
        QVERIFY(drained);
    }

    void manualLoadReadsPathOnItsOriginalCoreTurn()
    {
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        QTemporaryDir directory; QVERIFY(directory.isValid());
        auto model = std::make_unique<PsbtQmlModel>(false,nullptr);
        const auto publish_all = [&] { while (!publications.empty()) { auto turn = std::move(publications.front()); publications.pop_front(); turn(); } };
        const auto cleanup = qScopeGuard([&] { model.reset(); transport.drain(); publish_all(); transport.drain(); });
        model->setFeeServices(ManualPsbtServices(transport, publications));
        auto original = MakeCompletePsbt(); auto replaced = original; replaced.outputs[0].amount=1'200;
        const auto path = directory.filePath("read-on-core.psbt");
        QCOMPARE(WritePsbtFile(original,path),QString{});
        QVERIFY(model->requestLoadFromFile(path));
        QCOMPARE(WritePsbtFile(replaced,path),QString{});
        QVERIFY(!model->loaded());
        QVERIFY(!transport.step(execution::Queue::Core));
        QVERIFY(transport.step(execution::Queue::Utility));
        QCOMPARE(WritePsbtFile(original,path),QString{});
        QVERIFY(transport.step(execution::Queue::Core)); QVERIFY(!model->loaded());
        while (publications.empty()) QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(!model->loaded());
        publish_all(); transport.drain();
        QVERIFY(model->loaded());
        QCOMPARE(PsbtQmlModel::SerializePsbtRaw(*model->psbt()),PsbtQmlModel::SerializePsbtRaw(replaced));
        model.reset(); transport.drain(); QVERIFY(transport.quiescent());
    }

    void manualReadRetirementReportsNotStarted()
    {
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        auto wallet = std::make_shared<PsbtTestWallet>();
        auto opening = MakeWalletSession(transport.executor(), [] {});
        QVERIFY(opening->start(wallet)); transport.drain(); opening->take();
        QTemporaryDir directory; QVERIFY(directory.isValid());
        auto model = std::make_unique<PsbtQmlModel>(true,nullptr);
        const auto publish_all = [&] { while (!publications.empty()) { auto turn = std::move(publications.front()); publications.pop_front(); turn(); } };
        const auto cleanup = qScopeGuard([&] {
            model.reset(); opening->stop(false, {}); transport.drain(); publish_all(); transport.drain();
        });
        model->configureSession(opening,{{},[&](auto turn) { publications.push_back(std::move(turn)); }});
        const auto operation_id = model->requestLoadFromFile(directory.filePath("not-read-after-opening-close.psbt"));
        QVERIFY(operation_id); QVERIFY(model->busy());
        opening->dispose();
        QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(wallet->sign_args.empty()); QVERIFY(!model->loaded());
        transport.drain();
        QCOMPARE(model->phase(),PsbtQmlModel::Phase::Pending);
        publish_all(); transport.drain();
        QVERIFY(!model->busy()); QVERIFY(!model->loaded());
        QCOMPARE(model->phase(),PsbtQmlModel::Phase::Failed);
        QCOMPARE(model->error(),QStringLiteral("The PSBT action did not start."));
        QCOMPARE(wallet->private_accesses,0);
        model.reset(); opening->stop(false, {}); transport.drain(); publish_all(); transport.drain();
        QVERIFY(transport.quiescent());
    }
    void assessedScriptsKeepOriginalExportAndBroadcast_data()
    {
        QTest::addColumn<bool>("nested");
        QTest::addColumn<bool>("close_before_effect");
        for (bool nested : {false, true}) for (bool close : {false, true})
            QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(nested ? "nested" : "witness").arg(close ? "closed" : "live"))) << nested << close;
    }
    void assessedScriptsKeepOriginalExportAndBroadcast()
    {
        QFETCH(bool, nested);
        QFETCH(bool, close_before_effect);
        const auto original = psbtfeefixture::SignedWithoutScripts(nested);
        const auto raw = psbtwork::SerializeRaw(original.document);
        auto expected_document = original.document;
        expected_document.inputs[0].witness_script = original.witness;
        expected_document.inputs[0].redeem_script = original.redeem;
        CMutableTransaction expected;
        QVERIFY(FinalizeAndExtractPSBT(expected_document, expected));
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        auto wallet = std::make_shared<PsbtTestWallet>();
        wallet->private_keys_disabled = true;
        wallet->encrypted = true; wallet->locked = true;
        wallet->on_inspect = [original](PartiallySignedTransaction& document) {
            document.inputs[0].witness_script = original.witness;
            document.inputs[0].redeem_script = original.redeem;
        };
        MockNode node;
        CTransactionRef submitted;
        node.broadcast_transaction_fn = [&](CTransactionRef transaction, CAmount, CFeeRate, std::string&) {
            submitted = std::move(transaction);
            return node::TransactionError::OK;
        };
        auto opening = MakeWalletSession(transport.executor(), [] {});
        QVERIFY(opening->start(wallet)); transport.drain(); opening->take();
        auto model = std::make_unique<PsbtQmlModel>(true, &node);
        model->configureSession(opening, {{}, [&](auto turn) { publications.push_back(std::move(turn)); }});
        const auto publish_all = [&] {
            while (!publications.empty()) {
                auto turn = std::exchange(publications.front(), {});
                publications.pop_front(); turn();
            }
        };
        const auto cleanup = qScopeGuard([&] {
            model.reset(); opening->stop(false, {}); transport.drain(); publish_all(); transport.drain();
        });
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto source_path = directory.filePath("original.psbt");
        QCOMPARE(WritePsbtFile(original.document, source_path), QString{});
        QVERIFY(model->requestLoadFromFile(source_path));
        QVERIFY(!transport.step(execution::Queue::Core));
        QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(transport.step(execution::Queue::Core));
        QCOMPARE(wallet->sign_args, std::vector<bool>{false});
        QVERIFY(!model->loaded());
        while (publications.empty()) QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(!model->loaded());
        publish_all(); transport.drain();
        QVERIFY(model->complete()); QVERIFY(model->canBroadcast()); QVERIFY(!model->canSign());
        QVERIFY(model->psbt());
        QCOMPARE(psbtwork::SerializeRaw(*model->psbt()), raw);
        QCOMPARE(model->psbt()->inputs[0].partial_sigs.size(), size_t{2});
        QVERIFY(model->requestBroadcast());
        if (close_before_effect) { model->close(); opening->dispose(); }
        QVERIFY(transport.step(execution::Queue::Core));
        QCOMPARE(node.calls.broadcastTransaction.load(), 1);
        QVERIFY(submitted);
        QCOMPARE(submitted->GetWitnessHash(), MakeTransactionRef(expected)->GetWitnessHash());
        QCOMPARE(wallet->sign_args, (std::vector<bool>{false}));
        QCOMPARE(wallet->derivation_args, (std::vector<bool>{false}));
        QCOMPARE(wallet->unlock_calls, 0); QCOMPARE(wallet->lock_calls, 0); QVERIFY(wallet->locked);
        QVERIFY(!model->submitted());
        while (!model->submitted()) QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(model->submitted()); // Receipt survives observer close and held GUI.
        QCOMPARE(psbtwork::SerializeRaw(original.document), raw);
        model.reset(); opening->stop(false, {}); transport.drain(); publish_all(); transport.drain();
        QVERIFY(transport.quiescent());
    }
    void assessedBroadcastUsesTheReviewedRevision_data()
    {
        QTest::addColumn<bool>("nested");
        QTest::addColumn<bool>("close_before_effect");
        for (bool nested : {false, true}) for (bool close : {false, true})
            QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(nested ? "nested" : "witness").arg(close ? "closed" : "live"))) << nested << close;
    }
    void assessedBroadcastUsesTheReviewedRevision()
    {
        QFETCH(bool, nested);
        QFETCH(bool, close_before_effect);
        const auto original = psbtfeefixture::SignedWithoutScripts(nested);
        const auto raw = psbtwork::SerializeRaw(original.document);
        auto expected_document = original.document;
        expected_document.inputs[0].witness_script = original.witness;
        expected_document.inputs[0].redeem_script = original.redeem;
        CMutableTransaction expected;
        QVERIFY(FinalizeAndExtractPSBT(expected_document, expected));
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        auto wallet = std::make_shared<PsbtTestWallet>();
        wallet->private_keys_disabled = true;
        wallet->encrypted = true; wallet->locked = true;
        wallet->on_inspect = [original](PartiallySignedTransaction& document) {
            document.inputs[0].witness_script = original.witness;
            document.inputs[0].redeem_script = original.redeem;
        };
        MockNode node;
        CTransactionRef submitted;
        node.broadcast_transaction_fn = [&](CTransactionRef transaction, CAmount, CFeeRate, std::string&) {
            submitted = std::move(transaction);
            return node::TransactionError::OK;
        };
        auto opening = MakeWalletSession(transport.executor(), [] {});
        QVERIFY(opening->start(wallet)); transport.drain(); opening->take();
        auto model = std::make_unique<PsbtQmlModel>(true, &node);
        model->configureSession(opening, {{}, [&](auto turn) { publications.push_back(std::move(turn)); }});
        const auto publish_all = [&] {
            while (!publications.empty()) {
                auto turn = std::exchange(publications.front(), {});
                publications.pop_front(); turn();
            }
        };
        const auto cleanup = qScopeGuard([&] {
            model.reset(); opening->stop(false, {}); transport.drain(); publish_all(); transport.drain();
        });
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto source_path = directory.filePath("original.psbt");
        QCOMPARE(WritePsbtFile(original.document, source_path), QString{});
        QVERIFY(model->requestLoadFromFile(source_path));
        QVERIFY(!transport.step(execution::Queue::Core));
        QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(transport.step(execution::Queue::Core));
        QCOMPARE(wallet->sign_args, std::vector<bool>{false});
        QVERIFY(!model->loaded());
        while (publications.empty()) QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(!model->loaded());
        publish_all(); transport.drain();
        QVERIFY(model->complete()); QVERIFY(model->canBroadcast()); QVERIFY(!model->canSign());
        QVERIFY(model->psbt());
        QCOMPARE(psbtwork::SerializeRaw(*model->psbt()), raw);
        QCOMPARE(model->psbt()->inputs[0].partial_sigs.size(), size_t{2});
        // A later metadata read may fail. The already-reviewed candidate
        // must not depend on repeating that read at the submit boundary.
        wallet->on_inspect = [](PartiallySignedTransaction&) { throw std::runtime_error("metadata unavailable after review"); };
        QVERIFY(model->requestBroadcast());
        if (close_before_effect) { model->close(); opening->dispose(); }
        QVERIFY(transport.step(execution::Queue::Core));
        QCOMPARE(node.calls.broadcastTransaction.load(), 1);
        QVERIFY(submitted);
        QCOMPARE(submitted->GetWitnessHash(), MakeTransactionRef(expected)->GetWitnessHash());
        QCOMPARE(wallet->sign_args, (std::vector<bool>{false}));
        QCOMPARE(wallet->derivation_args, (std::vector<bool>{false}));
        QCOMPARE(wallet->unlock_calls, 0); QCOMPARE(wallet->lock_calls, 0); QVERIFY(wallet->locked);
        QVERIFY(!model->submitted());
        while (!model->submitted()) QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(model->submitted()); // Receipt survives observer close and held GUI.
        QCOMPARE(psbtwork::SerializeRaw(original.document), raw);
        model.reset(); opening->stop(false, {}); transport.drain(); publish_all(); transport.drain();
        QVERIFY(transport.quiescent());
    }
    void authenticatedIncompleteDocumentStillNeedsSigningAuthority_data()
    {
        QTest::addColumn<int>("authority");
        QTest::newRow("private-keys-disabled") << 0;
        QTest::newRow("no-matching-key") << 1;
        QTest::newRow("wallet-fill-failed") << 2;
    }
    void authenticatedIncompleteDocumentStillNeedsSigningAuthority()
    {
        QFETCH(int, authority);
        auto wallet_owner = std::make_shared<PsbtTestWallet>(); auto& wallet = *wallet_owner; MockNode node;
        wallet.private_keys_disabled = authority == 0;
        if (authority != 0) wallet.signable = 0;
        if (authority == 2) wallet.fill_error = common::PSBTError::MISSING_INPUTS;
        PsbtQmlModel model{true, &node}; Configure(model, wallet_owner);
        model.refreshState(); // An absent document has no authority.
        QTemporaryDir directory; QVERIFY(directory.isValid()); const auto path = directory.filePath("partial.psbt");
        QCOMPARE(WritePsbtFile(MakeUnsignedPsbt(), path), QString{});
        QCOMPARE(AwaitLoad(model, path), QString{});
        QVERIFY(!model.canSign()); QVERIFY(!model.canBroadcast());
        model.broadcast(); QVERIFY(AwaitIdle(model));
        QCOMPARE(node.calls.broadcastTransaction.load(), 0);
        if (authority == 0) { model.sign(); QVERIFY(AwaitIdle(model)); }
        model.detachWallet(); model.refreshState(); model.setNode(nullptr);
        QVERIFY(!model.canSign()); QVERIFY(!model.canBroadcast());
    }

    void capturedLongPasswordUsesOriginalActionAndNativeMaterialization_data()
    {
        QTest::addColumn<bool>("close_before_effect");
        QTest::newRow("held-gui-result")<<false;
        QTest::newRow("original-action-after-close")<<true;
    }
    void capturedLongPasswordUsesOriginalActionAndNativeMaterialization()
    {
        QFETCH(bool, close_before_effect);
        ManualStartupExecution worker;
        std::deque<std::function<void()>> publications;
        const auto publish_all = [&] {
            while (!publications.empty()) {
                auto turn = std::move(publications.front());
                publications.pop_front();
                turn();
            }
        };
        auto wallet = std::make_shared<PsbtTestWallet>();
        wallet->encrypted = true;
        wallet->locked = true;
        wallet->expected_password = std::string(40'000, 'x');
        auto opening = MakeWalletSession(worker.executor(), [] {});

        PsbtQmlModel model{true, nullptr};
        bool drained{false};
        const auto finish = qScopeGuard([&] {
            model.detachWallet();
            opening->stop(false, {});
            worker.drain();
            publish_all();
        });
        QVERIFY(opening->start(wallet));
        worker.drain();
        opening->take();
        model.configureSession(opening, {{}, [&](auto turn) {
            publications.push_back(std::move(turn));
        }});

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("long-secret.psbt");
        QCOMPARE(WritePsbtFile(MakeUnsignedPsbt(), path), QString{});
        QVERIFY(model.requestLoadFromFile(path));
        worker.drain();
        publish_all();
        QVERIFY(model.canSign());

        QString original = QString::fromStdString(wallet->expected_password);
        const auto operation_id = model.requestSignWithPassphrase(original);
        QVERIFY(operation_id);
        QCOMPARE(wallet->unlock_calls, 0);
        original.fill(QChar{'y'});
        if (close_before_effect) {
            model.detachWallet();
            opening->dispose();
        }
        QVERIFY(worker.step(execution::Queue::Core));
        QCOMPARE(wallet->unlock_calls, 1);
        QCOMPARE(wallet->observed_password, wallet->expected_password);
        QCOMPARE(wallet->lock_calls, 1);
        QVERIFY(wallet->locked);
        if (!close_before_effect) QVERIFY(model.busy());

        worker.drain();
        QSignalSpy notices{&model, &PsbtQmlModel::changed};
        publish_all();
        if (close_before_effect) {
            QCOMPARE(notices.size(), 0);
        } else {
            QCOMPARE(model.operationId(), operation_id);
            QCOMPARE(model.phase(), PsbtQmlModel::Phase::Ready);
            QCOMPARE(wallet->private_accesses, 0);
            model.detachWallet();
        }
        opening->stop(false, [&] { drained = true; });
        worker.drain();
        publish_all();
        QVERIFY(drained);
        QVERIFY(worker.quiescent());
    }

    void feeProofCannotOutliveDocument_data()
    {
        QTest::addColumn<int>("scenario");
        const std::array names{"success", "unknown", "throw", "rejected", "cleared", "replaced", "destroyed", "detached", "node-changed"};
        for (int i = 0; i < int(names.size()); ++i) QTest::newRow(names[i]) << i;
    }
    void nodeObservationAndSubmissionHaveSeparateHeldOutcomes_data()
    {
        QTest::addColumn<bool>("spend_before_native");
        QTest::newRow("spend-after-started-before-native") << true;
        QTest::newRow("later-spend-cannot-rewrite-accepted-broadcast") << false;
    }
    void nodeObservationAndSubmissionHaveSeparateHeldOutcomes()
    {
        QFETCH(bool, spend_before_native);
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        bool spent{false}; int policy_reads{0};
        MockNode node;
        node.broadcast_transaction_fn = [](CTransactionRef, CAmount, CFeeRate, std::string&) { return node::TransactionError::OK; };
        auto model = std::make_unique<PsbtQmlModel>(false, &node);
        auto services = ManualPsbtServices(transport, publications);
        services.policy = [&](CTransactionRef, CAmount) { ++policy_reads; psbtpolicy::TxInfo tx_info; tx_info.observed = true; tx_info.missing_inputs = spent; return tx_info; };
        model->setFeeServices(std::move(services));
        const auto publish = [&] { while (!publications.empty()) { auto turn = std::exchange(publications.front(), {}); publications.pop_front(); turn(); } };
        const auto cleanup = qScopeGuard([&] { model.reset(); transport.drain(); publish(); transport.drain(); });
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("policy.psbt");
        QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});
        QVERIFY(model->requestLoadFromFile(path)); QCOMPARE(policy_reads, 0);
        QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(transport.step(execution::Queue::Core)); QCOMPARE(policy_reads, 1); QVERIFY(!model->loaded());
        while (publications.empty()) QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(!model->loaded());
        publish(); transport.drain(); QVERIFY(model->canBroadcast());
        QCOMPARE(model->nodeReadiness(), PsbtQmlModel::NodeReadiness::NoKnownObstacle);
        const auto operation_id = model->requestBroadcast(); QVERIFY(operation_id); QCOMPARE(policy_reads, 1);
        spent = spend_before_native;
        QVERIFY(transport.step(execution::Queue::Core)); QCOMPARE(policy_reads, 2);
        QCOMPARE(node.calls.broadcastTransaction.load(), spend_before_native ? 0 : 1);
        QVERIFY(!model->submitted());
        spent = true; // A later observation cannot rewrite the actual effect receipt.
        while (publications.empty()) QVERIFY(transport.step(execution::Queue::Utility));
        QCOMPARE(model->submitted(), !spend_before_native);
        QVERIFY(model->busy()); // GUI publication is still held.
        publish(); transport.drain();
        QVERIFY(!model->busy()); QVERIFY(!model->canBroadcast());
        QCOMPARE(model->operationId(), operation_id);
        if (spend_before_native) QVERIFY(model->error().contains(QStringLiteral("spent")));
        else QVERIFY(model->error().isEmpty());
        QCOMPARE(policy_reads, 2);
        model.reset(); transport.drain(); publish(); transport.drain(); QVERIFY(transport.quiescent());
    }
    void acceptedRawResultIsReleasedOnNative()
    {
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        MockNode node;
        std::weak_ptr<const CTransaction> native_transaction;
        node.broadcast_transaction_fn = [&](CTransactionRef transaction, CAmount, CFeeRate, std::string&) {
            native_transaction = transaction;
            return node::TransactionError::OK;
        };
        auto model = std::make_unique<PsbtQmlModel>(false, &node);
        model->setFeeServices(ManualPsbtServices(transport, publications));
        const auto publish = [&] { while (!publications.empty()) { auto turn = std::exchange(publications.front(), {}); publications.pop_front(); turn(); } };
        const auto cleanup = qScopeGuard([&] { model.reset(); transport.drain(); publish(); transport.drain(); });
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("retained-result.psbt");
        QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});
        QVERIFY(model->requestLoadFromFile(path)); transport.drain(); publish(); transport.drain();
        QVERIFY(model->canBroadcast());
        QVERIFY(model->requestBroadcast());
        QVERIFY(transport.step(execution::Queue::Core)); QVERIFY(!native_transaction.expired());
        while (publications.empty()) QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(model->submitted());
        publish();
        // GUI projection releases only the cleanup lease. Actual transaction
        // destruction stays queued until the controlled Native cleanup turn.
        QVERIFY(!native_transaction.expired());
        for (int step = 0; step < 8 && !native_transaction.expired(); ++step) QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(native_transaction.expired());
        transport.drain(); model.reset(); transport.drain(); publish(); transport.drain();
        QVERIFY(transport.quiescent());
    }
    void acceptedBroadcastAndDrainDoNotRequireGuiPublication()
    {
        ManualStartupExecution transport;
        std::deque<std::function<void()>> publications;
        MockNode node;
        QString actually_submitted;
        node.broadcast_transaction_fn = [&](CTransactionRef tx, CAmount, CFeeRate, std::string&) {
            actually_submitted = QString::fromStdString(tx->GetHash().ToString());
            return node::TransactionError::OK;
        };
        PsbtQmlModel model{false, &node};
        model.setFeeServices(ManualPsbtServices(transport, publications));
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("complete.psbt");
        QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});
        QVERIFY(model.requestLoadFromFile(path));
        QVERIFY(!model.loaded());
        QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(transport.step(execution::Queue::Core));
        QVERIFY(!model.loaded());
        while (publications.empty()) QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(!model.loaded()); QCOMPARE(publications.size(), size_t{1});
        auto publish = std::move(publications.front()); publications.pop_front(); publish();
        QVERIFY(model.loaded()); QVERIFY(model.canBroadcast());
        QVERIFY(model.requestBroadcast());
        QVERIFY(!model.requestBroadcast());
        QCOMPARE(node.calls.broadcastTransaction.load(), 0);
        QVERIFY(transport.step(execution::Queue::Core));
        QCOMPARE(node.calls.broadcastTransaction.load(), 1);
        QVERIFY(!model.submitted());
        model.detachWallet();
        while (publications.empty()) QVERIFY(transport.step(execution::Queue::Utility));
        QVERIFY(model.submitted());
        QCOMPARE(model.submittedTxid(), actually_submitted);
        QVERIFY(!model.canBroadcast());
        QVERIFY(!publications.empty()); // Completion presentation remains held.
        transport.drain();
        QVERIFY(transport.quiescent());
        QCOMPARE(node.calls.broadcastTransaction.load(), 1);
    }
    void feeProofCannotOutliveDocument()
    {
        QFETCH(int, scenario);
        ManualStartupExecution environment;
        std::deque<std::function<void()>> publications;
        const auto publish_all = [&] {
            while (!publications.empty()) {
                auto publish = std::move(publications.front());
                publications.pop_front();
                publish();
            }
        };
        auto wallet = std::make_shared<PsbtTestWallet>();
        auto opening = MakeWalletSession(environment.executor(), [] {});
        QVERIFY(opening->start(wallet)); environment.drain(); opening->take();
        auto model = std::make_unique<PsbtQmlModel>(true, nullptr);
        auto document = psbtfeefixture::Legacy(2, false);
        psbtfee::Outputs actual;
        for (auto& input : document.inputs) {
            actual.emplace(input.GetOutPoint(), input.non_witness_utxo->vout[input.prev_out]);
            input.witness_utxo = input.non_witness_utxo->vout[input.prev_out]; input.non_witness_utxo = nullptr;
        }
        int reads{0};
        model->configureSession(opening, {
            [&reads, &actual, scenario](const COutPoint& outpoint) -> std::optional<CTxOut> {
                ++reads;
                if (scenario == 1) return {};
                if (scenario == 2) throw std::runtime_error("lookup failed");
                return actual.at(outpoint);
            }, [&](auto callback) { publications.push_back(std::move(callback)); }});
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("needs-proof.psbt");
        QCOMPARE(WritePsbtFile(document, path), QString{});
        environment.reject_core = scenario == 3;
        QVERIFY(model->requestLoadFromFile(path));
        QCOMPARE(reads, 0); QVERIFY(!model->loaded()); QVERIFY(!model->canBroadcast());
        if (scenario == 3) {
            environment.drain(); publish_all();
            QCOMPARE(reads, 0); QVERIFY(!model->loaded()); QVERIFY(!model->error().isEmpty());
        } else {
            QVERIFY(environment.step(execution::Queue::Utility));
            QCOMPARE(reads, 0);
            QVERIFY(environment.step(execution::Queue::Core));
            QVERIFY(reads > 0); QVERIFY(!model->loaded());
            while (publications.empty()) QVERIFY(environment.step(execution::Queue::Utility));
            QVERIFY(!model->loaded());
            if (scenario == 4) model->clear();
            if (scenario == 5) {
                const auto replacement = directory.filePath("replacement.psbt");
                QCOMPARE(WritePsbtFile(MakeUnsignedPsbt(), replacement), QString{});
                QVERIFY(model->requestLoadFromFile(replacement));
            }
            if (scenario == 6) model.reset();
            if (scenario == 7) model->detachWallet();
            if (scenario == 8) { MockNode replacement; model->setNode(&replacement); model->setNode(nullptr); }
            environment.drain(); publish_all();
            if (scenario == 0) { QVERIFY(model->loaded()); QVERIFY(model->canBroadcast()); }
            if (scenario == 1 || scenario == 2) { QVERIFY(model->loaded()); QVERIFY(!model->canBroadcast()); QVERIFY(!model->error().isEmpty()); }
            if (scenario == 4 || scenario == 7 || scenario == 8) { QVERIFY(!model->loaded()); QVERIFY(!model->canBroadcast()); }
            if (scenario == 5) { QVERIFY(model->loaded()); QVERIFY(!model->canBroadcast()); }
        }
        if (model) model->detachWallet();
        model.reset();
        opening->stop(false, {}); environment.drain(); publish_all();
        QVERIFY(environment.quiescent());
    }

    void invalidDataCannotRenderOrSign_data()
    {
        QTest::addColumn<int>("mutation");
        QTest::newRow("invalid-output") << 0;
        QTest::newRow("incompatible-timelocks") << 1;
        QTest::newRow("duplicate-input") << 2;
        QTest::newRow("contradictory-amount") << 3;
    }
    void invalidDataCannotRenderOrSign()
    {
        QFETCH(int, mutation);
        auto psbt = psbtfeefixture::Legacy(2, false);
        switch (mutation) {
        case 0: psbt.outputs[0].amount = MAX_MONEY + 1; break;
        case 1: psbt.inputs[0].time_locktime = 500000001; psbt.inputs[1].height_locktime = 42; break;
        case 2: psbt.inputs[1].prev_out = psbt.inputs[0].prev_out; break;
        case 3: psbt.inputs[0].witness_utxo = psbt.inputs[0].non_witness_utxo->vout[0]; --psbt.inputs[0].witness_utxo.nValue; break;
        }
        auto wallet_owner = std::make_shared<PsbtTestWallet>(); auto& wallet = *wallet_owner; MockNode node; PsbtQmlModel model{true, &node}; Configure(model, wallet_owner);
        QTemporaryDir directory; QVERIFY(directory.isValid()); const auto path = directory.filePath("invalid.psbt");
        QCOMPARE(WritePsbtFile(psbt, path), QString{});
        QCOMPARE(AwaitLoad(model, path), QString{});
        QVERIFY(model.loaded()); QVERIFY(!model.canSign()); QVERIFY(!model.canBroadcast());
        QVERIFY(!model.error().isEmpty()); QVERIFY(!model.summary().isEmpty());
        model.sign(); QVERIFY(AwaitIdle(model)); model.broadcast(); QVERIFY(AwaitIdle(model));
        QVERIFY(wallet.sign_args.empty()); QCOMPARE(node.calls.broadcastTransaction.load(), 0);
    }
    void unknownFeeBlocksDirectSigning()
    {
        auto wallet_owner = std::make_shared<PsbtTestWallet>(); auto& wallet = *wallet_owner; MockNode node; PsbtQmlModel model{true, &node}; Configure(model, wallet_owner);
        QTemporaryDir directory; QVERIFY(directory.isValid()); const auto path = directory.filePath("unknown.psbt");
        QCOMPARE(WritePsbtFile(psbtfeefixture::Legacy(2, true), path), QString{});
        QCOMPARE(AwaitLoad(model, path), QString{});
        QVERIFY(!model.canSign()); QVERIFY(!model.canBroadcast());
        model.sign(); QVERIFY(AwaitIdle(model)); model.broadcast(); QVERIFY(AwaitIdle(model));
        QCOMPARE(std::count(wallet.sign_args.begin(), wallet.sign_args.end(), true), 0);
        QCOMPARE(node.calls.broadcastTransaction.load(), 0);
    }
    void signerFailurePreservesAuthenticatedPartialSignatures_data()
    {
        QTest::addColumn<bool>("throws");
        QTest::newRow("reported-error") << false;
        QTest::newRow("exception-after-signing") << true;
    }
    void signerFailurePreservesAuthenticatedPartialSignatures()
    {
        QFETCH(bool, throws);
        auto wallet_owner = std::make_shared<PsbtTestWallet>(); auto& wallet = *wallet_owner;
        PsbtQmlModel model{true, nullptr}; Configure(model, wallet_owner);
        const auto signed_document = psbtfeefixture::Legacy(2, false);
        auto partial = signed_document;
        for (auto& input : partial.inputs) { input.final_script_sig.clear(); input.final_script_witness.SetNull(); }
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("partial.psbt");
        QCOMPARE(WritePsbtFile(partial, path), QString{});
        QCOMPARE(AwaitLoad(model, path), QString{});
        QVERIFY(model.canSign());
        wallet.on_sign = [&](PartiallySignedTransaction& document) {
            document.inputs[0] = signed_document.inputs[0];
            if (throws) throw std::runtime_error("signer failed after adding a valid signature");
        };
        if (!throws) wallet.fill_error = common::PSBTError::MISSING_INPUTS;
        QVERIFY(model.requestSign()); QVERIFY(AwaitIdle(model));
        QVERIFY(model.loaded()); QVERIFY(!model.complete()); QVERIFY(!model.canBroadcast());
        QVERIFY(!model.error().isEmpty());
        QVERIFY(model.psbt()->inputs[0].final_script_sig == signed_document.inputs[0].final_script_sig);
        QVERIFY(model.psbt()->inputs[1].final_script_sig.empty());
        QCOMPARE(model.psbt()->GetUnsignedTx()->GetHash(), signed_document.GetUnsignedTx()->GetHash());
        QCOMPARE(wallet.private_accesses, 0);
    }
    void signingCannotReplaceApprovedFeeMetadata()
    {
        auto wallet_owner = std::make_shared<PsbtTestWallet>(); auto& wallet = *wallet_owner; MockNode node; PsbtQmlModel model{true, &node}; Configure(model, wallet_owner);
        QTemporaryDir directory; QVERIFY(directory.isValid()); const auto path = directory.filePath("approved.psbt");
        const auto approved = psbtfeefixture::Legacy(2, false);
        auto incomplete = approved;
        incomplete.inputs[1].final_script_sig.clear(); incomplete.inputs[1].final_script_witness.SetNull();
        QCOMPARE(WritePsbtFile(incomplete, path), QString{});
        QCOMPARE(AwaitLoad(model, path), QString{});
        wallet.on_sign = [](PartiallySignedTransaction& psbt) {
            auto& input = psbt.inputs[1];
            input.witness_utxo = input.non_witness_utxo->vout[input.prev_out];
            input.witness_utxo.nValue -= psbtfeefixture::ACTUAL_FEE - 1;
            input.non_witness_utxo = nullptr;
        };
        model.sign(); QVERIFY(AwaitIdle(model));
        QCOMPARE(model.error(), QString("The transaction fee changed after review."));
        QVERIFY(model.psbt()->inputs[1].non_witness_utxo);
        QCOMPARE(model.psbt()->inputs[1].non_witness_utxo->GetHash(), approved.inputs[1].non_witness_utxo->GetHash());
        QCOMPARE(node.calls.broadcastTransaction.load(), 0);
        wallet.on_sign = [approved](PartiallySignedTransaction& candidate) { candidate.inputs[1] = approved.inputs[1]; };
        model.sign(); QVERIFY(AwaitIdle(model)); QVERIFY(model.canBroadcast());
    }
    void legacyFeeMetadataCannotEnableBroadcast_data()
    {
        QTest::addColumn<uint>("version"); QTest::addColumn<bool>("forged");
        for (uint version : {0U, 2U}) for (bool forged : {false, true}) {
            const auto name = QString("v%1-%2").arg(version).arg(forged ? "forged" : "control").toUtf8();
            QTest::newRow(name.constData()) << version << forged;
        }
    }
    void legacyFeeMetadataCannotEnableBroadcast()
    {
        QFETCH(uint, version); QFETCH(bool, forged);
        MockNode node;
        node.broadcast_transaction_fn = [](CTransactionRef, CAmount, CFeeRate, std::string&) { return node::TransactionError::OK; };
        PsbtQmlModel model{false, &node};
        auto psbt = psbtfeefixture::Legacy(version, forged);
        CMutableTransaction extracted;
        QVERIFY(FinalizeAndExtractPSBT(psbt, extracted));
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("legacy.psbt");
        QCOMPARE(WritePsbtFile(psbt, path), QString{});
        QCOMPARE(AwaitLoad(model, path), QString{});
        QVERIFY(model.complete());
        QCOMPARE(model.signaturesVerified(), !forged);
        const bool can_broadcast = model.canBroadcast();
        model.broadcast(); QVERIFY(AwaitIdle(model));
        if (forged) {
            QVERIFY(!can_broadcast); QCOMPARE(node.calls.broadcastTransaction.load(), 0);
            QVERIFY(model.summary().contains(QString("Transaction fee is not available.")));
        } else {
            QVERIFY(can_broadcast); QCOMPARE(node.calls.broadcastTransaction.load(), 1);
            QVERIFY(model.summary().join(' ').contains("0.00500000 BTC"));
        }
    }
    void initTestCase();
    void cleanupTestCase() { m_ecc_context.reset(); }
    void loadsRawAndBase64Psbt();
    void invalidFileSetsErrorAndClearResetsState();
    void signUsesInjectedWallet();
    void loadPreservesPsbtMetadata();
    void broadcastsCompletePsbt();
};

void PsbtQmlModelTests::initTestCase()
{
    SelectParams(ChainType::MAIN);
    m_ecc_context = std::make_unique<ECC_Context>();
}

void PsbtQmlModelTests::loadsRawAndBase64Psbt()
{
    auto wallet_owner = std::make_shared<PsbtTestWallet>();
    PsbtQmlModel model{true, nullptr}; Configure(model, wallet_owner);
    const PartiallySignedTransaction psbt{MakeUnsignedPsbt()};

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString raw_path{temp_dir.filePath(QStringLiteral("raw.psbt"))};
    QCOMPARE(WritePsbtFile(psbt, raw_path), QString{});
    QCOMPARE(AwaitLoad(model, raw_path), QString{});
    QVERIFY(model.loaded());
    QVERIFY(model.canSign());
    QCOMPARE(model.couldSignInputCount(), 1);
    QCOMPARE(model.unsignedInputCount(), 1);
    const auto original_summary = model.summary();
    QVERIFY(original_summary.size() > 1);
    model.requestSummaryWindow(1, 1);
    QVERIFY(model.summaryPending());
    QTRY_VERIFY_WITH_TIMEOUT(!model.summaryPending(), 5000);
    QCOMPARE(model.summary(), original_summary.mid(1, 1));
    QVERIFY(model.summaryError().isEmpty());

    const QString base64_path{temp_dir.filePath(QStringLiteral("base64.psbt"))};
    QFile base64_file{base64_path};
    QVERIFY(base64_file.open(QIODevice::WriteOnly));
    const QByteArray base64{PsbtQmlModel::SerializePsbtRaw(psbt).toBase64()};
    QCOMPARE(base64_file.write(base64), base64.size());
    base64_file.close();

    model.clear();
    QCOMPARE(AwaitLoad(model, base64_path), QString{});
    QVERIFY(model.loaded());
    QCOMPARE(model.unsignedInputCount(), 1);
}

void PsbtQmlModelTests::invalidFileSetsErrorAndClearResetsState()
{
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{temp_dir.filePath(QStringLiteral("invalid.psbt"))};
    QFile file{path};
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("not a psbt"), 10LL);
    file.close();

    PsbtQmlModel model{false, nullptr};
    QVERIFY(!AwaitLoad(model, path).isEmpty());
    QVERIFY(!model.loaded());
    QVERIFY(!model.error().isEmpty());

    model.clear();
    QVERIFY(model.error().isEmpty());
    QVERIFY(model.status().isEmpty());
}

void PsbtQmlModelTests::signUsesInjectedWallet()
{
    auto wallet_owner = std::make_shared<PsbtTestWallet>(); auto& wallet = *wallet_owner;
    PsbtQmlModel model{true, nullptr}; Configure(model, wallet_owner);

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{temp_dir.filePath(QStringLiteral("unsigned.psbt"))};
    QCOMPARE(WritePsbtFile(MakeUnsignedPsbt(), path), QString{});
    QCOMPARE(AwaitLoad(model, path), QString{});

    wallet.encrypted=true;wallet.locked=true;wallet.expected_password=std::string(40'000,'p');
    QVERIFY(model.requestSignWithPassphrase(QString::fromStdString(wallet.expected_password)));QVERIFY(AwaitIdle(model));
    QCOMPARE(wallet.unlock_calls,1);QCOMPARE(wallet.observed_password,wallet.expected_password);
    QVERIFY(wallet.unlock_thread!=QThread::currentThread());QVERIFY(wallet.locked);
    QVERIFY(wallet.effect_thread != QThread::currentThread());
    QCOMPARE(wallet.private_accesses, 0);
    QCOMPARE(wallet.sign_args, std::vector<bool>({false, true, false}));
    QVERIFY(model.status().contains(QStringLiteral("Signed 1 input")));
}

void PsbtQmlModelTests::loadPreservesPsbtMetadata()
{
    PartiallySignedTransaction psbt{MakeUnsignedPsbt()};
    psbt.unknown[{0x50}] = {0x01};
    psbt.inputs[0].unknown[{0x51}] = {0x02};
    psbt.outputs[0].unknown[{0x52}] = {0x03};

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString source_path{temp_dir.filePath(QStringLiteral("source.psbt"))};
    QCOMPARE(WritePsbtFile(psbt, source_path), QString{});

    auto model = std::make_unique<PsbtQmlModel>(false, nullptr);
    QCOMPARE(AwaitLoad(*model, source_path), QString{});

    auto loaded = model->document();
    QVERIFY(loaded);
    QCOMPARE(loaded->unknown, psbt.unknown);
    QCOMPARE(loaded->inputs[0].unknown, psbt.inputs[0].unknown);
    QCOMPARE(loaded->outputs[0].unknown, psbt.outputs[0].unknown);

    model.reset();
    const auto joined = std::make_shared<bool>(false);
    WaitForThreadJoins(this, [joined] { *joined = true; });
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
    QVERIFY(!*joined);
    QCOMPARE(loaded->unknown, psbt.unknown);
    loaded.reset();
    QTRY_VERIFY(*joined);
}

void PsbtQmlModelTests::broadcastsCompletePsbt()
{
    MockNode node;
    CAmount maximum_fee{-1}; CFeeRate maximum_rate;
    node.broadcast_transaction_fn = [&](CTransactionRef, CAmount fee, CFeeRate rate, std::string&) {
        maximum_fee = fee; maximum_rate = rate;
        return node::TransactionError::OK;
    };

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{temp_dir.filePath(QStringLiteral("complete.psbt"))};
    QCOMPARE(WritePsbtFile(MakeCompletePsbt(), path), QString{});

    PsbtQmlModel model{false, &node};
    QCOMPARE(AwaitLoad(model, path), QString{});
    QVERIFY(model.complete());
    QVERIFY(model.canBroadcast());

    model.broadcast(); QVERIFY(AwaitIdle(model));
    QVERIFY(model.submitted());
    QVERIFY(!model.submittedTxid().isEmpty());
    QVERIFY(model.status().startsWith(QStringLiteral("Transaction accepted by the local node.")));
    QCOMPARE(node.calls.broadcastTransaction.load(), 1);
    QCOMPARE(maximum_fee, node::DEFAULT_MAX_RAW_TX_FEE_RATE.GetFeePerK());
    QCOMPARE(maximum_rate, node::DEFAULT_MAX_RAW_TX_FEE_RATE);
}

#ifdef BITCOINQML_NO_TEST_MAIN
#include <test/qt_test_registry.h>
BITCOINQML_REGISTER_QT_TEST(PsbtQmlModelTests)
#else
QTEST_MAIN(PsbtQmlModelTests)
#endif
#include <test_psbtqmlmodel.moc>
