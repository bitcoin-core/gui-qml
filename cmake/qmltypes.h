// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_CMAKE_QMLTYPES_H
#define BITCOIN_CMAKE_QMLTYPES_H


#include <bitcoin-build-config.h> // IWYU pragma: keep
#include <qml/appmode.h>
#include <qml/applicationmodels.h>
#include <qml/bitcoinamount.h>
#include <qml/buildinfo.h>
#include <qml/clipboard.h>
#include <qml/globalsettings.h>
#include <qml/motionpreference.h>
#include <qml/components/blockclockdial.h>
#include <qml/controls/linegraph.h>
#include <qml/models/activityfilterproxymodel.h>
#include <qml/models/activityexportoperation.h>
#include <qml/models/activitydetailmodel.h>
#include <qml/models/addresslistmodel.h>
#include <qml/models/fileexportoperation.h>
#include <qml/models/filesaveoperation.h>
#include <qml/models/banlistmodel.h>
#include <qml/models/bitcoinaddress.h>
#include <qml/models/bitcoinurimodel.h>
#include <qml/models/sendimportcontroller.h>
#include <qml/models/preparationoperation.h>
#include <qml/models/psbtoperation.h>
#include <qml/models/paymentrequestdeletecontroller.h>
#include <qml/models/paymentrequestviewcontroller.h>
#include <qml/models/senddraftcontroller.h>
#include <qml/models/walletpasswordcontroller.h>
#include <qml/models/walletbackupcontroller.h>
#include <qml/models/feebumpcontroller.h>
#include <qml/models/peercommandcontroller.h>
#include <qml/models/settingsnavigationcontroller.h>
#include <qml/models/senddraftinterface.h>
#include <qml/models/sendoperation.h>
#include <qml/models/transactionreviewcontroller.h>
#include <qml/models/transactionreviewinterface.h>
#include <qml/models/blockclockmodel.h>
#include <qml/models/bumptransactionmodel.h>
#include <qml/models/chainmodel.h>
#include <qml/models/coinslistmodel.h>
#include <qml/models/debuglogmodel.h>
#include <qml/models/exacttextdocument.h>
#include <qml/models/texteditormodel.h>
#include <qml/models/walletreceivemodel.h>
#include <qml/components/qrimageitem.h>
#include <qml/models/messagesigningprompt.h>
#include <qml/models/flowdetailsmodel.h>
#include <qml/models/desktoptrayiconcontroller.h>
#include <qml/models/desktopwindowbehaviormodel.h>
#include <qml/models/networkstatusmodel.h>
#include <qml/models/networktraffictower.h>
#include <qml/models/nodemodel.h>
#include <qml/models/networkmodel.h>
#include <qml/models/runtimepromptmodel.h>
#include <qml/nodelifecycle.h>
#include <qml/models/monospaceoutputmodel.h>
#include <qml/uiservices.h>
#include <qml/models/onboardingoptionsmodel.h>
#include <qml/models/settingsmodel.h>
#include <qml/models/settingseditormodel.h>
#include <qml/models/uipreferences.h>
#include <qml/models/peerdetailsmodel.h>
#include <qml/models/peercommandmodel.h>
#include <qml/models/peercommandoperation.h>
#include <qml/models/peerselectionmodel.h>
#include <qml/models/peerlistmodel.h>
#include <qml/models/peerlistproxymodel.h>
#include <qml/models/psbtqmlmodel.h>
#include <qml/models/receiverequesthistorymodel.h>
#include <qml/models/receiverequestoperation.h>
#include <qml/models/rpcconsolemodel.h>
#include <qml/models/sendrecipient.h>
#include <qml/models/feeselectionmodel.h>
#include <qml/models/sendrecipientslistmodel.h>
#include <qml/models/signverifymessagemodel.h>
#include <qml/models/signerdiscoverymodel.h>
#include <qml/models/walletselectionmodel.h>
#include <qml/models/walletcreationmodel.h>
#include <qml/models/walletlifecyclequeuemodel.h>
#include <qml/models/transaction.h>
#include <qml/models/transactionactivitymodel.h>
#include <qml/models/walletlistmodel.h>
#include <qml/models/walletmodel.h>
#include <qml/models/walletsendimport.h>
#include <qml/models/transactionreviewmodel.h>
#include <qml/qmlfiledialog.h>
#include <qml/nativelistmodel.h>
#include <qml/urlopener.h>
#include <qml/walletcontroller.h>

#include <QtQml/qqml.h>

struct FloatQueueForeign {
    Q_GADGET
    QML_FOREIGN(QQueue<float>)
    QML_ANONYMOUS
    QML_SEQUENTIAL_CONTAINER(float)
};

struct ApplicationModelsForeign {
    Q_GADGET
    QML_FOREIGN(ApplicationModels)
    QML_NAMED_ELEMENT(ApplicationModels)
    QML_SINGLETON
};

struct DesktopRequestModelForeign {
    Q_GADGET
    QML_FOREIGN(DesktopRequestModel)
    QML_NAMED_ELEMENT(DesktopRequestModel)
    QML_UNCREATABLE("Owned by the application")
};

struct RpcOutputListModelForeign {
    Q_GADGET
    QML_FOREIGN(RpcOutputListModel)
    QML_ANONYMOUS
};

// Tooling descriptions of the types registered by RegisterQmlTypes().
// This target generates metadata only; it is never linked into the application.
struct AppModeForeign {
    Q_GADGET
    QML_FOREIGN(AppMode)
    QML_NAMED_ELEMENT(AppMode)
    QML_SINGLETON
};

struct BuildInfoForeign {
    Q_GADGET
    QML_FOREIGN(BuildInfo)
    QML_NAMED_ELEMENT(BuildInfo)
    QML_SINGLETON
};

struct ClipboardForeign {
    Q_GADGET
    QML_FOREIGN(Clipboard)
    QML_NAMED_ELEMENT(Clipboard)
    QML_SINGLETON
};

struct GlobalSettingsForeign {
    Q_GADGET
    QML_FOREIGN(GlobalSettings)
    QML_NAMED_ELEMENT(GlobalSettings)
    QML_SINGLETON
};

struct MotionPreferenceForeign {
    Q_GADGET
    QML_FOREIGN(MotionPreference)
    QML_NAMED_ELEMENT(MotionPreference)
    QML_SINGLETON
};

struct UrlOpenerForeign {
    Q_GADGET
    QML_FOREIGN(UrlOpener)
    QML_NAMED_ELEMENT(UrlOpener)
    QML_SINGLETON
};

struct BitcoinUriModelForeign {
    Q_GADGET
    QML_FOREIGN(BitcoinUriModel)
    QML_NAMED_ELEMENT(BitcoinUri)
    QML_SINGLETON
};

struct FileSaveOperationForeign {
    Q_GADGET
    QML_FOREIGN(FileSaveOperation)
    QML_NAMED_ELEMENT(FileSaveOperation)
    QML_UNCREATABLE("Started by a save request")
};

struct QmlFileDialogForeign {
    Q_GADGET
    QML_FOREIGN(QmlFileDialog)
    QML_NAMED_ELEMENT(AppFileDialog)
};

struct BlockClockDialForeign {
    Q_GADGET
    QML_FOREIGN(BlockClockDial)
    QML_NAMED_ELEMENT(BlockClockDial)
};

struct AppPreferencesForeign {
    Q_GADGET
    QML_FOREIGN(AppPreferences)
    QML_NAMED_ELEMENT(AppPreferences)
};

struct UiPreferencesStoreForeign {
    Q_GADGET
    QML_FOREIGN(UiPreferencesStore)
    QML_NAMED_ELEMENT(UiPreferencesStore)
    QML_UNCREATABLE("Owned by the application engine")
};

struct UiServicesForeign {
    Q_GADGET
    QML_FOREIGN(UiServices)
    QML_NAMED_ELEMENT(UiServices)
    QML_UNCREATABLE("Owned by the application")
};

struct LineGraphForeign {
    Q_GADGET
    QML_FOREIGN(LineGraph)
    QML_NAMED_ELEMENT(LineGraph)
};

struct PeerDetailsModelForeign {
    Q_GADGET
    QML_FOREIGN(PeerDetailsModel)
    QML_NAMED_ELEMENT(PeerDetailsModel)
    QML_UNCREATABLE("Owned by the application")
};

struct PeerCommandModelForeign {
    Q_GADGET
    QML_FOREIGN(PeerCommandModel)
    QML_NAMED_ELEMENT(PeerCommandModel)
    QML_UNCREATABLE("Application peer commands")
};
struct PeerActionsInterfaceForeign {
    Q_GADGET
    QML_FOREIGN(PeerActionsInterface)
    QML_NAMED_ELEMENT(PeerActionsInterface)
    QML_UNCREATABLE("A peer")
};

struct PeerCommandControllerForeign {
    Q_GADGET
    QML_FOREIGN(PeerCommandController)
    QML_NAMED_ELEMENT(PeerCommandController)
};

struct PeerCommandOperationForeign {
    Q_GADGET
    QML_FOREIGN(PeerCommandOperation)
    QML_NAMED_ELEMENT(PeerCommandOperation)
    QML_UNCREATABLE("Created by a peer action")
};
struct PeerCommandResultForeign {
    Q_GADGET
    QML_FOREIGN(PeerCommandResult)
    QML_NAMED_ELEMENT(PeerCommandResult)
    QML_UNCREATABLE("Value type")
};
struct PeerSelectionModelForeign {
    Q_GADGET
    QML_FOREIGN(PeerSelectionModel)
    QML_NAMED_ELEMENT(PeerSelectionModel)
};

struct DebugLogModelForeign {
    Q_GADGET
    QML_FOREIGN(DebugLogModel)
    QML_NAMED_ELEMENT(DebugLogModel)
    QML_UNCREATABLE("Owned by the application")
};

struct RpcConsoleModelForeign {
    Q_GADGET
    QML_FOREIGN(RpcConsoleModel)
    QML_NAMED_ELEMENT(RpcConsoleModel)
    QML_UNCREATABLE("Owned by the application")
};

struct MonospaceOutputModelForeign {
    Q_GADGET
    QML_FOREIGN(MonospaceOutputModel)
    QML_NAMED_ELEMENT(MonospaceOutputModel)
};

struct NativeListModelForeign {
    Q_GADGET
    QML_FOREIGN(NativeListModel)
    QML_ANONYMOUS
};

struct WalletCreationModelForeign { Q_GADGET QML_FOREIGN(WalletCreationModel) QML_NAMED_ELEMENT(WalletCreationModel) QML_UNCREATABLE("Owned by a wallet creation form") };
struct SignerDiscoveryModelForeign { Q_GADGET QML_FOREIGN(SignerDiscoveryModel) QML_NAMED_ELEMENT(SignerDiscoveryModel) QML_UNCREATABLE("Owned by the wallet controller") };
struct SignerDiscoveryErrorForeign { Q_GADGET QML_FOREIGN(SignerDiscoveryError) QML_NAMED_ELEMENT(SignerDiscoveryError) QML_UNCREATABLE("Value type") };
struct WalletCreationTextForeign { Q_GADGET QML_FOREIGN(WalletCreationText) QML_NAMED_ELEMENT(WalletCreationText) QML_UNCREATABLE("Owned by a wallet creation form") };
struct WalletLifecycleOperationForeign { Q_GADGET QML_FOREIGN(WalletLifecycleOperation) QML_NAMED_ELEMENT(WalletLifecycleOperation) QML_UNCREATABLE("Created by a wallet lifecycle operation") };
struct WalletLifecycleOperationPromptForeign { Q_GADGET QML_FOREIGN(WalletLifecycleOperationPrompt) QML_NAMED_ELEMENT(WalletLifecycleOperationPrompt) QML_UNCREATABLE("Created by a wallet lifecycle operation") };
struct WalletLifecycleQueueModelForeign { Q_GADGET QML_FOREIGN(WalletLifecycleQueueModel) QML_NAMED_ELEMENT(WalletLifecycleQueueModel) };
struct WalletLifecycleOperationErrorForeign { Q_GADGET QML_FOREIGN(WalletLifecycleOperationError) QML_ANONYMOUS };
struct WalletLifecycleOperationResultForeign { Q_GADGET QML_FOREIGN(WalletLifecycleOperationResult) QML_ANONYMOUS };
struct WalletActionResultForeign { Q_GADGET QML_FOREIGN(WalletActionResult) QML_ANONYMOUS };

struct WalletValidationModelForeign {
    Q_GADGET
    QML_FOREIGN(WalletValidationModel)
    QML_NAMED_ELEMENT(WalletValidationModel)
    QML_UNCREATABLE("Owned by the wallet controller")
};

struct ExactTextDocumentForeign { Q_GADGET QML_FOREIGN(ExactTextDocument) QML_NAMED_ELEMENT(ExactTextDocument) };
struct TextEditorModelForeign { Q_GADGET QML_FOREIGN(TextEditorModel) QML_NAMED_ELEMENT(TextEditorModel) QML_UNCREATABLE("Owned by an editor factory") };
struct TextEditInputForeign { Q_GADGET QML_FOREIGN(TextEditInput) QML_NAMED_ELEMENT(TextEditInput) QML_UNCREATABLE("Owned by an editor") };
struct TextEditClosePromptForeign { Q_GADGET QML_FOREIGN(TextEditClosePrompt) QML_NAMED_ELEMENT(TextEditClosePrompt) QML_UNCREATABLE("Owned by an editor") };
struct TextEditErrorForeign { Q_GADGET QML_FOREIGN(TextEditError) QML_ANONYMOUS };
struct TextEditConflictForeign { Q_GADGET QML_FOREIGN(TextEditConflict) QML_ANONYMOUS };
struct TextEditSaveResultForeign { Q_GADGET QML_FOREIGN(TextEditSaveResult) QML_ANONYMOUS };
struct WalletReceiveModelForeign { Q_GADGET QML_FOREIGN(WalletReceiveModel) QML_NAMED_ELEMENT(WalletReceiveModel) QML_UNCREATABLE("Owned by a wallet") };
struct ReceivedPaymentsModelForeign { Q_GADGET QML_FOREIGN(ReceivedPaymentsModel) QML_NAMED_ELEMENT(ReceivedPaymentsModel) QML_UNCREATABLE("Owned by a wallet") };
struct RequestPaymentModelForeign { Q_GADGET QML_FOREIGN(RequestPaymentModel) QML_NAMED_ELEMENT(RequestPaymentModel) QML_UNCREATABLE("Owned by an original request") };
struct PaymentRequestEditorModelForeign { Q_GADGET QML_FOREIGN(PaymentRequestEditorModel) QML_NAMED_ELEMENT(PaymentRequestEditorModel) QML_UNCREATABLE("Owned by the receive editor factory") };
struct AddressReservationModelForeign { Q_GADGET QML_FOREIGN(AddressReservationModel) QML_NAMED_ELEMENT(AddressReservationModel) QML_UNCREATABLE("Owned by a wallet receive model") };
struct ReceiveAuthorizationPromptForeign { Q_GADGET QML_FOREIGN(ReceiveAuthorizationPrompt) QML_NAMED_ELEMENT(ReceiveAuthorizationPrompt) QML_UNCREATABLE("Created by an address reservation") };
struct RequestSharingModelForeign { Q_GADGET QML_FOREIGN(RequestSharingModel) QML_NAMED_ELEMENT(RequestSharingModel) QML_UNCREATABLE("Owned by a payment request") };
struct ShareOperationForeign { Q_GADGET QML_FOREIGN(ShareOperation) QML_NAMED_ELEMENT(ShareOperation) QML_UNCREATABLE("Created by a sharing action") };
struct RequestImageExportOperationForeign { Q_GADGET QML_FOREIGN(RequestImageExportOperation) QML_NAMED_ELEMENT(RequestImageExportOperation) QML_UNCREATABLE("Created by an export action") };
struct ReceiveErrorForeign { Q_GADGET QML_FOREIGN(ReceiveError) QML_NAMED_ELEMENT(ReceiveError) QML_UNCREATABLE("Value type") };
struct ReceiveTypeStatusForeign { Q_GADGET QML_FOREIGN(ReceiveTypeStatus) QML_NAMED_ELEMENT(ReceiveTypeStatus) QML_UNCREATABLE("Value type") };
struct SharingErrorForeign { Q_GADGET QML_FOREIGN(SharingError) QML_NAMED_ELEMENT(SharingError) QML_UNCREATABLE("Value type") };
struct RequestImageExportErrorForeign { Q_GADGET QML_FOREIGN(RequestImageExportError) QML_NAMED_ELEMENT(RequestImageExportError) QML_UNCREATABLE("Value type") };
struct RequestSaveResultForeign { Q_GADGET QML_FOREIGN(RequestSaveResult) QML_ANONYMOUS };
struct ShareResultForeign { Q_GADGET QML_FOREIGN(ShareResult) QML_ANONYMOUS };
struct QrImageItemForeign { Q_GADGET QML_FOREIGN(QrImageItem) QML_NAMED_ELEMENT(QrImageItem) };
struct MessageSigningPromptForeign { Q_GADGET QML_FOREIGN(MessageSigningPrompt) QML_NAMED_ELEMENT(MessageSigningPrompt) QML_UNCREATABLE("Owned by a signing attempt") };
struct MessageSigningErrorForeign { Q_GADGET QML_FOREIGN(MessageSigningError) QML_ANONYMOUS };
struct MessageVerificationSnapshotForeign { Q_GADGET QML_FOREIGN(MessageVerificationSnapshot) QML_ANONYMOUS };

struct BitcoinAmountForeign {
    Q_GADGET
    QML_FOREIGN(BitcoinAmount)
    QML_NAMED_ELEMENT(BitcoinAmount)
};

struct BitcoinAddressForeign {
    Q_GADGET
    QML_FOREIGN(BitcoinAddress)
    QML_NAMED_ELEMENT(BitcoinAddress)
};

struct ImportOperationForeign { Q_GADGET QML_FOREIGN(ImportOperation) QML_NAMED_ELEMENT(ImportOperation) QML_UNCREATABLE("An import owned by its source") };
struct SendImportInterfaceForeign { Q_GADGET QML_FOREIGN(SendImportInterface) QML_NAMED_ELEMENT(SendImportInterface) QML_UNCREATABLE("A send draft") };
struct SendImportControllerForeign { Q_GADGET QML_FOREIGN(SendImportController) QML_NAMED_ELEMENT(SendImportController) };
struct PreparationOperationForeign { Q_GADGET QML_FOREIGN(PreparationOperation) QML_NAMED_ELEMENT(PreparationOperation) QML_UNCREATABLE("Started by a wallet") };
struct SendDraftInterfaceForeign { Q_GADGET QML_FOREIGN(SendDraftInterface) QML_NAMED_ELEMENT(SendDraftInterface) QML_UNCREATABLE("A wallet") };
struct SendDraftControllerForeign { Q_GADGET QML_FOREIGN(SendDraftController) QML_NAMED_ELEMENT(SendDraftController) };
struct PaymentRequestViewControllerForeign { Q_GADGET QML_FOREIGN(PaymentRequestViewController) QML_NAMED_ELEMENT(PaymentRequestViewController) };
struct PaymentRequestDeleteControllerForeign { Q_GADGET QML_FOREIGN(PaymentRequestDeleteController) QML_NAMED_ELEMENT(PaymentRequestDeleteController) };
struct PsbtOperationForeign { Q_GADGET QML_FOREIGN(PsbtOperation) QML_NAMED_ELEMENT(PsbtOperation) QML_UNCREATABLE("Started by a wallet") };
struct SendOperationForeign { Q_GADGET QML_FOREIGN(SendOperation) QML_NAMED_ELEMENT(SendOperation) QML_UNCREATABLE("Started by a wallet") };
struct TransactionReviewInterfaceForeign { Q_GADGET QML_FOREIGN(TransactionReviewInterface) QML_NAMED_ELEMENT(TransactionReviewInterface) QML_UNCREATABLE("A wallet") };
struct TransactionReviewControllerForeign { Q_GADGET QML_FOREIGN(TransactionReviewController) QML_NAMED_ELEMENT(TransactionReviewController) };

struct ActivityFilterProxyModelForeign {
    Q_GADGET
    QML_FOREIGN(ActivityFilterProxyModel)
    QML_NAMED_ELEMENT(ActivityFilterProxyModel)
};

struct TransactionActivityModelForeign {
    Q_GADGET
    QML_FOREIGN(TransactionActivityModel)
    QML_NAMED_ELEMENT(TransactionActivityModel)
    QML_UNCREATABLE("Owned by the application")
};

struct ActivityDetailModelForeign {
    Q_GADGET
    QML_FOREIGN(ActivityDetailModel)
    QML_NAMED_ELEMENT(ActivityDetailModel)
    QML_UNCREATABLE("Owned by an Activity view")
};

struct ActivityDetailControllerForeign {
    Q_GADGET
    QML_FOREIGN(ActivityDetailController)
    QML_NAMED_ELEMENT(ActivityDetailController)
};

struct AddressListModelForeign {
    Q_GADGET
    QML_FOREIGN(AddressListModel)
    QML_NAMED_ELEMENT(AddressListModel)
    QML_UNCREATABLE("Owned by the application")
};

struct TransactionForeign {
    Q_GADGET
    QML_FOREIGN(Transaction)
    QML_NAMED_ELEMENT(Transaction)
    QML_UNCREATABLE("Owned by the application")
};

struct FeeSelectionModelForeign {
    Q_GADGET
    QML_FOREIGN(FeeSelectionModel)
    QML_NAMED_ELEMENT(FeeSelectionModel)
    QML_UNCREATABLE("Owned by the Send draft")
};
struct FeeRateEntryForeign {
    Q_GADGET
    QML_FOREIGN(FeeRateEntry)
    QML_NAMED_ELEMENT(FeeRateEntry)
    QML_UNCREATABLE("Owned by fee selection")
};

struct SendRecipientForeign {
    Q_GADGET
    QML_FOREIGN(SendRecipient)
    QML_NAMED_ELEMENT(SendRecipient)
    QML_UNCREATABLE("Owned by the application")
};

struct BumpTransactionModelForeign {
    Q_GADGET
    QML_FOREIGN(BumpTransactionModel)
    QML_NAMED_ELEMENT(BumpTransactionModel)
    QML_UNCREATABLE("Owned by the application")
};

struct WalletSecurityInterfaceForeign {
    Q_GADGET
    QML_FOREIGN(WalletSecurityInterface)
    QML_NAMED_ELEMENT(WalletSecurityInterface)
    QML_UNCREATABLE("A wallet")
};

struct SecurityOperationForeign {
    Q_GADGET
    QML_FOREIGN(SecurityOperation)
    QML_NAMED_ELEMENT(SecurityOperation)
    QML_UNCREATABLE("Started by a wallet")
};

struct WalletPasswordControllerForeign {
    Q_GADGET
    QML_FOREIGN(WalletPasswordController)
    QML_NAMED_ELEMENT(WalletPasswordController)
};

struct WalletAvailabilityInterfaceForeign {
    Q_GADGET
    QML_FOREIGN(WalletAvailabilityInterface)
    QML_NAMED_ELEMENT(WalletAvailabilityInterface)
    QML_UNCREATABLE("A wallet")
};

struct WalletPageControllerForeign {
    Q_GADGET
    QML_FOREIGN(WalletPageController)
    QML_NAMED_ELEMENT(WalletPageController)
    QML_UNCREATABLE("Base of a wallet page's controller")
};

struct WalletBackupInterfaceForeign {
    Q_GADGET
    QML_FOREIGN(WalletBackupInterface)
    QML_NAMED_ELEMENT(WalletBackupInterface)
    QML_UNCREATABLE("A wallet")
};

struct WalletBackupControllerForeign {
    Q_GADGET
    QML_FOREIGN(WalletBackupController)
    QML_NAMED_ELEMENT(WalletBackupController)
};

struct FeeBumpOperationForeign {
    Q_GADGET
    QML_FOREIGN(FeeBumpOperation)
    QML_NAMED_ELEMENT(FeeBumpOperation)
    QML_UNCREATABLE("Opened by a FeeBumpController")
};

struct FeeBumpInterfaceForeign {
    Q_GADGET
    QML_FOREIGN(FeeBumpInterface)
    QML_NAMED_ELEMENT(FeeBumpInterface)
    QML_UNCREATABLE("A wallet")
};

struct FeeBumpControllerForeign {
    Q_GADGET
    QML_FOREIGN(FeeBumpController)
    QML_NAMED_ELEMENT(FeeBumpController)
};

struct WalletSecurityModelForeign {
    Q_GADGET
    QML_FOREIGN(WalletSecurityModel)
    QML_NAMED_ELEMENT(WalletSecurityModel)
    QML_UNCREATABLE("Owned by a wallet")
};

struct WalletSecurityOperationForeign {
    Q_GADGET
    QML_FOREIGN(WalletSecurityOperation)
    QML_NAMED_ELEMENT(WalletSecurityOperation)
    QML_UNCREATABLE("Owned by a security command")
};

struct WalletModelForeign {
    Q_GADGET
    QML_FOREIGN(WalletModel)
    QML_NAMED_ELEMENT(WalletModel)
    QML_UNCREATABLE("Owned by the application")
};

struct WalletClosePromptForeign {
    Q_GADGET
    QML_FOREIGN(WalletClosePrompt)
    QML_NAMED_ELEMENT(WalletClosePrompt)
    QML_UNCREATABLE("Owned by a wallet")
};

struct TransactionReviewModelForeign {
    Q_GADGET
    QML_FOREIGN(TransactionReviewModel)
    QML_NAMED_ELEMENT(TransactionReviewModel)
    QML_UNCREATABLE("Owned by the application")
};

struct WalletListModelForeign {
    Q_GADGET
    QML_FOREIGN(WalletListModel)
    QML_NAMED_ELEMENT(WalletListModel)
    QML_UNCREATABLE("Owned by the application")
};

struct WalletSelectionModelForeign {
    Q_GADGET
    QML_FOREIGN(WalletSelectionModel)
    QML_NAMED_ELEMENT(WalletSelectionModel)
    QML_UNCREATABLE("Owned by a window")
};

struct WalletCreationControllerForeign {
    Q_GADGET
    QML_FOREIGN(WalletCreationController)
    QML_NAMED_ELEMENT(WalletCreationController)
    QML_UNCREATABLE("Owned by the wallet controller")
};

struct WalletNamesControllerForeign {
    Q_GADGET
    QML_FOREIGN(WalletNamesController)
    QML_NAMED_ELEMENT(WalletNamesController)
    QML_UNCREATABLE("Owned by the wallet controller")
};

struct CoinsListModelForeign {
    Q_GADGET
    QML_FOREIGN(CoinsListModel)
    QML_NAMED_ELEMENT(CoinsListModel)
    QML_UNCREATABLE("Owned by a wallet")
};

struct ReceiveRequestHistoryModelForeign {
    Q_GADGET
    QML_FOREIGN(ReceiveRequestHistoryModel)
    QML_ANONYMOUS
};

struct ReceiveRequestOperationForeign {
    Q_GADGET
    QML_FOREIGN(ReceiveRequestOperation)
    QML_NAMED_ELEMENT(ReceiveRequestOperation)
    QML_UNCREATABLE("Owned by a receive request command")
};

struct SendRecipientsListModelForeign {
    Q_GADGET
    QML_FOREIGN(SendRecipientsListModel)
    QML_NAMED_ELEMENT(SendRecipientsListModel)
    QML_UNCREATABLE("Owned by a wallet")
};

struct SignVerifyMessageModelForeign {
    Q_GADGET
    QML_FOREIGN(SignVerifyMessageModel)
    QML_NAMED_ELEMENT(SignVerifyMessageModel)
    QML_UNCREATABLE("Owned by a wallet")
};

struct PsbtQmlModelForeign {
    Q_GADGET
    QML_FOREIGN(PsbtQmlModel)
    QML_ANONYMOUS
};

namespace NodeLifecycleForeign {
    Q_NAMESPACE
    QML_FOREIGN_NAMESPACE(nodelifecycle)
    QML_NAMED_ELEMENT(NodeLifecycle)
}
struct NetworkModelForeign {
    Q_GADGET
    QML_FOREIGN(NetworkModel)
    QML_NAMED_ELEMENT(NetworkModel)
    QML_UNCREATABLE("Owned by node")
};
struct RuntimePromptModelForeign {
    Q_GADGET
    QML_FOREIGN(RuntimePromptModel)
    QML_NAMED_ELEMENT(RuntimePromptModel)
    QML_UNCREATABLE("Owned by original node prompt")
};

struct NodeModelForeign {
    Q_GADGET
    QML_FOREIGN(NodeModel)
    QML_NAMED_ELEMENT(NodeModel)
    QML_UNCREATABLE("Provided by ApplicationModels")
};

struct ChainModelForeign {
    Q_GADGET
    QML_FOREIGN(ChainModel)
    QML_ANONYMOUS
};

struct BlockClockModelForeign {
    Q_GADGET
    QML_FOREIGN(BlockClockModel)
    QML_ANONYMOUS
};

struct NetworkTrafficTowerForeign {
    Q_GADGET
    QML_FOREIGN(NetworkTrafficTower)
    QML_ANONYMOUS
};

struct NetworkStatusModelForeign {
    Q_GADGET
    QML_FOREIGN(NetworkStatusModel)
    QML_ANONYMOUS
};

struct BanListModelForeign {
    Q_GADGET
    QML_FOREIGN(BanListModel)
    QML_ANONYMOUS
};

struct PeerListModelForeign {
    Q_GADGET
    QML_FOREIGN(PeerListModel)
    QML_ANONYMOUS
};

struct PeerListProxyModelForeign {
    Q_GADGET
    QML_FOREIGN(PeerListProxyModel)
    QML_ANONYMOUS
};

struct SettingsModelForeign {
    Q_GADGET
    QML_FOREIGN(SettingsModel)
    QML_ANONYMOUS
};

struct SettingsSaveResultForeign {
    Q_GADGET
    QML_FOREIGN(SettingsSaveResult)
    QML_NAMED_ELEMENT(SettingsSaveResult)
    QML_UNCREATABLE("Retained settings outcome")
};
struct SettingsEditorFactoryInterfaceForeign {
    Q_GADGET
    QML_FOREIGN(SettingsEditorFactoryInterface)
    QML_NAMED_ELEMENT(SettingsEditorFactoryInterface)
    QML_UNCREATABLE("The options")
};

struct SettingsNavigationControllerForeign {
    Q_GADGET
    QML_FOREIGN(SettingsNavigationController)
    QML_NAMED_ELEMENT(SettingsNavigationController)
};

struct SettingsEditorModelForeign {
    Q_GADGET
    QML_FOREIGN(SettingsEditorModel)
    QML_NAMED_ELEMENT(SettingsEditorModel)
    QML_UNCREATABLE("Owned by the settings form")
};
struct SettingsEntryModelForeign {
    Q_GADGET
    QML_FOREIGN(SettingsEntryModel)
    QML_NAMED_ELEMENT(SettingsEntryModel)
    QML_UNCREATABLE("Owned by a settings editor")
};
struct CoreSettingsModelForeign {
    Q_GADGET
    QML_FOREIGN(CoreSettingsModel)
    QML_NAMED_ELEMENT(CoreSettingsModel)
    QML_UNCREATABLE("Owned by settings")
};
struct CoreProxyDraftForeign {
    Q_GADGET
    QML_FOREIGN(CoreProxyDraft)
    QML_NAMED_ELEMENT(CoreProxyDraft)
    QML_UNCREATABLE("Owned by a settings form")
};

struct SettingsTransactionLinksForeign {
    Q_GADGET
    QML_FOREIGN(SettingsTransactionLinks)
    QML_NAMED_ELEMENT(SettingsTransactionLinks)
    QML_UNCREATABLE("Owned by options")
};

struct FlowDetailsModelForeign {
    Q_GADGET
    QML_FOREIGN(FlowDetailsModel)
    QML_NAMED_ELEMENT(FlowDetailsModel)
    QML_UNCREATABLE("Owned by a transaction review")
};

struct WalletControllerForeign {
    Q_GADGET
    QML_FOREIGN(WalletController)
    QML_ANONYMOUS
};

struct DesktopWindowBehaviorModelForeign {
    Q_GADGET
    QML_FOREIGN(DesktopWindowBehaviorModel)
    QML_ANONYMOUS
};

struct DesktopTrayIconControllerForeign {
    Q_GADGET
    QML_FOREIGN(DesktopTrayIconController)
    QML_ANONYMOUS
};

struct OnboardingOptionsModelForeign {
    Q_GADGET
    QML_FOREIGN(OnboardingOptionsModel)
    QML_ANONYMOUS
};


#ifdef ENABLE_WALLET
struct PaymentImportOperationForeign {
    Q_GADGET
    QML_FOREIGN(PaymentImportOperation)
    QML_NAMED_ELEMENT(PaymentImportOperation)
    QML_UNCREATABLE("Owned by an import request")
};

struct WalletSendImportForeign { Q_GADGET QML_FOREIGN(WalletSendImport) QML_NAMED_ELEMENT(WalletSendImport) };

#endif
#endif // BITCOIN_CMAKE_QMLTYPES_H
