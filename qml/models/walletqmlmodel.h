// Copyright (c) 2024 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_WALLETQMLMODEL_H
#define BITCOIN_QML_MODELS_WALLETQMLMODEL_H

#include <qml/asynctask.h>
#include <qml/models/addresslistmodel.h>
#include <qml/models/bumptransactionmodel.h>
#include <qml/models/coinslistmodel.h>
#include <qml/models/paymentrequest.h>
#include <qml/models/preferencesstore.h>
#include <qml/models/receiverequesthistorymodel.h>
#include <qml/models/sendrecipient.h>
#include <qml/models/sendrecipientslistmodel.h>
#include <qml/models/signverifymessagemodel.h>
#include <qml/models/transactionactivitymodel.h>
#include <qml/models/walletbackupmodel.h>
#include <qml/models/walletqmlmodeltransaction.h>
#include <qml/models/walletsecuritymodel.h>
#include <qml/nodesession.h>
#include <qml/threadpool.h>
#include <qml/walletsession.h>

#include <consensus/amount.h>
#include <interfaces/handler.h>
#include <interfaces/wallet.h>
#include <policy/feerate.h>
#include <policy/policy.h>
#include <psbt.h>
#include <support/allocators/secure.h>
#include <wallet/coincontrol.h>

#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QThread>
#include <QTimer>
#include <QVariantList>

namespace interfaces {
class Node;
} // namespace interfaces

class PsbtQmlModel;

struct SendFeePreview {
    CAmount fee{0};
    int inputs{0};
    CAmount rate_per_kvb{0};
    std::optional<CAmount> maximum_amount;
    bool sweeps_wallet{false};
    bool operator==(const SendFeePreview&) const = default;
};

class WalletQmlModel : public QObject
{
    Q_OBJECT

public:
    enum class KeyScheme {
        SingleKey = 0,
        WatchOnly,
        MultiKey,
        ExternalSigner,
    };
    Q_ENUM(KeyScheme)

    enum class PsbtImportResult {
        PsbtUnsupported = 0,
        WalletCanSign,
        WalletCannotSign,
        TransactionAlreadyKnown,
    };
    Q_ENUM(PsbtImportResult)

private:
    Q_PROPERTY(bool available READ available NOTIFY availableChanged)
    Q_PROPERTY(QString name READ name NOTIFY nameChanged)
    Q_PROPERTY(QString displayName READ displayName NOTIFY displayNameChanged)
    Q_PROPERTY(QString balance READ balance NOTIFY balanceChanged)
    Q_PROPERTY(qint64 balanceSatoshi READ balanceSatoshi NOTIFY balanceChanged)
    Q_PROPERTY(bool hasExternalSigner READ hasExternalSigner CONSTANT)
    Q_PROPERTY(TransactionActivityModel* transactionActivityModel READ transactionActivityModel CONSTANT)
    Q_PROPERTY(AddressListModel* addressListModel READ addressListModel CONSTANT)
    Q_PROPERTY(CoinsListModel* coinsListModel READ coinsListModel CONSTANT)
    Q_PROPERTY(SendRecipientsListModel* recipients READ sendRecipientList CONSTANT)
    Q_PROPERTY(SignVerifyMessageModel* signVerifyMessageModel READ signVerifyMessageModel CONSTANT)
    Q_PROPERTY(PaymentRequest* currentPaymentRequest READ currentPaymentRequest CONSTANT)
    Q_PROPERTY(PaymentRequest* receivingAddress READ receivingAddress CONSTANT)
    Q_PROPERTY(PaymentRequest* detailPaymentRequest READ detailPaymentRequest CONSTANT)
    Q_PROPERTY(ReceiveRequestHistoryModel* receiveRequests READ receiveRequests CONSTANT)
    Q_PROPERTY(bool receiveRequestReconciliationPending READ receiveRequestReconciliationPending NOTIFY receiveRequestReconciliationPendingChanged)
    Q_PROPERTY(WalletQmlModelTransaction* currentTransaction READ currentTransaction NOTIFY currentTransactionChanged)
    Q_PROPERTY(QVariantMap currentTransactionFlow READ currentTransactionFlow NOTIFY currentTransactionChanged)
    Q_PROPERTY(bool sendDraftSweepsWallet READ sendDraftSweepsWallet NOTIFY feeEstimateRevisionChanged)
    Q_PROPERTY(bool currentTransactionSweepsWallet READ currentTransactionSweepsWallet NOTIFY currentTransactionChanged)
    Q_PROPERTY(bool currentTransactionIsImportedPsbt READ currentTransactionIsImportedPsbt NOTIFY currentTransactionChanged)
    Q_PROPERTY(unsigned int targetBlocks READ feeTargetBlocks WRITE setFeeTargetBlocks NOTIFY feeTargetBlocksChanged)
    Q_PROPERTY(qint64 estimatedFeeSatoshi READ estimatedFeeSatoshi NOTIFY estimatedFeeChanged)
    Q_PROPERTY(QString estimatedFeeRate READ estimatedFeeRate NOTIFY estimatedFeeChanged)
    Q_PROPERTY(int estimatedInputCount READ estimatedInputCount NOTIFY estimatedFeeChanged)
    Q_PROPERTY(qint64 sendTotalSatoshi READ sendTotalSatoshi NOTIFY sendAmountExhaustsBalanceChanged)
    Q_PROPERTY(qint64 availableSendBalanceSatoshi READ availableSendBalanceSatoshi NOTIFY balanceChanged)
    Q_PROPERTY(SendRecipient* maximumRecipient READ maximumRecipient NOTIFY maximumRecipientChanged)
    Q_PROPERTY(QString estimatedFee READ estimatedFee NOTIFY estimatedFeeChanged)
    Q_PROPERTY(bool sendAmountExhaustsBalance READ sendAmountExhaustsBalance NOTIFY sendAmountExhaustsBalanceChanged)
    Q_PROPERTY(bool customFeeEnabled READ customFeeEnabled WRITE setCustomFeeEnabled NOTIFY customFeeEnabledChanged)
    Q_PROPERTY(QString customFeeRate READ customFeeRate WRITE setCustomFeeRate NOTIFY customFeeRateChanged)
    Q_PROPERTY(bool customFeeRateValid READ customFeeRateValid NOTIFY customFeeRateValidChanged)
    Q_PROPERTY(double minimumCustomFeeRate READ minimumCustomFeeRate CONSTANT)
    Q_PROPERTY(bool feeEstimatePending READ feeEstimatePending NOTIFY feeEstimatePendingChanged)
    Q_PROPERTY(int feeEstimateRevision READ feeEstimateRevision NOTIFY feeEstimateRevisionChanged)
    Q_PROPERTY(BumpTransactionModel* bumpModel READ bumpModel CONSTANT)
    Q_PROPERTY(WalletSecurityModel* security READ security CONSTANT)
    Q_PROPERTY(WalletBackupModel* backup READ backup CONSTANT)
    Q_PROPERTY(bool isWalletLoaded READ isWalletLoaded NOTIFY walletIsLoadedChanged)
    Q_PROPERTY(int displayUnit READ displayUnit WRITE setDisplayUnit NOTIFY displayUnitChanged)
    Q_PROPERTY(bool isEncrypted READ isEncrypted NOTIFY securityStateChanged)
    Q_PROPERTY(bool isLocked READ isLocked NOTIFY securityStateChanged)
    Q_PROPERTY(QString keyScheme READ keyScheme CONSTANT)
    Q_PROPERTY(WalletQmlModel::KeyScheme keySchemeKind READ keySchemeKind CONSTANT)
    Q_PROPERTY(QString privateKeysStatus READ privateKeysStatus CONSTANT)
    Q_PROPERTY(QString externalSignerStatus READ externalSignerStatus CONSTANT)
    Q_PROPERTY(bool canManagePassphrase READ canManagePassphrase CONSTANT)
    Q_PROPERTY(QString transactionError READ transactionError NOTIFY transactionErrorChanged)
    Q_PROPERTY(bool transactionNeedsUnlock READ transactionNeedsUnlock NOTIFY transactionNeedsUnlockChanged)
    Q_PROPERTY(bool currentTransactionCanSend READ currentTransactionCanSend NOTIFY currentTransactionChanged)
    Q_PROPERTY(bool currentTransactionCanBroadcast READ currentTransactionCanBroadcast NOTIFY currentTransactionChanged)
    Q_PROPERTY(QString currentTransactionReviewMessage READ currentTransactionReviewMessage NOTIFY currentTransactionChanged)
    Q_PROPERTY(QString settingsError READ settingsError NOTIFY settingsErrorChanged)
    Q_PROPERTY(PsbtQmlModel* importedPsbt READ importedPsbt CONSTANT)

public:
    explicit WalletQmlModel(std::shared_ptr<WalletSession> session, QObject* parent = nullptr);
    WalletQmlModel(std::unique_ptr<interfaces::Wallet> wallet, interfaces::Node* node = nullptr, QObject* parent = nullptr);
    WalletQmlModel(QObject *parent = nullptr);
    ~WalletQmlModel();

    QString name() const;
    QString displayName() const;
    void setDisplayName(const QString& display_name);
    QString balance() const;
    qint64 balanceSatoshi() const;
    bool hasExternalSigner() const { return m_session && m_session->hasExternalSigner(); }
    Q_INVOKABLE bool commitPaymentRequest();
    Q_INVOKABLE bool commitPaymentRequestWithPassphrase(const QString& passphrase);
    Q_INVOKABLE void reloadReceiveRequests();
    Q_INVOKABLE bool removeReceiveRequest(const QString& request_id);
    Q_INVOKABLE bool loadPaymentRequest(const QString& request_id);
    Q_INVOKABLE bool loadPaymentRequestDetail(const QString& request_id);
    Q_INVOKABLE bool updatePaymentRequest(const QString& request_id, qint64 amount, const QString& label, const QString& message, const QString& note);
    Q_INVOKABLE void usePaymentRequestAsTemplate(const QString& request_id);

    TransactionActivityModel* transactionActivityModel();
    AddressListModel* addressListModel() const { return m_address_list_model; }
    BumpTransactionModel* bumpModel() const { return m_bump_transaction_model; }
    WalletSecurityModel* security() const { return m_security_model; }
    WalletBackupModel* backup() const { return m_backup_model; }
    CoinsListModel* coinsListModel() const { return m_coins_list_model; }
    SendRecipientsListModel* sendRecipientList() const { return m_send_recipients; }
    SignVerifyMessageModel* signVerifyMessageModel() const { return m_sign_verify_message_model; }
    PaymentRequest* currentPaymentRequest() const { return m_current_payment_request; }
    PaymentRequest* receivingAddress() const { return m_receiving_address; }
    Q_INVOKABLE bool ensureReceivingAddress(bool next = false, const QString& address_type = {});
    Q_INVOKABLE bool ensureReceivingAddressWithPassphrase(const QString& passphrase, bool next = false, const QString& address_type = {});
    Q_INVOKABLE bool commitReceivingPaymentRequest();
    PaymentRequest* detailPaymentRequest() const { return m_detail_payment_request; }
    ReceiveRequestHistoryModel* receiveRequests() const { return m_receive_requests; }
    bool receiveRequestReconciliationPending() const { return m_receive_reconciliation_pending || m_receive_reconciliation_applying; }
    bool receiveRequestReconciliationApplying() const { return m_receive_reconciliation_applying; }
    WalletQmlModelTransaction* currentTransaction() const { return m_current_transaction; }
    QVariantMap currentTransactionFlow() const;
    bool sendDraftSweepsWallet() const;
    bool currentTransactionSweepsWallet() const { return m_current_transaction && m_current_transaction_source == CurrentTransactionSource::SendDraft && m_current_transaction_sweeps_wallet; }
    bool currentTransactionIsImportedPsbt() const { return m_current_transaction_source == CurrentTransactionSource::ImportedPsbt; }
    QString estimatedFee() const;
    qint64 estimatedFeeSatoshi() const;
    QString estimatedFeeRate() const;
    int estimatedInputCount() const;
    qint64 sendTotalSatoshi() const;
    qint64 availableSendBalanceSatoshi() const;
    SendRecipient* maximumRecipient() const { return m_maximum_recipient.data(); }
    Q_INVOKABLE void useMaximum();
    Q_INVOKABLE void setCustomFeeTarget(unsigned int target);
    CFeeRate dustRelayFee() const;
    bool sendAmountExhaustsBalance() const;
    bool customFeeEnabled() const { return m_custom_fee_enabled; }
    QString customFeeRate() const { return m_custom_fee_rate; }
    bool customFeeRateValid() const;
    double minimumCustomFeeRate() const;
    bool feeEstimatePending() const { return m_fee_estimate_pending; }
    int feeEstimateRevision() const { return m_fee_estimate_revision; }
    Q_INVOKABLE bool prepareTransaction();
    Q_INVOKABLE void approveExternalSignerTransaction();
    Q_INVOKABLE bool prepareTransactionWithPassphrase(const QString& passphrase);
    Q_INVOKABLE bool sendTransaction();
    Q_INVOKABLE bool sendTransactionWithPassphrase(const QString& passphrase);
    Q_INVOKABLE bool broadcastCurrentTransaction();
    Q_INVOKABLE QVariantList availableReceiveAddressTypes() const;
    Q_INVOKABLE QString defaultReceiveAddressType() const;
    Q_INVOKABLE QString estimatedFeeForTarget(unsigned int target_blocks) const;
    Q_INVOKABLE int feeTargetIndex(unsigned int target_blocks) const;
    Q_INVOKABLE void scheduleFeeEstimates();
    Q_INVOKABLE bool setCurrentPaymentRequestAddress(QString address);
    Q_INVOKABLE bool encryptWallet(const QString& passphrase);
    Q_INVOKABLE bool changeWalletPassphrase(const QString& old_passphrase, const QString& new_passphrase);
    Q_INVOKABLE bool backupWallet(const QString& path);
    Q_INVOKABLE void clearSettingsError();
    Q_INVOKABLE void setDefaultReceiveAddressType(const QString& address_type);
    Q_INVOKABLE QString receiveAddressTypeLabel(const QString& address_type) const;
    Q_INVOKABLE bool importPsbtFromFile(const QString& path);
    Q_INVOKABLE bool saveCurrentTransactionAsPsbt(const QString& path);
    Q_INVOKABLE void discardCurrentTransaction();
    PsbtQmlModel* importedPsbt() const { return m_imported_psbt_model; }
    std::shared_ptr<WalletSession> walletSession() const { return m_session; }
    NodeSession* nodeSession() const { return m_node_session; }
    // False once the wallet is unloading or closing. Set from the unload
    // notification's own thread, before the GUI hears about it.
    bool available() const { return m_session && !m_unload_requested->load(); }
    void beginShutdown(bool remove_wallet = false);

    bool setAddressLabel(const QString& address, const QString& label);
    // Propagate an edited address book label to any payment request saved for
    // that address (the reverse of the request-save address book sync).
    void syncPaymentRequestNoteToAddress(const QString& address, const QString& label);

    void selectCoin(const COutPoint& output);
    void unselectCoin(const COutPoint& output);
    bool isSelectedCoin(const COutPoint& output);
    std::vector<COutPoint> listSelectedCoins() const;
    Q_INVOKABLE void clearSelectedCoins();
    void setSelectedCoins(const std::vector<COutPoint>& outputs);
    unsigned int feeTargetBlocks() const;
    void setFeeTargetBlocks(unsigned int target_blocks);
    void setCustomFeeEnabled(bool enabled);
    void setCustomFeeRate(const QString& fee_rate);

    bool isWalletLoaded() const { return m_is_wallet_loaded; }
    void setWalletLoaded(bool loaded);
    int displayUnit() const { return m_display_unit; }
    void setDisplayUnit(int unit);
    bool isEncrypted() const { return m_security_model && m_security_model->isEncrypted(); }
    bool isLocked() const { return m_security_model && m_security_model->isLocked(); }
    QString keyScheme() const;
    KeyScheme keySchemeKind() const;
    static KeyScheme keySchemeForWallet(interfaces::Wallet& wallet);
    static QString keySchemeDisplayText(KeyScheme scheme);
    QString privateKeysStatus() const;
    QString externalSignerStatus() const;
    bool canManagePassphrase() const;
    QString transactionError() const { return m_transaction_error; }
    bool transactionNeedsUnlock() const { return m_transaction_needs_unlock; }
    bool currentTransactionCanSend() const { return m_current_transaction && m_current_transaction_can_send; }
    bool currentTransactionCanBroadcast() const { return m_current_transaction && m_current_transaction_can_broadcast; }
    QString currentTransactionReviewMessage() const { return m_current_transaction_review_message; }
    QString settingsError() const { return m_settings_error; }
    void setNodeSession(NodeSession* node_session);

Q_SIGNALS:
    void shutdownFinished();
    void nameChanged();
    void displayNameChanged();
    void balanceChanged();
    void currentTransactionChanged();
    void feeTargetBlocksChanged();
    void estimatedFeeChanged();
    void sendAmountExhaustsBalanceChanged();
    void customFeeEnabledChanged();
    void customFeeRateChanged();
    void customFeeRateValidChanged();
    void feeEstimatePendingChanged();
    void feeEstimateRevisionChanged();
    void maximumRecipientChanged();
    void walletIsLoadedChanged();
    void receiveRequestReconciliationPendingChanged();
    void receivingAddressFinished(bool success, bool needsUnlock, const QString& error);
    void paymentRequestCommitted(bool success, const QString& requestId, bool needsUnlock, const QString& error);
    void paymentRequestUpdated(const QString& requestId, bool success);
    void paymentRequestRemoved(const QString& requestId, bool success);
    void prepareTransactionFinished(bool success, bool needsUnlock, const QString& error);
    void sendTransactionFinished(bool success, const QString& txid, bool needsUnlock, const QString& error);
    void broadcastTransactionFinished(bool success, const QString& txid, const QString& error);
    void psbtImportFinished(WalletQmlModel::PsbtImportResult result);
    void psbtSaveFinished(const QString& error);
    void externalSignerApprovalSucceeded();
    void externalSignerApprovalPartiallySucceeded();
    void externalSignerApprovalFailed(const QString& message, bool signerNotFound);
    void displayUnitChanged(int unit);
    void securityStateChanged();
    void transactionErrorChanged();
    void transactionNeedsUnlockChanged();
    void availableChanged();
    void walletUnloaded();
    void settingsErrorChanged();
    void addressListChanged();
    // Forwarded on the GUI thread; models must not read wallet state from the
    // Core callback while it holds the wallet lock.
    void transactionChanged(const QString& txid, int change);

private:
    enum class CurrentTransactionSource {
        None,
        SendDraft,
        ImportedPsbt,
    };

    void initializeBackend();
    void refreshBalance();
    void refreshSelectedBalance();
    CAmount availableBalanceForCurrentControl() const;
    void initializeFeeEstimator();
    void setMaximumRecipient(SendRecipient* recipient);
    void updateMaximumAmount();
    void requestFeeEstimatesNow();
    void applyFeeEstimates(const QHash<unsigned int, SendFeePreview>& estimates,
                           const std::optional<SendFeePreview>& custom_estimate,
                           quint64 request_id);
    std::optional<CAmount> selectedFeeEstimate() const;
    std::optional<SendFeePreview> selectedFeePreview() const;
    void clearFeeEstimates();
    unsigned int nextPaymentRequestId() const;
    void subscribeToWalletSignals();
    void refreshSecurityState();
    bool prepareTransactionInternal(std::optional<SecureString> passphrase);
    bool ensureReceivingAddressInternal(std::optional<SecureString> passphrase, bool next, const QString& address_type);
    bool commitPaymentRequestInternal(std::optional<SecureString> passphrase, bool from_receiving);
    void refreshReceiveRequestPayments();
    void removeReceiveRequestPayment(const Txid& txid);
    void handleReceiveTransactionUpdate(const Txid& id, ChangeType change, std::shared_ptr<std::atomic<int>> pending);
    void pollUnconfirmedReceiveRequestPayments();
    void updateReceivePaymentPollTimer();
    CAmount receivedPaymentRequestAmount(const QString& address) const;
    void updateReceivedPaymentRequestAmounts();
    void applyPersistedPaymentRequestNoteUpdates(const std::vector<QmlRecentRequestEntry>& updated_entries);
    bool sendTransactionInternal(std::optional<SecureString> passphrase = std::nullopt);
    void clearTransactionStatus();
    void setTransactionStatus(const QString& error, bool needs_unlock = false);
    void setSettingsError(const QString& error);
    QString persistedReceiveAddressTypeKey() const;
    void savePersistedReceiveAddress(const QString& address);

    // Fallback pool/preferences/node session only used by the legacy (unique_ptr<Wallet>, Node*) test constructor.
    std::unique_ptr<execution::ThreadPool> m_owned_pool;
    std::unique_ptr<PreferencesStore> m_owned_preferences;
    std::unique_ptr<NodeSession> m_owned_node_session;
    std::shared_ptr<WalletSession> m_session;
    std::unique_ptr<execution::AsyncTask> m_balance_task;
    std::unique_ptr<execution::AsyncTask> m_fee_estimate_task;
    std::unique_ptr<execution::AsyncTask> m_external_signer_task;
    std::unique_ptr<execution::AsyncTask> m_receive_reload_task;
    std::unique_ptr<execution::AsyncTask> m_send_task;
    std::unique_ptr<execution::AsyncTask> m_psbt_save_task;
    CAmount m_cached_balance{0};
    CAmount m_cached_available_balance{0};
    std::optional<CAmount> m_cached_selected_available_balance;
    quint64 m_selected_balance_revision{0};
    quint64 m_custom_fee_lookup_id{0};
    bool m_broadcast_pending{false};
    CFeeRate m_dust_relay_fee{DUST_RELAY_TX_FEE};
    QString m_saved_receive_address_type;
    QString m_persisted_receive_address;
    bool m_stopping{false};
    NodeSession* m_node_session{nullptr};
    TransactionActivityModel* m_transaction_activity_model{nullptr};
    AddressListModel* m_address_list_model{nullptr};
    BumpTransactionModel* m_bump_transaction_model{nullptr};
    WalletSecurityModel* m_security_model{nullptr};
    WalletBackupModel* m_backup_model{nullptr};
    CoinsListModel* m_coins_list_model{nullptr};
    SendRecipientsListModel* m_send_recipients{nullptr};
    SignVerifyMessageModel* m_sign_verify_message_model{nullptr};
    PaymentRequest* m_current_payment_request{nullptr};
    PaymentRequest* m_receiving_address{nullptr};
    PaymentRequest* m_detail_payment_request{nullptr};
    ReceiveRequestHistoryModel* m_receive_requests{nullptr};
    // Derived from wallet transactions, rebuilt on load and replaced per txid on updates.
    std::map<Txid, std::map<QString, CAmount>> m_receive_request_payments;
    std::map<QString, CAmount> m_receive_request_totals;
    std::map<QString, std::set<Txid>> m_receive_request_txids_by_address;
    std::set<Txid> m_receive_request_unconfirmed_txids;
    QTimer m_receive_payment_poll_timer;
    bool m_receive_payment_poll_pending{false};
    quint64 m_receive_payment_revision{0};
    QSet<QString> m_receive_request_addresses;
    bool m_receive_reconciliation_pending{false};
    bool m_receive_reconciliation_applying{false};
    bool m_receive_reconciliation_requested{false};
    std::shared_ptr<std::atomic<int>> m_receive_request_notifications_pending{std::make_shared<std::atomic<int>>(0)};
    WalletQmlModelTransaction* m_current_transaction{nullptr};
    wallet::CCoinControl m_coin_control;
    QPointer<SendRecipient> m_maximum_recipient;
    QMetaObject::Connection m_maximum_amount_connection;
    QMetaObject::Connection m_maximum_recipient_destroyed_connection;
    bool m_updating_maximum{false};
    std::unique_ptr<PartiallySignedTransaction> m_current_psbt;
    QVariantMap m_current_transaction_raw_flow;
    CurrentTransactionSource m_current_transaction_source{CurrentTransactionSource::None};
    bool m_current_transaction_can_send{false};
    bool m_current_transaction_sweeps_wallet{false};
    bool m_current_transaction_can_broadcast{false};
    QString m_current_transaction_review_message;
    QTimer* m_fee_estimation_timer{nullptr};
    QHash<unsigned int, SendFeePreview> m_fee_estimates;
    std::optional<SendFeePreview> m_custom_fee_estimate;
    QString m_custom_fee_rate;
    quint64 m_fee_estimate_request_id{0};
    int m_fee_estimate_revision{0};
    bool m_custom_fee_enabled{false};
    bool m_fee_estimate_pending{false};
    bool m_is_wallet_loaded{false};
    QString m_transaction_error;
    bool m_transaction_needs_unlock{false};
    QString m_settings_error;
    QString m_display_name;
    std::shared_ptr<std::atomic<bool>> m_unload_requested{std::make_shared<std::atomic<bool>>(false)};
    int m_display_unit{0};
    PsbtQmlModel* m_imported_psbt_model{nullptr};
};

#endif // BITCOIN_QML_MODELS_WALLETQMLMODEL_H
