// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <test/integration/runner/test_cases.h>
#include <test/integration/fixture/test_wallet.h>
#include <qml/models/psbtqmlmodel.h>

#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

class PsbtIntegrationTests : public QObject
{
    Q_OBJECT
    BitcoinQmlApplication& m_app;

    QString writeFundedPsbt(const QString& wallet_name, const QString& address, const QTemporaryDir& directory, const QString& filename)
    {
        const auto params = qmltest::Json("[[], {\"" + address.toStdString() + "\": 1}, 0, {\"fee_rate\": 2}, true]");
        const auto psbt = qmltest::Rpc(m_app, "walletcreatefundedpsbt", params, wallet_name).find_value("psbt").get_str();
        auto path = directory.filePath(filename);
        QFile file{path};
        if (!file.open(QIODevice::WriteOnly)) return {};
        const auto bytes = QByteArray::fromBase64(QByteArray::fromStdString(psbt));
        if (file.write(bytes) != bytes.size()) return {};
        file.close();
        return path;
    }

public:
    explicit PsbtIntegrationTests(BitcoinQmlApplication& app) : m_app{app} {}

private Q_SLOTS:
    void failedImportPreservesTheDraftAndAllowsRetry_data()
    {
        QTest::addColumn<bool>("create_invalid_file");
        QTest::addColumn<QString>("expected_error");
        QTest::newRow("missing-file") << false << QStringLiteral("Could not open PSBT file");
        QTest::newRow("malformed-file") << true << QStringLiteral("Could not decode PSBT");
    }

    void failedImportPreservesTheDraftAndAllowsRetry()
    {
        QFETCH(bool, create_invalid_file);
        QFETCH(QString, expected_error);
        auto* recipient = qmltest::CreateWallet(m_app, "recipient");
        QVERIFY(recipient);
        const auto address = qmltest::NewAddress(m_app, recipient->name());
        auto* wallet = qmltest::CreateWallet(m_app, "signer");
        QVERIFY(wallet);
        QVERIFY(qmltest::FundWallet(m_app, *wallet));
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto invalid_path = directory.filePath("invalid.psbt");
        if (create_invalid_file) {
            QFile file{invalid_path};
            QVERIFY(file.open(QIODevice::WriteOnly));
            const QByteArray invalid{"not a PSBT"};
            QCOMPARE(file.write(invalid), invalid.size());
        }
        const auto valid_path = writeFundedPsbt(wallet->name(), address, directory, QStringLiteral("valid.psbt"));
        QVERIFY(!valid_path.isEmpty());

        QVERIFY(qmltest::Click(m_app, "sendTabButton"));
        QVERIFY(qmltest::SetText(m_app, "sendAddressInput", address));
        QVERIFY(qmltest::SetText(m_app, "sendAmountInput", "0.25"));
        auto* draft = wallet->sendRecipientList()->currentRecipient();
        QCOMPARE(draft->address()->address(), address);
        QCOMPARE(draft->amount()->satoshi(), COIN / 4);

        // Inject only the file-picker result; the menu and error handling are production QML.
        auto* path = qmltest::Find(m_app, "psbtImportPathField");
        QVERIFY(path);
        QVERIFY(path->setProperty("text", invalid_path));
        QVERIFY(qmltest::Click(m_app, "sendOptionsButton"));
        QVERIFY(qmltest::Click(m_app, "sendImportPsbtFromFileButton"));
        auto* error = qmltest::WaitForVisible(m_app, "unsupportedPsbtPopup");
        QVERIFY(error);
        QTRY_VERIFY(error->property("opened").toBool());
        auto* error_message = qmltest::FindVisible(m_app, "unsupportedPsbtPopupMessage");
        auto* review_popup = qmltest::Find(m_app, "transactionReviewPopup");
        auto* address_input = qmltest::FindVisible(m_app, "sendAddressInput");
        auto* amount_input = qmltest::FindVisible(m_app, "sendAmountInput");
        QVERIFY(error_message && review_popup && address_input && amount_input);
        QVERIFY(error_message->property("text").toString().contains(expected_error));
        QVERIFY(!review_popup->property("visible").toBool());
        QVERIFY(!wallet->currentTransaction());
        QCOMPARE(draft->address()->address(), address);
        QCOMPARE(draft->amount()->satoshi(), COIN / 4);
        QCOMPARE(address_input->property("text").toString(), draft->address()->formattedAddress());
        QCOMPARE(amount_input->property("text").toString(), QStringLiteral("0.25000000"));
        QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 0U);

        // Closing the error must allow a valid import without restarting or clearing the draft.
        QVERIFY(qmltest::Click(m_app, "unsupportedPsbtPopupOkButton"));
        QTRY_VERIFY(!error->property("visible").toBool());
        QVERIFY(path->setProperty("text", valid_path));
        QVERIFY(qmltest::Click(m_app, "sendOptionsButton"));
        QVERIFY(qmltest::Click(m_app, "sendImportPsbtFromFileButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "sendTransactionReviewPage"));
        QTRY_VERIFY(review_popup->property("opened").toBool());
        QVERIFY(wallet->currentTransaction());
        QVERIFY(wallet->currentTransactionIsImportedPsbt());
        QVERIFY(wallet->currentTransactionCanSend());
        QVERIFY(!wallet->currentTransactionCanBroadcast());
        QVERIFY(wallet->importedPsbt()->error().isEmpty());
        QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 0U);
    }

    void importSignBroadcastAndRecognizeKnownTransaction()
    {
        auto* recipient = qmltest::CreateWallet(m_app, "recipient");
        QVERIFY(recipient);
        const auto address = qmltest::NewAddress(m_app, recipient->name());
        auto* wallet = qmltest::CreateWallet(m_app, "psbt");
        QVERIFY(wallet);
        QVERIFY(qmltest::FundWallet(m_app, *wallet));
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = writeFundedPsbt(wallet->name(), address, directory, QStringLiteral("unsigned.psbt"));
        QVERIFY(!path.isEmpty());

        // Import the unsigned PSBT through the Send menu, export a copy, and sign+broadcast via the review UI.
        QVERIFY(qmltest::Click(m_app, "sendTabButton"));
        auto* import_path = qmltest::Find(m_app, "psbtImportPathField");
        QVERIFY(import_path && import_path->setProperty("text", path));
        QVERIFY(qmltest::Click(m_app, "sendOptionsButton"));
        QVERIFY(qmltest::Click(m_app, "sendImportPsbtFromFileButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "sendTransactionReviewPage"));
        auto* review_popup = qmltest::Find(m_app, "transactionReviewPopup");
        QVERIFY(review_popup);
        QTRY_VERIFY(review_popup->property("opened").toBool());
        QVERIFY(wallet->currentTransaction());
        QVERIFY(wallet->currentTransactionIsImportedPsbt());
        QVERIFY(wallet->currentTransactionCanSend());
        QVERIFY(!wallet->currentTransactionCanBroadcast());
        QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 0U);

        const auto exported_path = directory.filePath("exported.psbt");
        auto* save_path = qmltest::Find(m_app, "sendTransactionReviewSavePsbtPathField");
        QVERIFY(save_path && save_path->setProperty("text", exported_path));
        QVERIFY(qmltest::Click(m_app, "sendTransactionReviewSaveButton"));
        QTRY_VERIFY(QFileInfo{exported_path}.size() > 0);

        QVERIFY(qmltest::Click(m_app, "sendTransactionReviewSendButton"));
        auto* complete = qmltest::WaitForVisible(m_app, "sendCompletePage");
        QVERIFY(complete);
        const auto txid = complete->property("txid").toString();
        QVERIFY(!txid.isEmpty());
        QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 1U);
        QVERIFY(qmltest::Click(m_app, "sendResultDoneButton"));
        QTRY_VERIFY(!review_popup->property("visible").toBool());

        // Re-importing the already-broadcast PSBT must surface knownPsbtTxPopup.
        QVERIFY(import_path->setProperty("text", exported_path));
        QVERIFY(qmltest::Click(m_app, "sendOptionsButton"));
        QVERIFY(qmltest::Click(m_app, "sendImportPsbtFromFileButton"));
        auto* known_popup = qmltest::WaitForVisible(m_app, "knownPsbtTxPopup");
        QVERIFY(known_popup);
        QTRY_VERIFY(known_popup->property("opened").toBool());
        QCOMPARE(known_popup->property("txid").toString(), txid);
        auto* known_message = qmltest::FindVisible(m_app, "knownPsbtTxPopupMessage");
        QVERIFY(known_message);
        QVERIFY(known_message->property("text").toString().contains(QStringLiteral("already in your wallet")));
        QVERIFY(qmltest::Click(m_app, "knownPsbtTxCloseButton"));
        QTRY_VERIFY(!known_popup->property("visible").toBool());
    }

    void foreignPsbtCanBeReviewedWithoutSigning()
    {
        auto* source = qmltest::CreateWallet(m_app, "source");
        QVERIFY(source);
        QVERIFY(qmltest::FundWallet(m_app, *source));
        auto* reviewer = qmltest::CreateWallet(m_app, "reviewer");
        QVERIFY(reviewer);
        const auto address = qmltest::NewAddress(m_app, reviewer->name());
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = writeFundedPsbt(source->name(), address, directory, QStringLiteral("foreign.psbt"));
        QVERIFY(!path.isEmpty());
        QVERIFY(qmltest::Click(m_app, "sendTabButton"));
        auto* import_path = qmltest::Find(m_app, "psbtImportPathField");
        QVERIFY(import_path && import_path->setProperty("text", path));
        QVERIFY(qmltest::Click(m_app, "sendOptionsButton"));
        QVERIFY(qmltest::Click(m_app, "sendImportPsbtFromFileButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "sendTransactionReviewPage"));
        auto* review_popup = qmltest::Find(m_app, "transactionReviewPopup");
        QVERIFY(review_popup);
        QTRY_VERIFY(review_popup->property("opened").toBool());
        auto* warning = qmltest::WaitForVisible(m_app, "sendTransactionReviewWarning");
        auto* send_button = qmltest::Find(m_app, "sendTransactionReviewSendButton");
        auto* save_button = qmltest::FindVisible(m_app, "sendTransactionReviewSaveButton");
        QVERIFY(warning && send_button && save_button);
        QCOMPARE(warning->property("message").toString(), QStringLiteral("This wallet does not have the keys to sign this transaction."));
        QVERIFY(!send_button->property("visible").toBool());
        QVERIFY(save_button->property("visible").toBool());
        QVERIFY(reviewer->currentTransaction());
        QVERIFY(reviewer->currentTransactionIsImportedPsbt());
        QVERIFY(!reviewer->currentTransactionCanSend());
        QVERIFY(!reviewer->currentTransactionCanBroadcast());
        QVERIFY(!reviewer->sendTransaction());
        QCOMPARE(qmltest::Rpc(m_app, "getrawmempool").size(), 0U);
        QVERIFY(qmltest::Click(m_app, "sendTransactionReviewCloseButton"));
        QTRY_VERIFY(!review_popup->property("visible").toBool());
        QVERIFY(qmltest::WaitForVisible(m_app, "sendOptionsButton"));
        auto* address_input = qmltest::FindVisible(m_app, "sendAddressInput");
        auto* amount_input = qmltest::FindVisible(m_app, "sendAmountInput");
        QVERIFY(address_input && amount_input);
        QCOMPARE(address_input->property("text").toString(), QString{});
        QCOMPARE(amount_input->property("text").toString(), QString{});
    }

    void feeReplacementRequiresConfirmation()
    {
        auto* wallet = qmltest::CreateWallet(m_app);
        QVERIFY(wallet);
        QVERIFY(qmltest::FundWallet(m_app, *wallet));
        auto* recipient = wallet->sendRecipientList()->currentRecipient();
        recipient->setAddress(qmltest::NewAddress(m_app, wallet->name()));
        recipient->amount()->setSatoshi(COIN);
        wallet->setCustomFeeEnabled(true);
        wallet->setCustomFeeRate("1");
        QVERIFY2(wallet->prepareTransaction(), qPrintable(wallet->transactionError()));
        QVERIFY2(wallet->sendTransaction(), qPrintable(wallet->transactionError()));
        const auto txid = wallet->currentTransaction()->txid();
        auto* bump = wallet->bumpModel();
        bump->prepareFeeBump(txid, 2);
        QCOMPARE(bump->state(), BumpTransactionModel::NeedsConfirmation);
        QCOMPARE(qmltest::Rpc(m_app, "getrawmempool")[0].get_str(), txid.toStdString());
        QVERIFY2(bump->confirmFeeBump(), qPrintable(bump->errorText()));
        QCOMPARE(bump->state(), BumpTransactionModel::Succeeded);
        QVERIFY(bump->newTxid() != txid);
        const auto pool = qmltest::Rpc(m_app, "getrawmempool");
        QCOMPARE(pool.size(), 1U);
        QCOMPARE(pool[0].get_str(), bump->newTxid().toStdString());
    }
};

std::unique_ptr<QObject> CreatePsbtTests(BitcoinQmlApplication& app, WalletMode)
{
    return std::make_unique<PsbtIntegrationTests>(app);
}

#include <test_psbt.moc>
