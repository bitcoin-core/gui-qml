// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <QtTest/QtTest>

#include <qml/models/bumptransactionmodel.h>
#include <qml/threadpool.h>
#include <qml/walletsession.h>
#include <test/mocks/mockwallet.h>

#include <QCoreApplication>
#include <QSignalSpy>
#include <QThread>

#include <atomic>
#include <memory>

namespace {
const auto TEST_TXID = QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");

struct BumpHarness {
    execution::ThreadPool pool;
    MockWallet* wallet{nullptr};
    std::shared_ptr<WalletSession> session;
    BumpTransactionModel model;

    explicit BumpHarness(std::unique_ptr<MockWallet> w)
        : wallet(w.get())
        , session(WalletSession::Create(pool, std::move(w)))
        , model(session)
    {
    }
    ~BumpHarness()
    {
        model.detachWallet();
        if (session) session->close();
    }
};

std::unique_ptr<MockWallet> MakeBumpableWallet()
{
    auto wallet = std::make_unique<MockWallet>();
    wallet->transaction_can_be_bumped_fn = [](const Txid&) { return true; };
    return wallet;
}
} // namespace

class BumpTransactionModelTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void stateIsIdleByDefault()
    {
        BumpHarness h(MakeBumpableWallet());
        QCOMPARE(h.model.state(), BumpTransactionModel::Idle);
    }

    void prepareFeeBump_transitionsToNeedsConfirmation()
    {
        auto wallet = MakeBumpableWallet();
        wallet->create_bump_transaction_fn = [](const Txid&, const wallet::CCoinControl&, std::vector<bilingual_str>&,
                                                CAmount& old_fee, CAmount& new_fee, CMutableTransaction&) {
            old_fee = 500;
            new_fee = 1000;
            return true;
        };

        BumpHarness h(std::move(wallet));
        QSignalSpy stateSpy(&h.model, &BumpTransactionModel::stateChanged);

        h.model.prepareFeeBump(TEST_TXID, 1);

        QTRY_COMPARE(h.model.state(), BumpTransactionModel::NeedsConfirmation);
        QVERIFY(stateSpy.count() >= 2); // Idle -> Preparing -> NeedsConfirmation
    }

    void prepareFeeBump_populatesFees()
    {
        auto wallet = MakeBumpableWallet();
        wallet->create_bump_transaction_fn = [](const Txid&, const wallet::CCoinControl&, std::vector<bilingual_str>&,
                                                CAmount& old_fee, CAmount& new_fee, CMutableTransaction&) {
            old_fee = 500;
            new_fee = 1000;
            return true;
        };

        BumpHarness h(std::move(wallet));
        h.model.prepareFeeBump(TEST_TXID, 1);

        QTRY_COMPARE(h.model.state(), BumpTransactionModel::NeedsConfirmation);
        QVERIFY(!h.model.oldFee().isEmpty());
        QVERIFY(!h.model.newFee().isEmpty());
        QVERIFY(!h.model.feeIncrease().isEmpty());
    }

    void prepareFeeBump_failureSetsErrorState()
    {
        auto wallet = MakeBumpableWallet();
        wallet->create_bump_transaction_fn = [](const Txid&, const wallet::CCoinControl&, std::vector<bilingual_str>& errors,
                                                CAmount&, CAmount&, CMutableTransaction&) {
            errors.emplace_back(Untranslated("insufficient fee"));
            return false;
        };

        BumpHarness h(std::move(wallet));
        h.model.prepareFeeBump(TEST_TXID, 1);

        QTRY_COMPARE(h.model.state(), BumpTransactionModel::Failed);
        QVERIFY(!h.model.errorText().isEmpty());
    }

    void prepareFeeBump_invalidTxidFails()
    {
        BumpHarness h(MakeBumpableWallet());
        h.model.prepareFeeBump(QStringLiteral("not-a-txid"), 1);
        QCOMPARE(h.model.state(), BumpTransactionModel::Failed);
    }

    void prepareFeeBump_nullWalletFails()
    {
        BumpTransactionModel model(nullptr);
        model.prepareFeeBump(TEST_TXID, 1);
        QCOMPARE(model.state(), BumpTransactionModel::Failed);
    }

    void confirmFeeBump_signsAndCommits()
    {
        std::atomic<bool> saw_gui_thread{false};
        const auto check_off_gui = [&saw_gui_thread] {
            if (QThread::currentThread() == QCoreApplication::instance()->thread()) {
                saw_gui_thread.store(true);
            }
        };
        auto wallet = MakeBumpableWallet();
        wallet->create_bump_transaction_fn = [check_off_gui](const Txid&, const wallet::CCoinControl&, std::vector<bilingual_str>&,
                                                CAmount& old_fee, CAmount& new_fee, CMutableTransaction&) {
            check_off_gui();
            old_fee = 500;
            new_fee = 1000;
            return true;
        };
        wallet->sign_bump_transaction_fn = [check_off_gui](CMutableTransaction&) { check_off_gui(); return true; };
        wallet->commit_bump_transaction_fn = [check_off_gui](const Txid&, CMutableTransaction&&, std::vector<bilingual_str>&, Txid& bumped_txid) {
            check_off_gui();
            bumped_txid = Txid::FromUint256(*uint256::FromHex("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"));
            return true;
        };

        BumpHarness h(std::move(wallet));
        h.model.prepareFeeBump(TEST_TXID, 1);
        QTRY_COMPARE(h.model.state(), BumpTransactionModel::NeedsConfirmation);

        h.model.confirmFeeBump();

        QTRY_COMPARE(h.model.state(), BumpTransactionModel::Succeeded);
        QVERIFY(!h.model.newTxid().isEmpty());
        QVERIFY(!saw_gui_thread.load());
    }

    void confirmFeeBump_signFailureDoesNotCommit()
    {
        auto wallet = MakeBumpableWallet();
        wallet->create_bump_transaction_fn = [](const Txid&, const wallet::CCoinControl&, std::vector<bilingual_str>&,
                                                CAmount& old_fee, CAmount& new_fee, CMutableTransaction&) {
            old_fee = 500;
            new_fee = 1000;
            return true;
        };
        wallet->sign_bump_transaction_fn = [](CMutableTransaction&) { return false; };

        BumpHarness h(std::move(wallet));
        h.model.prepareFeeBump(TEST_TXID, 1);
        QTRY_COMPARE(h.model.state(), BumpTransactionModel::NeedsConfirmation);

        h.model.confirmFeeBump();

        QTRY_COMPARE(h.model.state(), BumpTransactionModel::Failed);
        QCOMPARE(h.wallet->calls.commitBumpTransaction.load(), 0);
    }

    void confirmFeeBump_rejectsWhenNotReady()
    {
        BumpHarness h(MakeBumpableWallet());
        h.model.confirmFeeBump();
        QCOMPARE(h.model.state(), BumpTransactionModel::Idle);
    }

    void confirmFeeBump_rechecksEligibility()
    {
        auto wallet = MakeBumpableWallet();
        wallet->create_bump_transaction_fn = [](const Txid&, const wallet::CCoinControl&, std::vector<bilingual_str>&,
                                                CAmount& old_fee, CAmount& new_fee, CMutableTransaction&) {
            old_fee = 500;
            new_fee = 1000;
            return true;
        };

        BumpHarness h(std::move(wallet));
        h.model.prepareFeeBump(TEST_TXID, 1);
        QTRY_COMPARE(h.model.state(), BumpTransactionModel::NeedsConfirmation);

        h.wallet->transaction_can_be_bumped_fn = [](const Txid&) { return false; };
        h.model.confirmFeeBump();

        QTRY_COMPARE(h.model.state(), BumpTransactionModel::Failed);
    }

    void reset_clearsState()
    {
        auto wallet = MakeBumpableWallet();
        wallet->create_bump_transaction_fn = [](const Txid&, const wallet::CCoinControl&, std::vector<bilingual_str>&,
                                                CAmount& old_fee, CAmount& new_fee, CMutableTransaction&) {
            old_fee = 500;
            new_fee = 1000;
            return true;
        };

        BumpHarness h(std::move(wallet));
        h.model.prepareFeeBump(TEST_TXID, 1);
        QTRY_COMPARE(h.model.state(), BumpTransactionModel::NeedsConfirmation);

        h.model.reset();

        QCOMPARE(h.model.state(), BumpTransactionModel::Idle);
        QVERIFY(h.model.newTxid().isEmpty());
        QVERIFY(h.model.errorText().isEmpty());
    }

    void feesFollowDisplayUnit()
    {
        auto wallet = MakeBumpableWallet();
        wallet->create_bump_transaction_fn = [](const Txid&, const wallet::CCoinControl&, std::vector<bilingual_str>&,
                                                CAmount& old_fee, CAmount& new_fee, CMutableTransaction&) {
            old_fee = 500;
            new_fee = 1'500;
            return true;
        };

        BumpHarness h(std::move(wallet));
        h.model.prepareFeeBump(TEST_TXID, 1);
        QTRY_COMPARE(h.model.state(), BumpTransactionModel::NeedsConfirmation);
        QVERIFY(h.model.oldFee().contains(QStringLiteral("BTC")));

        h.model.setDisplayUnit(3); // SAT
        QVERIFY(h.model.oldFee().contains(QStringLiteral("500")));
        QVERIFY(h.model.oldFee().contains(QStringLiteral("sats")));
        QVERIFY(h.model.feeIncrease().contains(QStringLiteral("sats")));
    }
};

#ifdef BITCOINQML_NO_TEST_MAIN
#include <test/qt_test_registry.h>
BITCOINQML_REGISTER_QT_TEST(BumpTransactionModelTests)
#else
QTEST_MAIN(BumpTransactionModelTests)
#endif
#include "test_bumptransactionmodel.moc"
