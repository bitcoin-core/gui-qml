// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <test/integration/runner/test_cases.h>
#include <test/integration/fixture/test_wallet.h>
#include <common/args.h>
#include <qml/models/activityfilterproxymodel.h>
#include <util/fs.h>

#include <QClipboard>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QSignalSpy>

class ReceiveIntegrationTests : public QObject
{
    Q_OBJECT
    BitcoinQmlApplication& m_app;

    QObject* addressRow(const QString& address)
    {
        QList<QQuickItem*> pending{m_app.window()->contentItem()};
        while (!pending.isEmpty()) {
            auto* item = pending.takeLast();
            if (item->objectName() == "addressRow" && item->property("address").toString() == address) return item;
            pending.append(item->childItems());
        }
        return nullptr;
    }

    bool hasTransaction(WalletQmlModel& wallet, const QString& txid)
    {
        auto* activity = wallet.transactionActivityModel();
        for (int row{0}; row < activity->rowCount(); ++row) {
            if (activity->index(row, 0).data(TransactionActivityModel::TxidRole).toString() == txid) return true;
        }
        return false;
    }

public:
    explicit ReceiveIntegrationTests(BitcoinQmlApplication& app) : m_app{app} {}

private Q_SLOTS:
    void privateNotesSyncWithoutChangingPublicPaymentMetadata()
    {
        auto* wallet = qmltest::CreateWallet(m_app);
        QVERIFY(wallet);
        auto* request = wallet->currentPaymentRequest();
        request->amount()->setSatoshi(10'000);
        request->setLabel("Alice");
        request->setMessage("pizza");
        request->setNoteSelf("Private lunch note");
        QVERIFY(wallet->commitPaymentRequest());
        const auto id = request->id();
        const auto address = request->address();
        const auto uri = request->qrPayload();
        QVERIFY(!id.isEmpty());
        QVERIFY(!address.isEmpty());
        QVERIFY(!uri.contains("Private"));
        QCOMPARE(wallet->receiveRequests()->count(), 1);
        QCOMPARE(wallet->getAddressLabel(address), QStringLiteral("Private lunch note"));
        QSignalSpy changed{wallet->receiveRequests(), &QAbstractItemModel::dataChanged};
        QVERIFY(wallet->addressListModel()->setAddressLabel(address, "Renamed on Addresses page"));
        QTRY_VERIFY(!changed.isEmpty());
        QVERIFY(wallet->loadPaymentRequestDetail(id));
        QCOMPARE(wallet->detailPaymentRequest()->noteSelf(), QStringLiteral("Renamed on Addresses page"));
        QCOMPARE(wallet->detailPaymentRequest()->label(), QStringLiteral("Alice"));
        QCOMPARE(wallet->detailPaymentRequest()->message(), QStringLiteral("pizza"));
        QCOMPARE(wallet->detailPaymentRequest()->qrPayload(), uri);
        QVERIFY(qmltest::Click(m_app, "activityTabButton"));
        QVERIFY(qmltest::SetText(m_app, "activitySearchField", "Renamed on Addresses page"));
        auto* filter = qobject_cast<ActivityFilterProxyModel*>(qmltest::Find(m_app, "activityFilterProxyModel"));
        QVERIFY(filter);
        QTRY_COMPARE(filter->rowCount(), 1);
        QCOMPARE(filter->data(filter->index(0, 0), TransactionActivityModel::LabelRole).toString(), QStringLiteral("Renamed on Addresses page"));

        // Opening the request from Activity opens the modal without pushing onto the stack.
        auto* request_row = qmltest::WaitForVisible(m_app, "activityRequest_1");
        QVERIFY(request_row);
        auto* open_button = qmltest::FindVisible(request_row, "activityRowOpenButton");
        QVERIFY(open_button);
        QVERIFY(qmltest::Click(open_button));
        auto* modal = qmltest::WaitForVisible(m_app, "paymentRequestModal");
        QVERIFY(modal);
        QTRY_VERIFY(modal->property("opened").toBool());
        auto* stack = qmltest::FindVisible(m_app, "activityStack");
        QVERIFY(stack);
        QCOMPARE(stack->property("depth").toInt(), 1);

        // "Request again" prefills Receive on a fresh address without duplicating history.
        QVERIFY(qmltest::Click(m_app, "paymentRequestMoreButton"));
        auto* menu = qmltest::WaitForVisible(m_app, "paymentRequestMoreMenu");
        QVERIFY(menu);
        QTRY_VERIFY(menu->property("opened").toBool());
        QVERIFY(qmltest::Click(m_app, "requestPaymentAgainMenuButton"));
        QTRY_VERIFY(!modal->property("visible").toBool());
        auto* receive_tab = qmltest::FindVisible(m_app, "receiveTabButton");
        QVERIFY(receive_tab);
        QTRY_VERIFY(receive_tab->property("checked").toBool());
        auto* receive_page = qmltest::WaitForVisible(m_app, "requestPaymentPage");
        QVERIFY(receive_page);
        auto* label_input = qmltest::FindVisible(receive_page, "requestPaymentYourNameInput");
        QVERIFY(label_input);
        QTRY_COMPARE(label_input->property("text").toString(), QStringLiteral("Alice"));
        auto* message_input = qmltest::FindVisible(receive_page, "requestPaymentMessageInput");
        QVERIFY(message_input);
        QCOMPARE(message_input->property("text").toString(), QStringLiteral("pizza"));
        auto* note_input = qmltest::FindVisible(receive_page, "requestPaymentNoteSelfInput");
        QVERIFY(note_input);
        QCOMPARE(note_input->property("text").toString(), QStringLiteral("Renamed on Addresses page"));
        QTRY_VERIFY(!wallet->receivingAddress()->address().isEmpty() && wallet->receivingAddress()->address() != address);
        QCOMPARE(wallet->receiveRequests()->count(), 1);

        wallet->reloadReceiveRequests();
        QVERIFY(wallet->loadPaymentRequestDetail(id));
        QCOMPARE(wallet->detailPaymentRequest()->noteSelf(), QStringLiteral("Renamed on Addresses page"));
        QCOMPARE(wallet->detailPaymentRequest()->qrPayload(), uri);

        // Delete the request through the modal menu and confirmation dialog.
        QVERIFY(qmltest::Click(m_app, "activityTabButton"));
        request_row = qmltest::WaitForVisible(m_app, "activityRequest_1");
        QVERIFY(request_row);
        open_button = qmltest::FindVisible(request_row, "activityRowOpenButton");
        QVERIFY(open_button);
        QVERIFY(qmltest::Click(open_button));
        modal = qmltest::WaitForVisible(m_app, "paymentRequestModal");
        QVERIFY(modal);
        QTRY_VERIFY(modal->property("opened").toBool());
        QVERIFY(qmltest::Click(m_app, "paymentRequestMoreButton"));
        menu = qmltest::WaitForVisible(m_app, "paymentRequestMoreMenu");
        QVERIFY(menu);
        QTRY_VERIFY(menu->property("opened").toBool());
        QVERIFY(qmltest::Click(m_app, "requestPaymentDeleteMenuButton"));
        auto* confirm = qmltest::WaitForVisible(m_app, "requestPaymentDeleteConfirmation");
        QVERIFY(confirm);
        QTRY_VERIFY(confirm->property("opened").toBool());
        QVERIFY(qmltest::Click(m_app, "deletePaymentRequestConfirmButton"));
        QTRY_VERIFY(!modal->property("visible").toBool());
        QTRY_COMPARE(wallet->receiveRequests()->count(), 0);
        QVERIFY(!wallet->loadPaymentRequestDetail(id));
    }

    void receivingAddressCanBeReusedOrReplaced()
    {
        auto* wallet = qmltest::CreateWallet(m_app);
        QVERIFY(wallet);

        // The Receive page defaults to bech32m and persists per-wallet picker choices.
        QVERIFY(qmltest::Click(m_app, "receiveTabButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "requestPaymentPage"));
        QTRY_VERIFY(wallet->receivingAddress()->address().startsWith(QStringLiteral("bcrt1p")));
        const auto read_saved_type = [&]() -> QString {
            QFile file{QString::fromStdString(fs::PathToString(gArgs.GetDataDirNet() / "settings.json"))};
            if (!file.open(QIODevice::ReadOnly)) return {};
            const auto settings = qmltest::Json(file.readAll().toStdString());
            const auto& types = settings.find_value("qml_receive_address_types");
            if (!types.isObject()) return {};
            const auto& value = types.find_value(wallet->name().toStdString());
            return value.isStr() ? QString::fromStdString(value.get_str()) : QString{};
        };
        QTRY_COMPARE(read_saved_type(), QStringLiteral("bech32m"));

        QVERIFY(qmltest::Click(m_app, "receiveAddressSettingsButton"));
        auto* type_menu = qmltest::WaitForVisible(m_app, "receiveAddressTypeMenu");
        QVERIFY(type_menu);
        QTRY_VERIFY(type_menu->property("opened").toBool());
        auto* type_picker = qmltest::FindVisible(m_app, "receiveAddressTypePicker");
        QVERIFY(type_picker);
        QCOMPARE(type_picker->property("currentValue").toString(), QStringLiteral("bech32m"));
        QVERIFY(qmltest::Click(m_app, "receiveAddressType_bech32"));
        QTRY_VERIFY(!type_menu->property("visible").toBool());
        QCOMPARE(type_picker->property("currentValue").toString(), QStringLiteral("bech32"));
        QTRY_VERIFY(wallet->receivingAddress()->address().startsWith(QStringLiteral("bcrt1q")));
        QTRY_COMPARE(read_saved_type(), QStringLiteral("bech32"));

        const auto address = wallet->receivingAddress()->address();
        QVERIFY(!address.isEmpty());
        QVERIFY(wallet->ensureReceivingAddress());
        QCOMPARE(wallet->receivingAddress()->address(), address);
        QVERIFY(wallet->ensureReceivingAddress(true));
        QVERIFY(wallet->receivingAddress()->address() != address);
        const auto types = wallet->availableReceiveAddressTypes();
        QVERIFY(!types.isEmpty());
        QVERIFY(wallet->ensureReceivingAddress(true, "legacy"));
        const auto legacy = wallet->receivingAddress()->address();
        QVERIFY(legacy.startsWith('m') || legacy.startsWith('n'));
    }

    void signingUnlocksOnlyForTheOperation()
    {
        auto* wallet = qmltest::CreateWallet(m_app);
        QVERIFY(wallet);
        const auto address = qmltest::NewAddress(m_app, wallet->name(), "legacy");
        QVERIFY(wallet->encryptWallet("signing password"));
        auto* signer = wallet->signVerifyMessageModel();
        QVERIFY(!signer->signMessage(address, "integration message"));
        QVERIFY(signer->signingNeedsUnlock());
        QVERIFY(!signer->signMessageWithPassphrase(address, "integration message", "incorrect"));
        QVERIFY(signer->signMessageWithPassphrase(address, "integration message", "signing password"));
        const auto signature = signer->signature();
        QVERIFY(!signature.isEmpty());
        QVERIFY(signer->verifyMessage(address, "integration message", signature));
        QVERIFY(!signer->verifyMessage(address, "changed message", signature));
        QVERIFY(wallet->isLocked());
        QCOMPARE(qmltest::Rpc(m_app, "getwalletinfo", {}, wallet->name()).find_value("unlocked_until").getInt<int64_t>(), 0);
    }

    void receivingUnlockCanBeCancelledRetriedAndRelocks()
    {
        auto* wallet = qmltest::CreateLockedHardenedWallet(m_app, "receive_unlock", "receiving password");
        QVERIFY(wallet);
        const auto info = qmltest::Rpc(m_app, "getwalletinfo", {}, wallet->name());
        const auto cached_keys = info.find_value("keypoolsize").getInt<int>();
        for (int i{0}; i < cached_keys; ++i) qmltest::NewAddress(m_app, wallet->name());
        QCOMPARE(qmltest::Rpc(m_app, "getwalletinfo", {}, wallet->name()).find_value("keypoolsize").getInt<int>(), 0);
        QVERIFY(wallet->receivingAddress()->address().isEmpty());

        // Cancelling address creation must leave both Core and request history unchanged.
        QVERIFY(qmltest::Click(m_app, "receiveTabButton"));
        auto* popup = qmltest::WaitForVisible(m_app, "receivePassphrasePopup");
        QVERIFY(popup);
        QTRY_VERIFY(popup->property("opened").toBool());
        QVERIFY(qmltest::SetText(m_app, "receivePassphraseField", "cancelled password"));
        QVERIFY(qmltest::Click(m_app, "receivePassphraseCancelButton"));
        QTRY_VERIFY(!popup->property("visible").toBool());
        QVERIFY(qmltest::SecretTextLocations(m_app.window(), "cancelled password").isEmpty());
        auto* passphrase_field = qmltest::Find(m_app, "receivePassphraseField");
        QVERIFY(passphrase_field);
        QCOMPARE(passphrase_field->property("text").toString(), QString{});
        QVERIFY(wallet->receivingAddress()->address().isEmpty());
        QCOMPARE(wallet->receiveRequests()->count(), 0);
        QVERIFY(wallet->isLocked());
        QCOMPARE(qmltest::Rpc(m_app, "getwalletinfo", {}, wallet->name()).find_value("unlocked_until").getInt<int64_t>(), 0);

        // Reopening Receive retries the exhausted keypool, with a visible password error.
        QVERIFY(qmltest::Click(m_app, "activityTabButton"));
        QVERIFY(qmltest::Click(m_app, "receiveTabButton"));
        QTRY_VERIFY(popup->property("opened").toBool());
        QVERIFY(qmltest::SetText(m_app, "receivePassphraseField", "wrong password"));
        QVERIFY(qmltest::Click(m_app, "receivePassphraseConfirmButton"));
        auto* error = qmltest::WaitForVisible(m_app, "receivePassphraseError");
        QVERIFY(error);
        QVERIFY(error->property("text").toString().contains("incorrect"));
        QVERIFY(popup->property("opened").toBool());
        passphrase_field = qmltest::FindVisible(m_app, "receivePassphraseField");
        QVERIFY(passphrase_field);
        QCOMPARE(passphrase_field->property("text").toString(), QString{});
        QVERIFY(qmltest::SecretTextLocations(m_app.window(), "wrong password").isEmpty());
        QVERIFY(wallet->receivingAddress()->address().isEmpty());
        QVERIFY(wallet->isLocked());
        QCOMPARE(wallet->receiveRequests()->count(), 0);
        QCOMPARE(qmltest::Rpc(m_app, "getwalletinfo", {}, wallet->name()).find_value("unlocked_until").getInt<int64_t>(), 0);

        // A correct password generates the requested address and immediately relocks.
        QVERIFY(qmltest::SetText(m_app, "receivePassphraseField", "receiving password"));
        QVERIFY(qmltest::Click(m_app, "receivePassphraseConfirmButton"));
        QTRY_VERIFY(!popup->property("visible").toBool());
        QVERIFY(qmltest::SecretTextLocations(m_app.window(), "receiving password").isEmpty());
        const auto address = wallet->receivingAddress()->address();
        QVERIFY(!address.isEmpty());
        auto* generate_button = qmltest::FindVisible(m_app, "requestPaymentGenerateButton");
        QVERIFY(generate_button);
        QTRY_VERIFY(generate_button->property("enabled").toBool());
        const auto address_info = qmltest::Rpc(m_app, "getaddressinfo", qmltest::Json("[\"" + address.toStdString() + "\"]"), wallet->name());
        QVERIFY(address_info.find_value("ismine").get_bool());
        QCOMPARE(address_info.find_value("witness_version").getInt<int>(), 0);
        QVERIFY(wallet->isLocked());
        QCOMPARE(qmltest::Rpc(m_app, "getwalletinfo", {}, wallet->name()).find_value("unlocked_until").getInt<int64_t>(), 0);
        QCOMPARE(wallet->receiveRequests()->count(), 0);
        QVERIFY(wallet->currentPaymentRequest()->id().isEmpty());

        // The next-address request must survive another unlock, without reusing this address.
        QVERIFY(QMetaObject::invokeMethod(qmltest::FindVisible(m_app, "requestPaymentPage"), "ensureReceivingAddress",
                                         Q_ARG(QVariant, true), Q_ARG(QVariant, QStringLiteral("bech32"))));
        QTRY_VERIFY(popup->property("opened").toBool());
        QVERIFY(qmltest::SetText(m_app, "receivePassphraseField", "receiving password"));
        QVERIFY(qmltest::Click(m_app, "receivePassphraseConfirmButton"));
        QTRY_VERIFY(!popup->property("visible").toBool());
        QVERIFY(qmltest::SecretTextLocations(m_app.window(), "receiving password").isEmpty());
        QVERIFY(!wallet->receivingAddress()->address().isEmpty());
        QVERIFY(wallet->receivingAddress()->address() != address);
        QVERIFY(wallet->isLocked());
        QCOMPARE(qmltest::Rpc(m_app, "getwalletinfo", {}, wallet->name()).find_value("unlocked_until").getInt<int64_t>(), 0);
        QCOMPARE(wallet->receiveRequests()->count(), 0);
    }

    void addressDetailsCreateAndUpdateTheSamePaymentRequest()
    {
        auto* wallet = qmltest::CreateWallet(m_app);
        QVERIFY(wallet);
        const auto address = QString::fromStdString(qmltest::Rpc(m_app, "getnewaddress", qmltest::Json("[\"invoice 1024\"]"), wallet->name()).get_str());
        QVERIFY(qmltest::SelectSettings(m_app, "wallet"));
        QVERIFY(qmltest::Click(m_app, "walletAddressesRow"));
        QVERIFY(qmltest::WaitForVisible(m_app, "addressListPage"));
        QTRY_VERIFY(addressRow(address));
        QVERIFY(qmltest::Click(qmltest::FindVisible(addressRow(address), "addressRowDetailsButton")));
        QVERIFY(qmltest::WaitForVisible(m_app, "addressDetailsPopup"));
        QVERIFY(qmltest::Click(m_app, "addressDetailsCreatePaymentRequestButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "requestPaymentPage"));
        QCOMPARE(wallet->receivingAddress()->address(), address);
        auto* note_row = qmltest::FindVisible(m_app, "requestPaymentNoteRow");
        QVERIFY(note_row);
        QCOMPARE(note_row->property("value").toString(), QStringLiteral("invoice 1024"));
        QVERIFY(qmltest::SetText(m_app, "requestPaymentAmountInput", "0.25"));
        QVERIFY(QMetaObject::invokeMethod(qmltest::FindVisible(m_app, "requestPaymentAmountInput"), "editingFinished"));
        QVERIFY(qmltest::Click(m_app, "requestPaymentGenerateButton"));
        auto* modal = qmltest::WaitForVisible(m_app, "paymentRequestModal");
        QVERIFY(modal);
        QTRY_VERIFY(modal->property("opened").toBool());
        QCOMPARE(wallet->receiveRequests()->count(), 1);

        // Copying the QR image from the modal menu populates the clipboard and keeps the modal open.
        QGuiApplication::clipboard()->clear();
        auto* qr = qmltest::WaitForVisible(m_app, "requestPaymentQRImage");
        QVERIFY(qr);
        constexpr int IMAGE_READY{1}; // QQuickImageBase::Ready
        QTRY_COMPARE(qr->property("status").toInt(), IMAGE_READY);
        QVERIFY(qmltest::Click(m_app, "paymentRequestMoreButton"));
        auto* menu = qmltest::WaitForVisible(m_app, "paymentRequestMoreMenu");
        QVERIFY(menu);
        QTRY_VERIFY(menu->property("opened").toBool());
        QVERIFY(qmltest::Click(m_app, "requestPaymentCopyQRMenuButton"));
        QTRY_VERIFY(!menu->property("visible").toBool());
        QTRY_VERIFY(!QGuiApplication::clipboard()->image().isNull());
        QCOMPARE(QGuiApplication::clipboard()->image().size(), QSize(736, 736));
        auto* error = qmltest::Find(m_app, "requestPaymentError");
        QVERIFY(error != nullptr);
        QCOMPARE(error->property("text").toString(), QString{});
        QVERIFY(modal->property("opened").toBool());
        QGuiApplication::clipboard()->clear();

        QVERIFY(qmltest::Click(m_app, "paymentRequestModalClose"));

        // The Addresses stack is retained, and its action now views the saved request.
        QVERIFY(qmltest::Click(m_app, "desktopWalletSettingsTabButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "addressListPage"));
        QTRY_VERIFY(addressRow(address));
        QVERIFY(qmltest::Click(qmltest::FindVisible(addressRow(address), "addressRowDetailsButton")));
        auto* action = qmltest::WaitForVisible(m_app, "addressDetailsCreatePaymentRequestButton");
        QVERIFY(action);
        QCOMPARE(action->property("text").toString(), QStringLiteral("View payment request"));
        QVERIFY(qmltest::Click(action));
        auto* activity_tab = qmltest::FindVisible(m_app, "activityTabButton");
        QVERIFY(activity_tab);
        QTRY_VERIFY(activity_tab->property("checked").toBool());
        auto* stack = qmltest::FindVisible(m_app, "activityStack");
        QVERIFY(stack);
        QCOMPARE(stack->property("depth").toInt(), 1);
        modal = qmltest::WaitForVisible(m_app, "paymentRequestModal");
        QVERIFY(modal);
        QTRY_VERIFY(modal->property("opened").toBool());
        QVERIFY(qmltest::SetText(m_app, "requestPaymentAmountInput", "0.5"));
        QVERIFY(QMetaObject::invokeMethod(qmltest::FindVisible(m_app, "requestPaymentAmountInput"), "editingFinished"));
        QCOMPARE(wallet->receiveRequests()->count(), 1);
        QVERIFY(qmltest::Click(m_app, "requestPaymentUpdateButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "requestPaymentCopyButton"));
        QCOMPARE(wallet->receiveRequests()->count(), 1);
        auto* address_text = qmltest::FindVisible(m_app, "requestPaymentAddressText");
        QVERIFY(address_text);
        QCOMPARE(address_text->property("address").toString(), address);
        QVERIFY(qmltest::Click(m_app, "paymentRequestModalClose"));
        QVERIFY(qmltest::Click(m_app, "desktopWalletSettingsTabButton"));
        QVERIFY(qmltest::WaitForVisible(m_app, "addressListPage"));
    }

    void replacementAndConfirmedPaymentsDoNotDoubleCountReceipts()
    {
        auto* payer = qmltest::CreateWallet(m_app, "payer");
        QVERIFY(payer);
        QVERIFY(qmltest::FundWallet(m_app, *payer));
        auto* receiver = qmltest::CreateWallet(m_app, "receiver");
        QVERIFY(receiver);
        auto* request = receiver->currentPaymentRequest();
        request->amount()->setSatoshi(10'000);
        request->setMessage("pizza");
        request->setNoteSelf("Private lunch note");
        QVERIFY(receiver->commitPaymentRequest());
        const auto id = request->id();
        const auto address = request->address();
        QVERIFY(receiver->loadPaymentRequestDetail(id));
        auto* detail = receiver->detailPaymentRequest();

        // Open the unpaid request in the modal so we can verify its live transition to paid state.
        QVERIFY(qmltest::Click(m_app, "activityTabButton"));
        auto* request_row = qmltest::WaitForVisible(m_app, "activityRequest_1");
        QVERIFY(request_row);
        auto* open_button = qmltest::FindVisible(request_row, "activityRowOpenButton");
        QVERIFY(open_button);
        QVERIFY(qmltest::Click(open_button));
        auto* modal = qmltest::WaitForVisible(m_app, "paymentRequestModal");
        QVERIFY(modal);
        QTRY_VERIFY(modal->property("opened").toBool());
        auto* modal_content = modal->property("contentItem").value<QObject*>();
        QVERIFY(modal_content);
        auto* qr = qmltest::Find(modal_content, "requestPaymentQRImage");
        QVERIFY(qr);
        QTRY_VERIFY(qr->property("visible").toBool());

        const auto original = qmltest::Rpc(m_app, "sendtoaddress", qmltest::Json("{\"address\":\"" + address.toStdString() + "\",\"amount\":0.00001,\"fee_rate\":1}"), payer->name()).get_str();
        QTRY_VERIFY_WITH_TIMEOUT(detail->paymentReceived(), 30'000);
        QTRY_COMPARE(detail->receivedAmountSatoshi(), 1'000);
        QVERIFY(detail->qrPayload().isEmpty());

        // Paid requests hide the QR code/actions and freeze public fields and address sharing.
        auto* status = qmltest::FindVisible(modal_content, "paymentRequestStatus");
        QVERIFY(status);
        QTRY_COMPARE(status->property("text").toString(), QStringLiteral("Payment received"));
        QTRY_VERIFY(!qr->property("visible").toBool());
        for (const auto* field_name : {"requestPaymentAmountInput", "requestPaymentYourNameInput", "requestPaymentMessageInput"}) {
            auto* field = qmltest::Find(modal_content, field_name);
            QVERIFY2(field, field_name);
            QVERIFY2(!field->property("enabled").toBool(), field_name);
        }
        auto* address_text = qmltest::FindVisible(modal_content, "requestPaymentAddressText");
        QVERIFY(address_text);
        QVERIFY(!address_text->property("interactive").toBool());
        QVERIFY(qmltest::Click(m_app, "paymentRequestMoreButton"));
        auto* menu = qmltest::WaitForVisible(m_app, "paymentRequestMoreMenu");
        QVERIFY(menu);
        QTRY_VERIFY(menu->property("opened").toBool());
        auto* menu_content = menu->property("contentItem").value<QObject*>();
        QVERIFY(menu_content);
        auto* delete_button = qmltest::FindVisible(menu_content, "requestPaymentDeleteMenuButton");
        QVERIFY(delete_button);
        QVERIFY(delete_button->property("visible").toBool());
        for (const auto* qr_action : {"requestPaymentCopyQRMenuButton", "requestPaymentSaveQRMenuButton"}) {
            auto* button = qmltest::Find(menu_content, qr_action);
            QVERIFY2(button, qr_action);
            QVERIFY2(!button->property("visible").toBool(), qr_action);
        }
        QVERIFY(QMetaObject::invokeMethod(menu, "close"));
        QTRY_VERIFY(!menu->property("visible").toBool());
        QVERIFY(qmltest::Click(m_app, "paymentRequestModalClose"));
        QTRY_VERIFY(!modal->property("visible").toBool());
        const auto replacement = qmltest::Rpc(m_app, "bumpfee", qmltest::Json("[\"" + original + "\",{\"fee_rate\":20}]"), payer->name());
        const auto replacement_id = QString::fromStdString(replacement.find_value("txid").get_str());
        QVERIFY(replacement_id != QString::fromStdString(original));
        QTRY_VERIFY_WITH_TIMEOUT(hasTransaction(*receiver, replacement_id), 30'000);
        QTRY_VERIFY_WITH_TIMEOUT(!receiver->receiveRequestReconciliationPending(), 30'000);
        QCOMPARE(detail->receivedAmountSatoshi(), 1'000);

        const auto mining_address = qmltest::NewAddress(m_app, payer->name());
        const auto mine = [&] {
            qmltest::Rpc(m_app, "generatetoaddress", qmltest::Json("[1,\"" + mining_address.toStdString() + "\"]"));
            // Mining returns before wallet notifications and reconciliation finish.
            qmltest::Rpc(m_app, "syncwithvalidationinterfacequeue");
        };
        mine();
        QTRY_VERIFY_WITH_TIMEOUT(!receiver->receiveRequestReconciliationPending(), 30'000);
        QCOMPARE(detail->receivedAmountSatoshi(), 1'000);
        const auto second = QString::fromStdString(qmltest::Rpc(m_app, "sendtoaddress", qmltest::Json("{\"address\":\"" + address.toStdString() + "\",\"amount\":0.00002,\"fee_rate\":1}"), payer->name()).get_str());
        QTRY_VERIFY_WITH_TIMEOUT(hasTransaction(*receiver, second), 30'000);
        QTRY_COMPARE(detail->receivedAmountSatoshi(), 3'000);
        mine();
        QTRY_VERIFY_WITH_TIMEOUT(!receiver->receiveRequestReconciliationPending(), 30'000);
        QCOMPARE(detail->receivedAmountSatoshi(), 3'000);
        // Saves can also be refused while a queued transaction notification is
        // pending. Retry that busy result without changing the public metadata.
        QTRY_VERIFY_WITH_TIMEOUT(receiver->updatePaymentRequest(id, 10'000, {}, "pizza", "Partial payment received"), 30'000);
        QVERIFY(receiver->loadPaymentRequestDetail(id));
        QCOMPARE(detail->noteSelf(), QStringLiteral("Partial payment received"));
        QCOMPARE(detail->message(), QStringLiteral("pizza"));
        QCOMPARE(receiver->receiveRequests()->count(), 1);
        QVERIFY(detail->paymentReceived());
    }
};

std::unique_ptr<QObject> CreateReceiveTests(BitcoinQmlApplication& app, WalletMode)
{
    return std::make_unique<ReceiveIntegrationTests>(app);
}

QStringList ReceiveTestArguments(const QString& selector)
{
    return selector == "receivingUnlockCanBeCancelledRetriedAndRelocks" ? QStringList{"-keypool=1"} : QStringList{};
}

#include <test_receive.moc>
