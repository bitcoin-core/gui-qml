// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.bitcoincore.qt 1.0

import "../../controls"
import "../../components"

Page {
    id: root
    objectName: "sendTransactionReviewPage"
    background: Rectangle { color: Theme.color.background }
    title: qsTr("Review transaction")

    property WalletQmlModel wallet: null
    readonly property WalletQmlModelTransaction transaction: wallet ? wallet.currentTransaction : null
    readonly property bool importedPsbt: wallet && wallet.currentTransactionIsImportedPsbt === true
    readonly property bool canSend: wallet && wallet.currentTransactionCanSend && wallet.keySchemeKind !== WalletQmlModel.WatchOnly
    readonly property bool canBroadcast: wallet && wallet.currentTransactionCanBroadcast
    readonly property bool showBroadcast: importedPsbt && canBroadcast
    readonly property bool showSend: !showBroadcast && canSend
    readonly property string reviewMessage: wallet ? wallet.currentTransactionReviewMessage : ""
    readonly property bool showWarning: reviewMessage.length > 0
        || (wallet && wallet.keySchemeKind === WalletQmlModel.WatchOnly && !canBroadcast)
    readonly property real sidePadding: SizeClass.isCompact(width) ? Theme.space.pageCompact : Theme.space.pageRegular
    readonly property real reviewContentWidth: Math.max(0, Math.min(1100, width - sidePadding * 2))
    property bool sending: false
    property string saveStatus: ""
    property bool saveError: false

    onVisibleChanged: {
        if (!visible) {
            sweepAlert.close()
            externalSignerActions.reset()
            sending = false
            saveStatus = ""
            saveError = false
        }
    }

    signal back()
    signal transactionSent(string txid)

    // The review is a full-window sheet: Escape goes back like its close button.
    Keys.onEscapePressed: function(event) {
        if (!root.sending) root.back()
        event.accepted = true
    }

    function focusInitialControl() {
        reviewHeader.closeButton.forceActiveFocus(Qt.TabFocusReason)
    }

    Component {
        id: readyStatus
        StatusPill {
            objectName: "sendTransactionReviewReadyPill"
            text: root.showBroadcast ? qsTr("Ready to broadcast") : qsTr("Ready to send")
            accentColor: Theme.color.accent
        }
    }

    onWalletChanged: sweepAlert.close()
    onTransactionChanged: sweepAlert.close()

    function requestSend() {
        if (sending || !wallet) return
        if (wallet.currentTransactionSweepsWallet) {
            sweepAlert.reviewedTransaction = wallet.currentTransaction
            sweepAlert.open()
        } else {
            commitSend()
        }
    }

    property bool pendingSend: false
    property bool pendingSendPassphrase: false
    property bool pendingBroadcast: false

    function commitSend() {
        if (sending || !wallet) return
        pendingSend = true
        pendingSendPassphrase = false
        wallet.sendTransaction()
    }

    // The send confirmations authorize the transaction that was shown when
    // they opened. A new review or PSBT import replaces the transaction
    // object, which closes them and makes a pending submit stale; signing
    // updates the same object.
    function isCurrentTransaction(reviewed) {
        return wallet !== null && reviewed !== null && reviewed === wallet.currentTransaction
    }

    Connections {
        target: root.wallet
        function onCurrentTransactionChanged() {
            if (!root.isCurrentTransaction(sweepAlert.reviewedTransaction)) sweepAlert.close()
            if (!root.isCurrentTransaction(sendPassphrasePopup.reviewedTransaction)) sendPassphrasePopup.close()
        }
        function onSendTransactionFinished(success, txid, needsUnlock, error) {
            if (!root.pendingSend) return
            const fromPassphrase = root.pendingSendPassphrase
            root.pendingSend = false
            root.pendingSendPassphrase = false
            if (fromPassphrase) {
                sendPassphrasePopup.busy = false
                if (success) {
                    sendPassphrasePopup.close()
                    root.sending = true
                    root.transactionSent(txid.length > 0 ? txid : (root.transaction ? root.transaction.txid : ""))
                } else {
                    sendPassphrasePopup.errorText = error
                }
                return
            }
            if (success) {
                root.sending = true
                root.transactionSent(txid.length > 0 ? txid : (root.transaction ? root.transaction.txid : ""))
            } else if (needsUnlock) {
                sendPassphrasePopup.reviewedTransaction = root.wallet.currentTransaction
                sendPassphrasePopup.errorText = ""
                sendPassphrasePopup.open()
            }
        }
        function onBroadcastTransactionFinished(success, txid, error) {
            if (!root.pendingBroadcast) return
            root.pendingBroadcast = false
            if (success) {
                root.sending = true
                root.transactionSent(txid.length > 0 ? txid : (root.transaction ? root.transaction.txid : ""))
            }
        }
        function onPsbtSaveFinished(error) {
            root.saveStatus = error.length ? error : qsTr("Saved.")
            root.saveError = error.length > 0
        }
    }

    function commitBroadcast() {
        if (sending || !wallet) return
        pendingBroadcast = true
        wallet.broadcastCurrentTransaction()
    }

    function defaultSavePsbtFileUrl() {
        return "file://" + walletController.homePath() + "/transaction-"
            + Qt.formatDateTime(new Date(), "yyyy-MM-dd-HHmm") + ".psbt"
    }

    function savePsbt(path) {
        if (!wallet || !String(path).length) return
        wallet.saveCurrentTransactionAsPsbt(String(path))
    }

    function startSavePsbt() {
        saveStatus = ""
        saveError = false
        if (savePsbtAutomationPath.text.length) {
            const path = savePsbtAutomationPath.text
            savePsbtAutomationPath.text = ""
            savePsbt(path)
        } else {
            savePsbtDialog.currentFile = defaultSavePsbtFileUrl()
            savePsbtDialog.targetWallet = wallet
            savePsbtDialog.open()
        }
    }

    header: NavigationBar2 {
        id: reviewHeader
        implicitWidth: 0
        leftPadding: (root.width - root.reviewContentWidth) / 2
        rightPadding: leftPadding
        topPadding: 16
        bottomPadding: 12
        title: root.title
        titleObjectName: "sendTransactionReviewTitle"
        showCloseButton: true
        closeButtonObjectName: "sendTransactionReviewCloseButton"
        closeButtonSize: CloseButton.Large
        onCloseClicked: root.back()
    }

    AppFileDialog {
        id: savePsbtDialog
        objectName: "sendTransactionReviewSaveDialog"
        title: qsTr("Save transaction as PSBT")
        fileMode: AppFileDialog.SaveFile
        currentFolder: "file://" + walletController.homePath()
        defaultSuffix: "psbt"
        nameFilters: [qsTr("Partially Signed Bitcoin Transactions (*.psbt)"), qsTr("All files (*)")]
        property var targetWallet: null
        onAccepted: {
            const target = targetWallet
            targetWallet = null
            if (target && target === root.wallet) root.savePsbt(selectedFile.toString())
        }
        onRejected: targetWallet = null
    }

    Item {
        id: savePsbtAutomationPath
        objectName: "sendTransactionReviewSavePsbtPathField"
        property string text: ""
        width: 0
        height: 0
    }

    ScrollView {
        id: scroll
        anchors.fill: parent
        clip: true
        contentWidth: availableWidth
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

        ColumnLayout {
            id: content
            x: (scroll.availableWidth - width) / 2
            width: root.reviewContentWidth
            spacing: 24

            Item { Layout.preferredHeight: 8 }

            TransactionSummary {
                objectName: "sendTransactionReviewSummary"
                Layout.fillWidth: true
                amount: root.transaction ? root.transaction.total : ""
                statusComponent: root.showSend || root.showBroadcast ? readyStatus : null
                iconComponent: ActivityIcon {
                    objectName: "sendTransactionReviewIcon"
                    activityType: TransactionActivityModel.Send
                    incoming: false
                    pending: true
                    iconSize: 48
                }
            }

            InfoBanner {
                objectName: "sendTransactionReviewWarning"
                visible: root.showWarning
                Layout.fillWidth: true
                message: root.reviewMessage.length ? root.reviewMessage
                    : qsTr("This wallet does not have the keys to sign this transaction.")
            }

            FormSection {
                objectName: "sendTransactionReviewRecipients"
                Layout.fillWidth: true
                title: qsTr("Recipients")
                Column {
                    id: recipientColumn
                    Layout.fillWidth: true
                    spacing: 0

                    Repeater {
                        model: root.transaction ? root.transaction.reviewedRecipients : []
                        delegate: FormRow {
                            required property int index
                            required property var modelData
                            objectName: "sendTransactionReviewRecipient" + index
                            width: recipientColumn.width
                            showDivider: index < (root.transaction ? root.transaction.reviewedRecipients.length - 1 : 0)
                            minimumRowHeight: 72
                            title: modelData.label
                            description: modelData.formattedAddress
                            titleTextStyle: Theme.text.subheading
                            descriptionTextStyle: Theme.text.monoCaption
                            descriptionColor: Theme.color.neutral9
                            showLeadingItem: modelData.hasPaymentRequest
                            leadingItem: ActivityRequestBadge {
                                objectName: "sendTransactionReviewRecipient" + index + "RequestBadge"
                                inactive: true
                                surfaceColor: Theme.color.surface1
                                statusText: qsTr("Payment request recipient")
                            }
                            trailingItem: BitcoinAmountDisplayLabel {
                                objectName: "sendTransactionReviewRecipient" + index + "Amount"
                                text: modelData.amount
                                animateUnitChanges: false
                                textStyle: Theme.text.amountDescription
                                color: Theme.color.neutral9
                            }
                        }
                    }
                }
            }

            FormSection {
                objectName: "sendTransactionReviewNetworkFee"
                visible: root.wallet && !root.importedPsbt
                Layout.fillWidth: true
                title: qsTr("Network fee")
                ValueRow {
                    objectName: "sendTransactionReviewTargetBlocks"
                    Layout.fillWidth: true
                    title: qsTr("Targeting blocks")
                    value: root.transaction ? (root.transaction.reviewTargetBlocks >= 50
                        ? qsTr("50+ blocks") : qsTr("%1 blocks").arg(root.transaction.reviewTargetBlocks)) : ""
                }
                ValueRow {
                    objectName: "sendTransactionReviewFeeRate"
                    Layout.fillWidth: true
                    title: qsTr("Fee rate")
                    value: root.transaction && root.transaction.reviewFeeRate.length > 0
                        ? qsTr("%1 sat/vB").arg(root.transaction.reviewFeeRate) : "—"
                    valueTextStyle: Theme.text.monoDescription
                    showDivider: false
                }
            }

            FormSection {
                objectName: "sendTransactionReviewTotals"
                Layout.fillWidth: true
                ValueRow {
                    objectName: "sendTransactionReviewFee"
                    amountValue: true
                    animateUnitChanges: false
                    Layout.fillWidth: true
                    title: qsTr("Total fees")
                    value: root.transaction ? root.transaction.fee : ""
                    dividerColor: Theme.color.surfaceDivider
                }
                ValueRow {
                    objectName: "sendTransactionReviewTotal"
                    amountValue: true
                    animateUnitChanges: false
                    Layout.fillWidth: true
                    title: qsTr("Total amount")
                    value: root.transaction ? root.transaction.total : ""
                    showDivider: false
                }
            }

            TransactionFlow {
                objectName: "sendTransactionReviewFlow"
                Layout.fillWidth: true
                flow: root.wallet && root.wallet.currentTransactionFlow ? root.wallet.currentTransactionFlow : ({})
                transactionId: root.transaction ? root.transaction.txid : ""
                displayUnit: optionsModel.displayUnit
                walletName: root.wallet && root.wallet.name ? root.wallet.name : qsTr("Your wallet")
                interactive: false
            }

            Separator { Layout.fillWidth: true }

            ExternalSignerReviewActions {
                id: externalSignerActions
                statusObjectName: "sendTransactionReviewSignerStatus"
                buttonObjectName: "sendTransactionReviewSignerButton"
                visible: root.showSend && root.wallet && root.wallet.hasExternalSigner
                Layout.fillWidth: true
                wallet: root.wallet
                canSend: root.canSend
                onSendRequested: root.requestSend()
            }

            Flow {
                Layout.fillWidth: true
                spacing: 12
                NeutralButton {
                    objectName: "sendTransactionReviewSaveButton"
                    buttonSize: NeutralButton.Large
                    enabled: !!root.transaction && !root.sending
                    width: parent.width < SizeClass.stackColumnsMax || !root.showSend && !root.showBroadcast || externalSignerActions.visible
                        ? parent.width : (parent.width - 12) / 2
                    height: 46
                    text: qsTr("Save transaction")
                    onClicked: root.startSavePsbt()
                }
                PrimaryButton {
                    objectName: "sendTransactionReviewSendButton"
                    visible: (root.showSend && !externalSignerActions.visible) || root.showBroadcast
                    enabled: !root.sending
                    width: parent.width < SizeClass.stackColumnsMax ? parent.width : (parent.width - 12) / 2
                    height: 46
                    text: root.showBroadcast ? qsTr("Broadcast transaction") : qsTr("Send transaction")
                    onClicked: root.showBroadcast ? root.commitBroadcast() : root.requestSend()
                }
            }

            ToastBanner {
                shown: root.saveStatus.length > 0
                Layout.fillWidth: true
                tone: root.saveError ? ToastBanner.Error : ToastBanner.Success
                text: root.saveStatus
                dismissAfter: 3
                onDismissed: root.saveStatus = ""
            }

            ToastBanner {
                objectName: "sendTransactionErrorBanner"
                shown: text.length > 0
                Layout.fillWidth: true
                tone: ToastBanner.Error
                text: root.wallet ? root.wallet.transactionError : ""
            }

            Item { Layout.preferredHeight: 24 }
        }
    }

    AlertPopup {
        id: sweepAlert
        objectName: "sendSweepAlert"
        parent: Overlay.overlay
        confirmOnReturn: false
        property WalletQmlModelTransaction reviewedTransaction: null
        //: Final confirmation before sending a transaction that uses all available wallet funds.
        title: qsTr("Send all available funds?")
        //: Warns that a full-wallet send cannot be undone after confirmation on the network.
        //: %1 is the prepared transaction's recipient amount with its unit, excluding the fee.
        message: qsTr("This will send all available funds (%1) from this wallet. Once confirmed, the transaction cannot be undone.").arg(root.transaction ? root.transaction.amountAmount.localizedDisplayWithUnit : "—")
        AlertAction {
            //: Dismiss the full-wallet send confirmation and keep the prepared transaction open for review.
            text: qsTr("Back to review")
            role: AlertAction.Cancel
            buttonObjectName: "sendSweepCancelButton"
        }
        AlertAction {
            //: Confirm and send the prepared transaction using all available wallet funds.
            text: qsTr("Send all funds")
            buttonObjectName: "sendSweepConfirmButton"
            onTriggered: {
                if (root.isCurrentTransaction(sweepAlert.reviewedTransaction)) root.commitSend()
            }
        }
    }

    WalletPassphrasePopup {
        id: sendPassphrasePopup
        popupObjectName: "sendTransactionPassphrasePopup"
        parent: Overlay.overlay
        titleText: qsTr("Enter wallet password")
        descriptionText: qsTr("Enter your wallet password to send this transaction.")
        confirmText: qsTr("Unlock and send")
        busyConfirmText: qsTr("Unlocking…")
        property WalletQmlModelTransaction reviewedTransaction: null
        onSubmitted: (passphrase) => {
            if (!root.isCurrentTransaction(reviewedTransaction)) {
                close()
                return
            }
            busy = true
            root.pendingSend = true
            root.pendingSendPassphrase = true
            root.wallet.sendTransactionWithPassphrase(passphrase)
        }
    }
}
