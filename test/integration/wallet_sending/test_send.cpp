// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <test/integration/runner/test_cases.h>
#include <test/integration/fixture/test_wallet.h>
#include <policy/feerate.h>
#include <rpc/util.h>
#include <sync.h>
#include <wallet/spend.h>
#include <wallet/wallet.h>
#include <qt/bitcoinunits.h>

#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <optional>

class SendIntegrationTests : public QObject
{
    Q_OBJECT
    BitcoinQmlApplication& m_app;

    static std::optional<CAmount> parseBtcAmount(const QString& text)
    {
        CAmount amount{0};
        if (!BitcoinUnits::parse(BitcoinUnits::Unit::BTC, text.section(' ', 0, 0), &amount)) return std::nullopt;
        return amount;
    }

    struct Sweep {
        WalletQmlModel* wallet;
        WalletQmlModel* destination_wallet;
        QString address;
        UniValue locked_input;
        CAmount expected_amount;
    };

    std::optional<Sweep> prepareSweep(bool manual, bool self_send = false, bool fund_destination = false,
                                      const QString& fee_rate = QStringLiteral("1"))
    {
        auto* destination = qmltest::CreateWallet(m_app, "destination");
        if (!destination) {
            qWarning() << "prepareSweep failed: could not create destination wallet";
            return std::nullopt;
        }
        if (fund_destination && !qmltest::FundWallet(m_app, *destination)) {
            qWarning() << "prepareSweep failed: could not fund destination wallet";
            return std::nullopt;
        }
        const auto external_address = qmltest::NewAddress(m_app, destination->name());
        auto* wallet = qmltest::CreateWallet(m_app, "sender");
        if (!wallet) {
            qWarning() << "prepareSweep failed: could not create sender wallet";
            return std::nullopt;
        }
        if (!qmltest::FundWallet(m_app, *wallet)) {
            qWarning() << "prepareSweep failed: could not fund sender wallet";
            return std::nullopt;
        }
        const auto mining_address = qmltest::NewAddress(m_app, wallet->name());
        qmltest::Rpc(m_app, "generatetoaddress", qmltest::Json("[2,\"" + mining_address.toStdString() + "\"]"));
        const auto address = self_send ? qmltest::NewAddress(m_app, wallet->name()) : external_address;
        const auto coins = qmltest::Rpc(m_app, "listunspent", {}, wallet->name());
        if (coins.size() != 3) {
            qWarning() << "prepareSweep failed: expected 3 spendable coins, got" << coins.size();
            return std::nullopt;
        }
        UniValue inputs{UniValue::VARR};
        UniValue locked{UniValue::VARR};
        for (size_t i{0}; i < coins.size(); ++i) {
            UniValue input{UniValue::VOBJ};
            input.pushKV("txid", coins[i].find_value("txid"));
            input.pushKV("vout", coins[i].find_value("vout"));
            (i == 0 ? locked : inputs).push_back(input);
        }
        qmltest::Rpc(m_app, "lockunspent", qmltest::Json("[false," + locked.write() + "]"), wallet->name());
        const auto reference = qmltest::Rpc(m_app, "sendall", qmltest::Json(
            "{\"recipients\":[\"" + address.toStdString() + "\"],\"fee_rate\":" + fee_rate.toStdString() +
            ",\"options\":{\"inputs\":" + inputs.write() + ",\"add_to_wallet\":false}}"), wallet->name());
        const auto transaction = qmltest::Rpc(m_app, "decoderawtransaction", qmltest::Json("[\"" + reference.find_value("hex").get_str() + "\"]"));
        const auto expected_amount = AmountFromValue(transaction.find_value("vout")[0].find_value("value"));

        if (!qmltest::Click(m_app, "sendTabButton")) {
            qWarning() << "prepareSweep failed: could not open Send tab";
            return std::nullopt;
        }
        if (!qmltest::Click(m_app, "feeSelectionPickerButton") || !qmltest::Click(m_app, "feeSelectionOption3") ||
            !qmltest::SetText(m_app, "feeSelectionCustomRateInput", fee_rate)) {
            qWarning() << "prepareSweep failed: could not select custom fee rate" << fee_rate;
            return std::nullopt;
        }
        if (manual) {
            if (!qmltest::Click(m_app, "sendCoinControlPickerOption_1")) {
                qWarning() << "prepareSweep failed: could not enable manual coin control";
                return std::nullopt;
            }
            auto* model = wallet->coinsListModel();
            model->update();
            if (!QTest::qWaitFor([&] { return model->rowCount() >= 2; }, 30'000)) {
                qWarning() << "prepareSweep failed: coinsListModel did not populate 2+ coins, count=" << model->rowCount();
                return std::nullopt;
            }
            model->beginSelection();
            for (const auto& input : inputs.getValues()) {
                const QString id = QString::fromStdString(input.find_value("txid").get_str()) + ":" + QString::number(input.find_value("vout").getInt<int>());
                if (!model->toggleCoinSelectionById(id)) {
                    qWarning() << "prepareSweep failed: could not select coin" << id;
                    return std::nullopt;
                }
            }
            model->applySelection();
        }
        return Sweep{wallet, destination, address, locked, expected_amount};
    }

public:
    explicit SendIntegrationTests(BitcoinQmlApplication& app) : m_app{app} {}

private Q_SLOTS:
    void customFeesRespectRelayMinimum_data()
    {
        QTest::addColumn<QString>("rate");
        QTest::addColumn<qint64>("fee_rate_per_kvb");
        QTest::addColumn<bool>("reject_low_rate");
        QTest::newRow("override-wallet-minimum") << "0.1" << qint64{100} << false;
        QTest::newRow("respect-relay-minimum") << "1" << qint64{1000} << true;
    }

    void customFeesRespectRelayMinimum()
    {
        QFETCH(QString, rate);
        QFETCH(qint64, fee_rate_per_kvb);
        QFETCH(bool, reject_low_rate);
        auto* wallet = qmltest::CreateWallet(m_app, "custom_fee");
        QVERIFY(wallet);
        QVERIFY(qmltest::FundWallet(m_app, *wallet));
        const auto destination = qmltest::NewAddress(m_app, wallet->name());

        // Choose a custom fee for a payment from the funded wallet.
        QVERIFY(qmltest::Click(m_app, "sendTabButton"));
        QVERIFY(qmltest::SetText(m_app, "sendAddressInput", destination));
        QVERIFY(qmltest::SetText(m_app, "sendAmountInput", "0.01"));
        QVERIFY(qmltest::Click(m_app, "feeSelectionPickerButton"));
        QVERIFY(qmltest::Click(m_app, "feeSelectionOption3"));

        // A rate below the relay minimum must fail before review or broadcast.
        if (reject_low_rate) {
            QVERIFY(qmltest::SetText(m_app, "feeSelectionCustomRateInput", "0.1"));
            QTRY_VERIFY(!wallet->customFeeRateValid());
            QTRY_VERIFY(!wallet->feeEstimatePending());
            QCOMPARE(wallet->estimatedFee(), QString{});
            auto* review_button = qmltest::FindVisible(m_app, "sendReviewButton");
            auto* estimate_label = qmltest::FindVisible(m_app, "feeSelectionEstimateLabel");
            auto* custom_rate_row = qmltest::FindVisible(m_app, "feeSelectionCustomRateRow");
            QVERIFY(review_button && estimate_label && custom_rate_row);
            QVERIFY(!review_button->property("enabled").toBool());
            QCOMPARE(estimate_label->property("value").toString(), QString::fromUtf8("—"));
            QCOMPARE(custom_rate_row->property("errorText").toString(), QStringLiteral("Enter a fee rate of at least 1 sat/vB."));
            QVERIFY(!wallet->prepareTransaction());
            QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 0U);
        }

        QVERIFY(qmltest::SetText(m_app, "feeSelectionCustomRateInput", rate));
        QTRY_VERIFY(wallet->customFeeRateValid());
        QVERIFY(qmltest::Click(m_app, "sendReviewButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "sendTransactionReviewPage"));
        QVERIFY(wallet->currentTransaction());
        const auto reviewed_fee = wallet->currentTransaction()->getTransactionFee();

        // Derive the expected fee independently using Core's size estimate.
        auto* core_wallet = wallet->wallet()->wallet();
        QVERIFY(core_wallet);
        int64_t maximum_signed_vsize;
        {
            LOCK(core_wallet->cs_wallet);
            maximum_signed_vsize = wallet::CalculateMaximumSignedTxSize(*wallet->currentTransaction()->getWtx(), core_wallet).vsize;
        }
        QVERIFY(maximum_signed_vsize > 0);

        QVERIFY(qmltest::Click(m_app, "sendTransactionReviewSendButton"));
        auto* send_complete_page = qmltest::WaitForVisible(m_app, "sendCompletePage");
        QVERIFY(send_complete_page);
        const auto txid = send_complete_page->property("txid").toString();
        const auto mempool = qmltest::Rpc(m_app, "getrawmempool");
        QCOMPARE(mempool.size(), 1U);
        QCOMPARE(QString::fromStdString(mempool[0].get_str()), txid);
        UniValue params{UniValue::VARR};
        params.push_back(txid.toStdString());
        const auto mempool_entry = qmltest::Rpc(m_app, "getmempoolentry", params);
        const auto signed_vsize = mempool_entry.find_value("vsize").getInt<int64_t>();
        QVERIFY(signed_vsize <= maximum_signed_vsize);

        // Core prices the conservative signed size; actual ECDSA signatures can be shorter.
        const CFeeRate fee_rate{static_cast<CAmount>(fee_rate_per_kvb)};
        const auto expected_fee = fee_rate.GetFee(static_cast<int32_t>(maximum_signed_vsize));
        const auto broadcast_fee = AmountFromValue(mempool_entry.find_value("fees").find_value("base"));
        QCOMPARE(reviewed_fee, expected_fee);
        QCOMPARE(broadcast_fee, expected_fee);

        // Match Python's assert_fee_amount: at most two vbytes of estimation slack.
        constexpr int32_t SIGNATURE_SIZE_SLACK_VBYTES{2};
        const auto minimum_fee = fee_rate.GetFee(static_cast<int32_t>(signed_vsize));
        const auto maximum_fee = fee_rate.GetFee(static_cast<int32_t>(signed_vsize + SIGNATURE_SIZE_SLACK_VBYTES));
        QVERIFY(reviewed_fee >= minimum_fee);
        QVERIFY(reviewed_fee <= maximum_fee);
    }

    void coinSelectionCancelApplyAndLockReachTheWallet()
    {
        auto* wallet = qmltest::CreateWallet(m_app);
        QVERIFY(wallet);
        QVERIFY(qmltest::FundWallet(m_app, *wallet));
        auto* coins = wallet->coinsListModel();

        // Exercise the Send coin-selection popup: disabled Done when empty, search
        // preserves pending selection, Cancel discards it, and Done commits it.
        QVERIFY(qmltest::Click(m_app, "sendTabButton"));
        QVERIFY(qmltest::Click(m_app, "sendCoinControlPickerOption_1"));
        QVERIFY(qmltest::Click(m_app, "sendSelectInputsButton"));
        auto* coin_popup = qmltest::Find(m_app, "coinSelectionPopup");
        QVERIFY(coin_popup);
        QTRY_VERIFY(coin_popup->property("opened").toBool());
        QTRY_VERIFY(coins->rowCount() > 0);
        auto* done_button = qmltest::FindVisible(m_app, "coinSelectionDoneButton");
        auto* coin_list = qmltest::FindVisible(m_app, "coinSelectionListView");
        QVERIFY(done_button && coin_list);
        QVERIFY(!done_button->property("enabled").toBool());
        QVERIFY(qmltest::Click(m_app, "coinSelectionItem_0"));
        QTRY_VERIFY(done_button->property("enabled").toBool());
        QVERIFY(qmltest::SetText(m_app, "coinBrowserSearchField", "no matching note"));
        QTRY_COMPARE(coin_list->property("count").toInt(), 0);
        QVERIFY(done_button->property("enabled").toBool());
        QVERIFY(qmltest::Click(m_app, "coinSelectionCancelButton"));
        QTRY_VERIFY(!coin_popup->property("visible").toBool());
        QVERIFY(wallet->listSelectedCoins().empty());

        QVERIFY(qmltest::Click(m_app, "sendSelectInputsButton"));
        QTRY_VERIFY(coin_popup->property("opened").toBool());
        auto* selected_total = qmltest::FindVisible(m_app, "coinSelectionTotalSelectedText");
        QVERIFY(selected_total);
        QCOMPARE(selected_total->property("text").toString(), QStringLiteral("0 inputs selected"));
        QVERIFY(qmltest::SetText(m_app, "coinBrowserSearchField", ""));
        QTRY_VERIFY(coin_list->property("count").toInt() > 0);
        QVERIFY(qmltest::Click(m_app, "coinSelectionItem_0"));
        QTRY_VERIFY(done_button->property("enabled").toBool());
        QVERIFY(qmltest::Click(m_app, "coinSelectionDoneButton"));
        QTRY_VERIFY(!coin_popup->property("visible").toBool());
        auto* inputs_selected = qmltest::Find(m_app, "sendInputsSelectedText");
        QVERIFY(inputs_selected);
        QTRY_COMPARE(inputs_selected->property("text").toString(), QStringLiteral("1 input selected"));
        QCOMPARE(wallet->listSelectedCoins().size(), 1U);

        // Exercise Wallet Settings -> Coins UI lock/unlock reaching Core.
        QVERIFY(qmltest::SelectSettings(m_app, "wallet"));
        QVERIFY(qmltest::WaitForVisible(m_app, "walletSettingsPage"));
        QVERIFY(qmltest::Click(m_app, "walletCoinsRow"));
        QVERIFY(qmltest::WaitForVisible(m_app, "walletCoinsPage"));
        QTRY_VERIFY(coins->rowCount() > 0);
        QVERIFY(qmltest::Click(m_app, "walletCoinsSelectionButton"));
        QVERIFY(qmltest::Click(m_app, "coinSelectionItem_0"));
        auto* lock_button = qmltest::FindVisible(m_app, "coinsLockButton");
        auto* unlock_button = qmltest::FindVisible(m_app, "coinsUnlockButton");
        QVERIFY(lock_button && unlock_button);
        QTRY_VERIFY(lock_button->property("enabled").toBool());
        QVERIFY(qmltest::Click(m_app, "coinsLockButton"));
        QTRY_COMPARE(qmltest::Rpc(m_app, "listlockunspent", {}, wallet->name()).size(), 1U);
        QVERIFY(qmltest::Click(m_app, "coinSelectionItem_0"));
        QTRY_VERIFY(unlock_button->property("enabled").toBool());
        QVERIFY(qmltest::Click(m_app, "coinsUnlockButton"));
        QTRY_COMPARE(qmltest::Rpc(m_app, "listlockunspent", {}, wallet->name()).size(), 0U);
    }

    void coinSelectionDialogCommitsOrDiscardsInputsAndRepricesTheMaximum()
    {
        const auto setup = prepareSweep(true);
        QVERIFY(setup);
        auto* wallet = setup->wallet;
        auto* coins = wallet->coinsListModel();
        wallet->clearSelectedCoins();
        coins->update();
        QTRY_COMPARE(coins->selectedCoinsCount(), 0);
        QVERIFY(qmltest::SetText(m_app, "sendAddressInput", setup->address));

        // Apply one real input through the dialog's production controls.
        QVERIFY(qmltest::Click(m_app, "sendSelectInputsButton"));
        auto* coin_popup = qmltest::Find(m_app, "coinSelectionPopup");
        QVERIFY(coin_popup);
        QTRY_VERIFY(coin_popup->property("opened").toBool());
        int selectable{-1};
        for (int row{0}; row < coins->rowCount(); ++row) {
            if (!coins->data(coins->index(row), CoinsListModel::LockedRole).toBool()) {
                selectable = row;
                break;
            }
        }
        QVERIFY(selectable >= 0);
        QVERIFY(qmltest::Click(m_app, qPrintable(QString{"coinSelectionItem_%1"}.arg(selectable))));
        QTRY_COMPARE(coins->selectedCoinsCount(), 1);
        QVERIFY(qmltest::Click(m_app, "coinSelectionDoneButton"));
        QTRY_VERIFY(!coin_popup->property("visible").toBool());
        QCOMPARE(wallet->listSelectedCoins().size(), 1U);
        QVERIFY(qmltest::Click(m_app, "sendUseMaximumButton"));
        QTRY_VERIFY(wallet->estimatedFeeSatoshi() > 0);
        QTRY_COMPARE(wallet->sendRecipientList()->totalAmountSatoshi() + wallet->estimatedFeeSatoshi(), 50 * COIN);
        const auto original_amount = wallet->sendRecipientList()->totalAmountSatoshi();
        const auto original_fee = wallet->estimatedFeeSatoshi();

        // Cancelling a pending deselection retains both the committed input and maximum.
        QVERIFY(qmltest::Click(m_app, "sendSelectInputsButton"));
        QTRY_VERIFY(coin_popup->property("opened").toBool());
        QVERIFY(qmltest::Click(m_app, qPrintable(QString{"coinSelectionItem_%1"}.arg(selectable))));
        QTRY_COMPARE(coins->selectedCoinsCount(), 0);
        QVERIFY(qmltest::Click(m_app, "coinSelectionCancelButton"));
        QTRY_VERIFY(!coin_popup->property("visible").toBool());
        QCOMPARE(wallet->listSelectedCoins().size(), 1U);
        QTRY_COMPARE(wallet->sendRecipientList()->totalAmountSatoshi(), original_amount);

        QVERIFY(qmltest::SetText(m_app, "feeSelectionCustomRateInput", "2"));
        QTRY_COMPARE(wallet->estimatedFeeSatoshi(), 2 * original_fee);
        QTRY_COMPARE(wallet->sendRecipientList()->totalAmountSatoshi() + wallet->estimatedFeeSatoshi(), 50 * COIN);
        // Switching back to the default fee preset must restore the original maximum amount.
        QVERIFY(qmltest::Click(m_app, "feeSelectionPickerButton"));
        QVERIFY(qmltest::Click(m_app, "feeSelectionOption1"));
        QTRY_COMPARE(wallet->estimatedFeeSatoshi(), original_fee);
        QTRY_COMPARE(wallet->sendRecipientList()->totalAmountSatoshi(), original_amount);
        QVERIFY(qmltest::SetText(m_app, "sendAmountInput", "1"));
        QVERIFY(qmltest::Click(m_app, "feeSelectionPickerButton"));
        QVERIFY(qmltest::Click(m_app, "feeSelectionOption3"));
        QVERIFY(qmltest::SetText(m_app, "feeSelectionCustomRateInput", "3"));
        QTRY_VERIFY(!wallet->feeEstimatePending());
        QCOMPARE(wallet->sendRecipientList()->totalAmountSatoshi(), COIN);
    }

    void maximumAndSweepReviewRespectOwnershipAndSelection_data()
    {
        QTest::addColumn<bool>("manual");
        QTest::addColumn<bool>("self_send");
        QTest::addColumn<QString>("fee_rate");
        QTest::newRow("automatic-external") << false << false << QStringLiteral("1");
        QTest::newRow("automatic-external-sub-sat") << false << false << QStringLiteral("0.1");
        QTest::newRow("manual-external") << true << false << QStringLiteral("1");
        QTest::newRow("automatic-self-send") << false << true << QStringLiteral("1");
        QTest::newRow("manual-self-send") << true << true << QStringLiteral("1");
    }

    void maximumAndSweepReviewRespectOwnershipAndSelection()
    {
        QFETCH(bool, manual);
        QFETCH(bool, self_send);
        QFETCH(QString, fee_rate);
        const auto setup = prepareSweep(manual, self_send, false, fee_rate);
        QVERIFY(setup);
        auto* wallet = setup->wallet;
        QVERIFY(qmltest::Click(m_app, "sendUseMaximumButton"));
        QTRY_COMPARE(wallet->sendRecipientList()->currentRecipient()->amount()->satoshi(), 100 * COIN);
        auto* amount_status = qmltest::FindVisible(m_app, "sendAmountStatusText");
        auto* max_button = qmltest::FindVisible(m_app, "sendUseMaximumButton");
        auto* review_button = qmltest::FindVisible(m_app, "sendReviewButton");
        auto* coin_picker = qmltest::FindVisible(m_app, "sendCoinControlPicker");
        auto* review_sweep_alert = qmltest::Find(m_app, "sendReviewSweepAlert");
        auto* review_popup = qmltest::Find(m_app, "transactionReviewPopup");
        QVERIFY(amount_status && max_button && review_button && coin_picker && review_sweep_alert && review_popup);
        QTRY_COMPARE(amount_status->property("text").toString(),
                     manual ? QStringLiteral("Sending maximum from selected coins") : QStringLiteral("Sending maximum available"));
        QVERIFY(!max_button->property("enabled").toBool());
        QVERIFY(!review_button->property("enabled").toBool());
        QVERIFY(qmltest::SetText(m_app, "sendAddressInput", setup->address));
        QTRY_COMPARE_WITH_TIMEOUT(wallet->sendRecipientList()->currentRecipient()->amount()->satoshi(), setup->expected_amount, 30'000);
        QTRY_VERIFY(!wallet->feeEstimatePending());
        QCOMPARE(coin_picker->property("currentIndex").toInt(), manual ? 1 : 0);
        QCOMPARE(max_button->property("text").toString(),
                 manual ? QStringLiteral("Use maximum from selected coins") : QStringLiteral("Use maximum"));
        QTRY_COMPARE(wallet->sendDraftSweepsWallet(), !self_send);
        const auto preview_fee = wallet->estimatedFeeSatoshi();
        QVERIFY(preview_fee > 0);
        QVERIFY(qmltest::Click(m_app, "sendReviewButton"));
        if (!self_send) {
            QVERIFY(qmltest::WaitForVisible(m_app, "sendReviewSweepAlert"));
            QVERIFY(qmltest::Click(m_app, "sendReviewSweepCancelButton"));
            QTRY_VERIFY(!review_sweep_alert->property("visible").toBool());
            QCOMPARE(wallet->sendRecipientList()->currentRecipient()->amount()->satoshi(), setup->expected_amount);
            QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 0U);
            QVERIFY(qmltest::Click(m_app, "sendReviewButton"));
            QVERIFY(qmltest::Click(m_app, "sendReviewSweepConfirmButton"));
        }
        QTRY_VERIFY(review_popup->property("opened").toBool());
        QVERIFY(qmltest::WaitForVisible(m_app, "sendTransactionReviewPage"));
        QTRY_VERIFY(!review_sweep_alert->property("visible").toBool());
        QCOMPARE(wallet->currentTransactionSweepsWallet(), !self_send);
        QCOMPARE(wallet->currentTransaction()->getWtx()->vin.size(), 2U);
        QCOMPARE(wallet->currentTransaction()->getWtx()->vout.size(), 1U);
        QCOMPARE(wallet->currentTransaction()->getTransactionFee(), preview_fee);
        QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 0U);
        const auto labels = qmltest::Rpc(m_app, "listlabels", {}, wallet->name());
        for (const auto& label : labels.getValues()) {
            QVERIFY(label.get_str() != "qml-fee-preview");
        }
        if (!self_send) {
            // External Use maximum (automatic or manual) must guard broadcast with sendSweepAlert and match preview fee with no change.
            QVERIFY(qmltest::Click(m_app, "sendTransactionReviewSendButton"));
            auto* send_sweep_alert = qmltest::WaitForVisible(m_app, "sendSweepAlert");
            QVERIFY(send_sweep_alert);
            QCOMPARE(send_sweep_alert->property("title").toString(), QStringLiteral("Send all available funds?"));
            QVERIFY(qmltest::Click(m_app, "sendSweepCancelButton"));
            QTRY_VERIFY(!send_sweep_alert->property("visible").toBool());
            QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 0U);
            QVERIFY(qmltest::Click(m_app, "sendTransactionReviewSendButton"));
            QVERIFY(qmltest::Click(m_app, "sendSweepConfirmButton"));
            auto* complete = qmltest::WaitForVisible(m_app, "sendCompletePage");
            QVERIFY(complete);
            const auto txid = complete->property("txid").toString();
            const auto mempool = qmltest::Rpc(m_app, "getrawmempool");
            QCOMPARE(mempool.size(), 1U);
            QCOMPARE(QString::fromStdString(mempool[0].get_str()), txid);
            const auto mempool_entry = qmltest::Rpc(m_app, "getmempoolentry", qmltest::Json("[\"" + txid.toStdString() + "\"]"));
            QCOMPARE(AmountFromValue(mempool_entry.find_value("fees").find_value("base")), preview_fee);
            const auto tx = qmltest::Rpc(m_app, "gettransaction", qmltest::Json("[\"" + txid.toStdString() + "\"]"), wallet->name());
            const auto decoded = qmltest::Rpc(m_app, "decoderawtransaction", qmltest::Json("[\"" + tx.find_value("hex").get_str() + "\"]"));
            QCOMPARE(decoded.find_value("vin").size(), 2U);
            QCOMPARE(decoded.find_value("vout").size(), 1U);
            QCOMPARE(AmountFromValue(decoded.find_value("vout")[0].find_value("value")), setup->expected_amount);
            QVERIFY(qmltest::Click(m_app, "sendResultDoneButton"));
            QTRY_VERIFY(!review_popup->property("visible").toBool());
        } else {
            QVERIFY(qmltest::Click(m_app, "sendTransactionReviewCloseButton"));
        }
    }

    void fixedManualSweepWarnsBeforeUnlockAndBeforeBroadcast()
    {
        const auto setup = prepareSweep(true);
        QVERIFY(setup);
        auto* wallet = setup->wallet;
        QVERIFY(wallet->encryptWallet("review password"));
        QTRY_VERIFY(wallet->isLocked());
        QCOMPARE(wallet->listSelectedCoins().size(), 2U);
        QVERIFY(qmltest::SetText(m_app, "sendAddressInput", setup->address));
        const auto amount = BitcoinUnits::format(BitcoinUnits::Unit::BTC, setup->expected_amount - 100, false, BitcoinUnits::SeparatorStyle::NEVER);
        QVERIFY(qmltest::SetText(m_app, "sendAmountInput", amount));
        QTRY_COMPARE(wallet->sendRecipientList()->currentRecipient()->amount()->satoshi(), setup->expected_amount - 100);
        auto* review_button = qmltest::FindVisible(m_app, "sendReviewButton");
        QVERIFY(review_button);
        QVERIFY(QMetaObject::invokeMethod(review_button, "forceActiveFocus"));
        QTRY_VERIFY_WITH_TIMEOUT(wallet->sendDraftSweepsWallet(), 30'000);
        QTRY_VERIFY(!wallet->feeEstimatePending());
        QVERIFY(qmltest::Click(m_app, "sendReviewButton"));
        auto* review_sweep_alert = qmltest::WaitForVisible(m_app, "sendReviewSweepAlert");
        auto* passphrase_popup = qmltest::Find(m_app, "reviewPassphrasePopup");
        auto* review_popup = qmltest::Find(m_app, "transactionReviewPopup");
        QVERIFY(review_sweep_alert && passphrase_popup && review_popup);
        QVERIFY(!passphrase_popup->property("visible").toBool());
        QVERIFY(qmltest::Click(m_app, "sendReviewSweepCancelButton"));
        QTRY_VERIFY(!review_sweep_alert->property("visible").toBool());
        QVERIFY(!passphrase_popup->property("visible").toBool());
        QVERIFY(qmltest::Click(m_app, "sendReviewButton"));
        QVERIFY(qmltest::Click(m_app, "sendReviewSweepConfirmButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "reviewPassphrasePopup"));
        // onOpened clears the passphrase; wait for it before entering text.
        QTRY_VERIFY(passphrase_popup->property("opened").toBool());
        QVERIFY(qmltest::SetText(m_app, "reviewPassphraseField", "review password"));
        QVERIFY(qmltest::Click(m_app, "reviewPassphraseConfirmButton"));
        QTRY_VERIFY(review_popup->property("opened").toBool());
        QVERIFY(qmltest::SecretTextLocations(m_app.window(), "review password").isEmpty());
        QVERIFY(qmltest::WaitForVisible(m_app, "sendTransactionReviewPage"));
        QVERIFY(wallet->isLocked());
        QVERIFY(qmltest::Click(m_app, "sendTransactionReviewSendButton"));
        auto* send_sweep_alert = qmltest::WaitForVisible(m_app, "sendSweepAlert");
        QVERIFY(send_sweep_alert);
        QVERIFY(qmltest::Click(m_app, "sendSweepCancelButton"));
        QTRY_VERIFY(!send_sweep_alert->property("visible").toBool());
        QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 0U);
        QVERIFY(qmltest::Click(m_app, "sendTransactionReviewSendButton"));
        QVERIFY(qmltest::Click(m_app, "sendSweepConfirmButton"));
        auto* complete = qmltest::WaitForVisible(m_app, "sendCompletePage");
        QVERIFY(complete);
        const auto txid = complete->property("txid").toString();
        QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 1U);
        QCOMPARE(AmountFromValue(qmltest::Rpc(m_app, "getbalance", {}, wallet->name())), 50 * COIN);
        QCOMPARE(qmltest::Rpc(m_app, "listlockunspent", {}, wallet->name()).write(), setup->locked_input.write());
        QVERIFY(qmltest::Click(m_app, "sendResultDoneButton"));
        QVERIFY(qmltest::Click(m_app, "activityTabButton"));
        QVERIFY(qmltest::SetText(m_app, "activitySearchField", txid));
        auto* filter = qmltest::Find(m_app, "activityFilterProxyModel");
        QVERIFY(filter);
        QTRY_COMPARE(filter->property("count").toInt(), 1);
        auto* row = qmltest::WaitForVisible(m_app, qPrintable("activityItem_" + txid));
        QVERIFY(row);
        QTRY_VERIFY(!row->property("amount").toString().isEmpty());
        const auto activity_amount = parseBtcAmount(row->property("amount").toString());
        QVERIFY(activity_amount);
        QCOMPARE(*activity_amount, 100 * COIN);
        QCOMPARE(row->property("netAmountSat").toLongLong(), -100 * COIN);
        QVERIFY(!row->property("incoming").toBool());
    }

    void preparedReviewAndExportRemainStableWhenMoreFundsArrive()
    {
        const auto setup = prepareSweep(false, false, true);
        QVERIFY(setup);
        auto* wallet = setup->wallet;
        QVERIFY(qmltest::SetText(m_app, "sendAddressInput", setup->address));
        QVERIFY(qmltest::Click(m_app, "sendUseMaximumButton"));
        QTRY_COMPARE_WITH_TIMEOUT(wallet->sendRecipientList()->currentRecipient()->amount()->satoshi(), setup->expected_amount, 30'000);
        QTRY_VERIFY(!wallet->feeEstimatePending());
        QTRY_VERIFY_WITH_TIMEOUT(wallet->sendDraftSweepsWallet(), 30'000);
        QVERIFY(qmltest::Click(m_app, "sendReviewButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "sendReviewSweepAlert"));
        QVERIFY(qmltest::Click(m_app, "sendReviewSweepConfirmButton"));
        auto* review_popup = qmltest::Find(m_app, "transactionReviewPopup");
        QVERIFY(review_popup);
        QTRY_VERIFY(review_popup->property("opened").toBool());
        QVERIFY(qmltest::WaitForVisible(m_app, "sendTransactionReviewPage"));
        auto* amount = qmltest::FindVisible(m_app, "sendTransactionReviewRecipient0Amount");
        auto* destination = qmltest::FindVisible(m_app, "sendTransactionReviewRecipient0Description");
        QVERIFY(amount && destination);
        const auto reviewed_amount = amount->property("text").toString();
        const auto reviewed_destination = destination->property("text").toString();
        const auto parsed_reviewed_amount = parseBtcAmount(reviewed_amount);
        QVERIFY(parsed_reviewed_amount);
        QCOMPARE(*parsed_reviewed_amount, setup->expected_amount);
        const auto incoming = qmltest::NewAddress(m_app, wallet->name());
        qmltest::Rpc(m_app, "sendtoaddress", qmltest::Json("{\"address\":\"" + incoming.toStdString() + "\",\"amount\":0.5,\"fee_rate\":1}"), setup->destination_wallet->name());
        qmltest::Rpc(m_app, "generatetoaddress", qmltest::Json("[1,\"" + setup->address.toStdString() + "\"]"));
        QTRY_VERIFY_WITH_TIMEOUT(wallet->sendRecipientList()->currentRecipient()->amount()->satoshi() > setup->expected_amount, 30'000);
        QCOMPARE(amount->property("text").toString(), reviewed_amount);
        QCOMPARE(destination->property("text").toString(), reviewed_destination);

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("review-snapshot.psbt");
        auto* save_path = qmltest::Find(m_app, "sendTransactionReviewSavePsbtPathField");
        QVERIFY(save_path && save_path->setProperty("text", path));
        QVERIFY(qmltest::Click(m_app, "sendTransactionReviewSaveButton"));
        QTRY_VERIFY(QFileInfo{path}.size() > 0);
        QFile psbt{path};
        QVERIFY(psbt.open(QIODevice::ReadOnly));
        const auto decoded = qmltest::Rpc(m_app, "decodepsbt", qmltest::Json("[\"" + psbt.readAll().toBase64().toStdString() + "\"]"));
        CAmount exported_amount{0};
        int matching_outputs{0};
        const bool has_transaction = !decoded.find_value("tx").isNull();
        const auto& outputs = has_transaction ? decoded.find_value("tx").find_value("vout") : decoded.find_value("outputs");
        for (const auto& output : outputs.getValues()) {
            const auto& address = output.find_value(has_transaction ? "scriptPubKey" : "script").find_value("address");
            if (address.isStr() && address.get_str() == setup->address.toStdString()) {
                ++matching_outputs;
                exported_amount += AmountFromValue(output.find_value(has_transaction ? "value" : "amount"));
            }
        }
        QCOMPARE(matching_outputs, 1);
        QCOMPARE(exported_amount, setup->expected_amount);
    }

    void multipleRecipientsShareTheMaximumAndKeepTheirDraftOnCancel()
    {
        const auto setup = prepareSweep(false);
        QVERIFY(setup);
        auto* wallet = setup->wallet;
        QVERIFY(qmltest::SetText(m_app, "sendAddressInput", setup->address));
        QVERIFY(qmltest::Click(m_app, "sendUseMaximumButton"));
        QVERIFY(qmltest::Click(m_app, "sendAddRecipientButton"));
        const auto second_address = qmltest::NewAddress(m_app, setup->destination_wallet->name());
        QVERIFY(qmltest::SetText(m_app, "sendAddressInput", second_address));
        QVERIFY(qmltest::SetText(m_app, "sendAmountInput", "2"));
        QTRY_COMPARE(wallet->sendRecipientList()->count(), 2);
        auto* review_button = qmltest::FindVisible(m_app, "sendReviewButton");
        QVERIFY(review_button);
        QVERIFY(QMetaObject::invokeMethod(review_button, "forceActiveFocus"));
        QTRY_VERIFY(!wallet->feeEstimatePending());
        QTRY_COMPARE(wallet->sendRecipientList()->totalAmountSatoshi() + wallet->estimatedFeeSatoshi(), 100 * COIN);
        QTRY_VERIFY_WITH_TIMEOUT(wallet->sendDraftSweepsWallet(), 30'000);
        const auto first_amount = wallet->sendRecipientList()->recipients()[0]->amount()->satoshi();
        QVERIFY(qmltest::Click(m_app, "sendReviewButton"));
        auto* review_sweep_alert = qmltest::WaitForVisible(m_app, "sendReviewSweepAlert");
        auto* review_popup = qmltest::Find(m_app, "transactionReviewPopup");
        QVERIFY(review_sweep_alert && review_popup);
        QCOMPARE(review_sweep_alert->property("title").toString(), QStringLiteral("Use all available funds?"));
        QVERIFY(qmltest::Click(m_app, "sendReviewSweepCancelButton"));
        QTRY_VERIFY(!review_sweep_alert->property("visible").toBool());
        QCOMPARE(wallet->sendRecipientList()->recipients()[0]->amount()->satoshi(), first_amount);
        QCOMPARE(wallet->sendRecipientList()->recipients()[1]->amount()->satoshi(), 2 * COIN);
        QVERIFY(qmltest::Click(m_app, "sendReviewButton"));
        QVERIFY(qmltest::Click(m_app, "sendReviewSweepConfirmButton"));
        QTRY_VERIFY(review_popup->property("opened").toBool());
        QVERIFY(qmltest::WaitForVisible(m_app, "sendTransactionReviewPage"));
        QCOMPARE(wallet->currentTransaction()->getWtx()->vout.size(), 2U);
        auto* review_recipient_0 = qmltest::WaitForVisible(m_app, "sendTransactionReviewRecipient0Amount");
        auto* review_recipient_1 = qmltest::WaitForVisible(m_app, "sendTransactionReviewRecipient1Amount");
        auto* review_total = qmltest::FindVisible(m_app, "sendTransactionReviewTotal");
        QVERIFY(review_recipient_0 && review_recipient_1 && review_total);
        const auto parsed_recipient_0 = parseBtcAmount(review_recipient_0->property("text").toString());
        const auto parsed_recipient_1 = parseBtcAmount(review_recipient_1->property("text").toString());
        const auto parsed_total = parseBtcAmount(review_total->property("value").toString());
        QVERIFY(parsed_recipient_0 && parsed_recipient_1 && parsed_total);
        QCOMPARE(*parsed_recipient_0, first_amount);
        QCOMPARE(*parsed_recipient_1, 2 * COIN);
        QCOMPARE(*parsed_total, 100 * COIN);
        QVERIFY(qmltest::Click(m_app, "sendTransactionReviewSendButton"));
        auto* send_sweep_alert = qmltest::WaitForVisible(m_app, "sendSweepAlert");
        QVERIFY(send_sweep_alert);
        QCOMPARE(send_sweep_alert->property("title").toString(), QStringLiteral("Send all available funds?"));
        QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 0U);
        QVERIFY(qmltest::Click(m_app, "sendSweepCancelButton"));
        QTRY_VERIFY(!send_sweep_alert->property("visible").toBool());
        const auto parsed_total_after_cancel = parseBtcAmount(review_total->property("value").toString());
        QVERIFY(parsed_total_after_cancel);
        QCOMPARE(*parsed_total_after_cancel, 100 * COIN);
        QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 0U);
    }

    void lockedHardenedDescriptorWalletRebuildsReviewAfterUnlock()
    {
        auto* destination = qmltest::CreateWallet(m_app, "destination");
        QVERIFY(destination);
        const auto address = qmltest::NewAddress(m_app, destination->name());
        auto* wallet = qmltest::CreateLockedHardenedWallet(m_app, "fallback", "fallback password");
        QVERIFY(wallet);
        QVERIFY(qmltest::FundWallet(m_app, *wallet));
        const auto info = qmltest::Rpc(m_app, "getwalletinfo", {}, wallet->name());
        const auto change_keys = info.find_value("keypoolsize_hd_internal").getInt<int>();
        for (int i{0}; i < change_keys; ++i) qmltest::Rpc(m_app, "getrawchangeaddress", {}, wallet->name());
        try {
            qmltest::Rpc(m_app, "getrawchangeaddress", {}, wallet->name());
            QFAIL("The locked hardened change keypool must be exhausted");
        } catch (const std::runtime_error& error) {
            QVERIFY(QString::fromUtf8(error.what()).contains("Keypool ran out"));
        }

        QVERIFY(qmltest::Click(m_app, "sendTabButton"));
        QVERIFY(qmltest::Click(m_app, "feeSelectionPickerButton"));
        QVERIFY(qmltest::Click(m_app, "feeSelectionOption3"));
        QVERIFY(qmltest::SetText(m_app, "feeSelectionCustomRateInput", "1"));
        QVERIFY(qmltest::SetText(m_app, "sendAddressInput", address));
        QVERIFY(qmltest::SetText(m_app, "sendAmountInput", "1"));
        auto* review_button = qmltest::FindVisible(m_app, "sendReviewButton");
        QVERIFY(review_button);
        QVERIFY(QMetaObject::invokeMethod(review_button, "forceActiveFocus"));
        QVERIFY(qmltest::Click(m_app, "sendReviewButton"));
        auto* passphrase_popup = qmltest::WaitForVisible(m_app, "reviewPassphrasePopup");
        auto* review_popup = qmltest::Find(m_app, "transactionReviewPopup");
        QVERIFY(passphrase_popup && review_popup);
        QTRY_VERIFY(passphrase_popup->property("opened").toBool());
        QVERIFY(qmltest::SetText(m_app, "reviewPassphraseField", "fallback password"));
        QVERIFY(qmltest::Click(m_app, "reviewPassphraseConfirmButton"));
        QTRY_VERIFY(review_popup->property("opened").toBool());
        QVERIFY(qmltest::SecretTextLocations(m_app.window(), "fallback password").isEmpty());
        QVERIFY(wallet->isLocked());
        QVERIFY(qmltest::Click(m_app, "sendTransactionReviewSendButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "sendCompletePage"));
        QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 1U);
        QVERIFY(wallet->isLocked());
    }

    void fixedAmountPreviewFeeParityPresetSwitchingAndPostSendReset()
    {
        auto* destination = qmltest::CreateWallet(m_app, "destination");
        QVERIFY(destination);
        const auto address = qmltest::NewAddress(m_app, destination->name());
        auto* wallet = qmltest::CreateWallet(m_app, "sender");
        QVERIFY(wallet);
        const auto mining_address = QString::fromStdString(
            qmltest::Rpc(m_app, "getnewaddress", qmltest::Json("[\"Review input\",\"bech32\"]"), wallet->name()).get_str());
        qmltest::Rpc(m_app, "generatetoaddress", qmltest::Json("[101,\"" + mining_address.toStdString() + "\"]"));
        QTRY_VERIFY_WITH_TIMEOUT(wallet->balanceSatoshi() > 0, 30'000);

        QVERIFY(qmltest::Click(m_app, "sendTabButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "sendPage"));

        // Empty and amount-only forms explain why no fee estimate is shown yet.
        const auto missing_recipient = QStringLiteral("Enter a valid recipient address and amount to estimate the fee");
        auto* fee_footer = qmltest::FindVisible(m_app, "sendNetworkFeeSectionFooter");
        auto* estimate_label = qmltest::FindVisible(m_app, "feeSelectionEstimateLabel");
        QVERIFY(fee_footer && estimate_label);
        QTRY_COMPARE(fee_footer->property("text").toString(), missing_recipient);
        QCOMPARE(estimate_label->property("value").toString(), QString::fromUtf8("—"));
        QVERIFY(qmltest::SetText(m_app, "sendAmountInput", "0.018"));
        QTRY_COMPARE(fee_footer->property("text").toString(), missing_recipient);
        QCOMPARE(estimate_label->property("value").toString(), QString::fromUtf8("—"));
        QVERIFY(qmltest::SetText(m_app, "sendAmountInput", ""));

        // Adding a second recipient collapses the first; Edit restores its draft.
        QVERIFY(qmltest::SetText(m_app, "sendAddressInput", address));
        QVERIFY(qmltest::SetText(m_app, "sendAmountInput", "0.018"));
        QVERIFY(qmltest::SetText(m_app, "sendNoteInput", "Primary note"));
        QVERIFY(qmltest::Click(m_app, "sendAddRecipientButton"));
        auto* recipient_card_0 = qmltest::FindVisible(m_app, "sendRecipientCard_0");
        QVERIFY(recipient_card_0);
        QTRY_VERIFY(!recipient_card_0->property("expanded").toBool());
        QVERIFY(qmltest::Click(m_app, "sendEditRecipient_0"));
        auto* note_input = qmltest::WaitForVisible(m_app, "sendNoteInput");
        QVERIFY(note_input);
        QTRY_COMPARE(note_input->property("text").toString(), QStringLiteral("Primary note"));
        QVERIFY(qmltest::Click(m_app, "sendEditRecipient_1"));
        QVERIFY(qmltest::Click(m_app, "sendRemoveRecipient_1"));
        QTRY_COMPARE(wallet->sendRecipientList()->count(), 1);

        // Select one input, set a fixed 1 BTC amount, and switch preset target 6 -> 10 blocks.
        QVERIFY(qmltest::Click(m_app, "sendCoinControlPickerOption_1"));
        QVERIFY(qmltest::Click(m_app, "sendSelectInputsButton"));
        auto* coin_popup = qmltest::Find(m_app, "coinSelectionPopup");
        QVERIFY(coin_popup);
        QTRY_VERIFY(coin_popup->property("opened").toBool());
        QTRY_VERIFY(wallet->coinsListModel()->rowCount() > 0);
        QVERIFY(qmltest::Click(m_app, "coinSelectionItem_0"));
        QVERIFY(qmltest::Click(m_app, "coinSelectionDoneButton"));
        QTRY_VERIFY(!coin_popup->property("visible").toBool());
        QVERIFY(qmltest::SetText(m_app, "sendAmountInput", "1"));
        QTRY_VERIFY(!fee_footer->property("visible").toBool());
        auto* fee_control = qmltest::FindVisible(m_app, "feeSelectionControl");
        auto* preview_fee_row = qmltest::FindVisible(m_app, "sendTotalFeesValue");
        auto* preview_total_row = qmltest::FindVisible(m_app, "sendTotalAmountValue");
        QVERIFY(fee_control && preview_fee_row && preview_total_row);
        QTRY_COMPARE(fee_control->property("currentTarget").toInt(), 6);
        QVERIFY(qmltest::Click(m_app, "feeSelectionPickerButton"));
        QVERIFY(qmltest::Click(m_app, "feeSelectionOption2"));
        QTRY_COMPARE(fee_control->property("currentTarget").toInt(), 10);
        QTRY_VERIFY(!wallet->feeEstimatePending());
        QTRY_VERIFY(wallet->estimatedFeeSatoshi() > 0);
        QTRY_VERIFY(preview_fee_row->property("value").toString() != QString::fromUtf8("—"));
        const auto preview_fee_sats = wallet->estimatedFeeSatoshi();
        const auto preview_fee_text = preview_fee_row->property("value").toString();
        const auto preview_total_text = preview_total_row->property("value").toString();

        // Review UI values must match the preview fee, total, target blocks, and input label.
        QVERIFY(qmltest::Click(m_app, "sendReviewButton"));
        auto* review_popup = qmltest::Find(m_app, "transactionReviewPopup");
        QVERIFY(review_popup);
        QTRY_VERIFY(review_popup->property("opened").toBool());
        QVERIFY(qmltest::WaitForVisible(m_app, "sendTransactionReviewPage"));
        QVERIFY(wallet->currentTransaction());
        QCOMPARE(wallet->currentTransaction()->getTransactionFee(), preview_fee_sats);
        auto* review_fee_row = qmltest::FindVisible(m_app, "sendTransactionReviewFee");
        auto* review_total_row = qmltest::FindVisible(m_app, "sendTransactionReviewTotal");
        auto* target_blocks_row = qmltest::FindVisible(m_app, "sendTransactionReviewTargetBlocks");
        auto* fee_rate_row = qmltest::FindVisible(m_app, "sendTransactionReviewFeeRate");
        QVERIFY(review_fee_row && review_total_row && target_blocks_row && fee_rate_row);
        const auto parsed_preview_fee = parseBtcAmount(preview_fee_text);
        const auto parsed_review_fee = parseBtcAmount(review_fee_row->property("value").toString());
        const auto parsed_preview_total = parseBtcAmount(preview_total_text);
        const auto parsed_review_total = parseBtcAmount(review_total_row->property("value").toString());
        QVERIFY(parsed_preview_fee && parsed_review_fee && parsed_preview_total && parsed_review_total);
        QCOMPARE(*parsed_preview_fee, preview_fee_sats);
        QCOMPARE(*parsed_review_fee, preview_fee_sats);
        QCOMPARE(*parsed_preview_total, COIN + preview_fee_sats);
        QCOMPARE(*parsed_review_total, COIN + preview_fee_sats);
        QCOMPARE(target_blocks_row->property("value").toString(), QStringLiteral("10 blocks"));
        QVERIFY(fee_rate_row->property("value").toString().endsWith(QStringLiteral(" sat/vB")));
        auto* flow_input = qmltest::WaitForVisible(m_app, "transactionFlowInput_0");
        QVERIFY(flow_input);
        QTRY_COMPARE(flow_input->property("title").toString(), QStringLiteral("Review input"));

        // Broadcasting must open Activity details with outputIndex == -1 and the receiver flow row,
        // and clear manual coin selection on return to Send.
        QVERIFY(qmltest::Click(m_app, "sendTransactionReviewSendButton"));
        auto* complete = qmltest::WaitForVisible(m_app, "sendCompletePage");
        QVERIFY(complete);
        const auto txid = complete->property("txid").toString();
        QVERIFY(!txid.isEmpty());
        const auto raw_tx = qmltest::Rpc(m_app, "getrawtransaction", qmltest::Json("[\"" + txid.toStdString() + "\",true]"));
        int receiver_vout{-1};
        for (const auto& vout : raw_tx.find_value("vout").getValues()) {
            const auto& out_addr = vout.find_value("scriptPubKey").find_value("address");
            if (out_addr.isStr() && out_addr.get_str() == address.toStdString()) {
                receiver_vout = vout.find_value("n").getInt<int>();
                break;
            }
        }
        QVERIFY(receiver_vout >= 0);
        QVERIFY(qmltest::Click(m_app, "sendResultViewTransactionButton"));
        auto* details = qmltest::WaitForVisible(m_app, "activityDetailsPage");
        QVERIFY(details);
        QCOMPARE(details->property("txid").toString(), txid);
        QCOMPARE(details->property("outputIndex").toInt(), -1);
        QTRY_VERIFY(!details->property("detailsLoading").toBool());
        auto* receiver_output = qmltest::WaitForVisible(m_app, qPrintable(QString{"transactionFlowAddress_output:%1"}.arg(receiver_vout)));
        QVERIFY(receiver_output);
        QTRY_COMPARE(receiver_output->property("address").toString(), address);
        QVERIFY(qmltest::Click(m_app, "activityDetailsBackButton"));
        auto* activity_stack = qmltest::FindVisible(m_app, "activityStack");
        QVERIFY(activity_stack);
        QTRY_COMPARE(activity_stack->property("depth").toInt(), 1);
        QVERIFY(qmltest::Click(m_app, "sendTabButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "sendPage"));
        auto* use_auto_button = qmltest::Find(m_app, "sendUseAutomaticInputsButton");
        QVERIFY(use_auto_button);
        QTRY_VERIFY(!use_auto_button->property("visible").toBool());
        QVERIFY(wallet->listSelectedCoins().empty());
    }
};

QStringList SendTestArguments(const QString& selector)
{
    QStringList arguments{"-mintxfee=0.00001000", "-minrelaytxfee=0.00000100"};
    if (selector.endsWith(":respect-relay-minimum")) arguments = {"-mintxfee=0.00000100", "-minrelaytxfee=0.00001000"};
    if (selector.endsWith(":automatic-external-sub-sat")) arguments = {"-mintxfee=0.00000100", "-minrelaytxfee=0.00000100"};
    // One cached change key is enough to exercise exhaustion and recovery.
    if (selector == "lockedHardenedDescriptorWalletRebuildsReviewAfterUnlock") arguments.append("-keypool=1");
    return arguments;
}

std::unique_ptr<QObject> CreateSendTests(BitcoinQmlApplication& app, WalletMode)
{
    return std::make_unique<SendIntegrationTests>(app);
}

#include <test_send.moc>
