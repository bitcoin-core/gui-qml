// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.bitcoincore.qt 1.0
import "../controls"

Pane {
    id: root
    property WalletReceiveModel receive: null
    property PaymentRequestEditorModel editor: null
    readonly property PaymentRequestEditorModel deleteEditor: deletion.deletion
    PaymentRequestDeleteController {
        id: deletion
        objectName: "savedRequestDeleteController"
        receive: root.receive
        onDeleted: function(id) { if (root.editor && id === root.editor.requestId) root.deleted(id) }
    }
    // A question belongs to the request it was asked about.
    onEditorChanged: deletion.reset()
    property bool viewActive: true
    property bool closable: true
    property bool modalView: closable
    readonly property RequestSharingModel sharing: receive && editor && editor.requestId.length > 0 ? receive.sharing(editor, root) : null
    readonly property bool isSavedRequest: editor !== null && editor.requestId.length > 0
    readonly property bool paymentReceived: isSavedRequest && editor.payments.fresh && editor.payments.paymentState === RequestPaymentModel.Received
    signal closeRequested()
    signal requestAgain(string id)
    signal deleted(string id)
    BitcoinAmount {
        id: receivedAmount
        satoshi: root.editor ? root.editor.payments.receivedAmountSatoshi : 0
        unit: ApplicationModels.optionsModel.displayUnit
    }
    padding: modalView ? 24 : 0
    implicitWidth: 560
    implicitHeight: Math.max(1, contentItem.implicitHeight + topPadding + bottomPadding)
    background: Rectangle {
        visible: root.modalView
        radius: Theme.radius.sheet
        color: Theme.color.surface1
        border.width: 1
        border.color: Theme.color.surfaceDivider
        SurfaceGradientBorder {
            anchors.fill: parent
            surfaceColor: parent.color
            cornerRadius: parent.radius
        }
    }
    contentItem: Column {
        id: cardColumn
        spacing: Theme.space.l
        RowLayout {
            visible: root.modalView || root.isSavedRequest || root.closable
            width: cardColumn.width
            spacing: 10
            CoreText {
                objectName: "requestPaymentTitle"
                Layout.fillWidth: true
                text: qsTr("Payment request")
                textStyle: Theme.text.subtitle
                horizontalAlignment: Text.AlignLeft
                wrap: true
            }
            OverflowMenuButton {
                id: moreButton
                objectName: "paymentRequestMoreButton"
                visible: root.isSavedRequest
                circular: true
                size: 30
                iconColor: Theme.color.neutral7
                activeIconColor: Theme.color.neutral8
                surfaceLevel: 1
                checked: moreMenu.opened
                onClicked: moreMenu.opened ? moreMenu.close() : moreMenu.open()
                PaymentRequestActionsMenu {
                    id: moreMenu
                    objectName: "paymentRequestMoreMenu"
                    x: moreButton.width - width
                    y: moreButton.height + 6
                    modal: true
                    dim: false
                    showsQrActions: root.sharing !== null
                    copyQrEnabled: root.sharing !== null && root.sharing.canCopyQr
                    saveQrEnabled: root.sharing !== null && root.sharing.canExportQr && !(root.sharing.qrExport !== null && root.sharing.qrExport.busy)
                    showsRequestAgain: true
                    requestAgainEnabled: root.editor !== null
                    deleteEnabled: root.receive !== null && root.editor !== null && !root.editor.busy && root.deleteEditor === null
                    copyQrObjectName: "savedRequestCopyQrButton"
                    saveQrObjectName: "savedRequestExportQrButton"
                    requestAgainObjectName: "savedRequestAgainButton"
                    deleteObjectName: "savedRequestDeleteButton"
                    onCopyQrRequested: if (root.sharing) root.sharing.copyQr()
                    onSaveQrRequested: if (root.sharing) root.sharing.beginQrExport()
                    onRequestAgainRequested: if (root.editor) root.requestAgain(root.editor.requestId)
                    onDeleteRequested: if (root.editor) deletion.request(root.editor.requestId)
                }
            }
            CloseButton {
                objectName: "savedRequestCloseButton"
                visible: root.closable
                enabled: root.editor !== null
                size: 30
                onClicked: root.editor.requestClose()
            }
        }
        ColumnLayout {
            visible: root.isSavedRequest
            width: cardColumn.width
            spacing: Theme.space.xs
            CoreText {
                objectName: "savedRequestPaymentStatus"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                textStyle: Theme.text.subheading
                color: root.paymentReceived ? Theme.color.txIncoming
                    : root.editor && root.editor.payments.errorText.length > 0 ? Theme.color.dangerText
                    : Theme.color.neutral7
                text: !root.editor ? "" : !root.editor.payments.fresh
                    ? root.editor.payments.phase === ReceivedPaymentsModel.Closed ? qsTr("Wallet closed")
                        : root.editor.payments.errorText.length > 0 ? root.editor.payments.errorText : qsTr("Checking payments…")
                    : root.editor.payments.paymentState === RequestPaymentModel.Received ? qsTr("Payment received") : qsTr("Awaiting payment")
            }
            CoreText {
                objectName: "savedRequestReceivedAmount"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                textStyle: Theme.text.amountDescription
                color: Theme.color.txIncoming
                visible: root.paymentReceived
                text: qsTr("%1 received").arg(receivedAmount.displayWithUnit)
            }
            CoreText {
                objectName: "savedRequestHistoricalUseNotice"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                textStyle: Theme.text.caption
                color: Theme.color.neutral7
                visible: root.editor !== null && root.editor.payments.fresh && root.editor.payments.historicallyUsed && root.editor.payments.paymentState === RequestPaymentModel.Awaiting
                text: qsTr("No payment is currently credited. This address remains used; request again to share a fresh address.")
            }
            NeutralButton {
                objectName: "savedRequestRetryPaymentsButton"
                Layout.alignment: Qt.AlignLeft
                text: qsTr("Check payments again")
                visible: root.editor !== null && root.editor.payments.errorText.length > 0
                onClicked: root.editor.payments.retry()
            }
        }
        Column {
            id: sharingHost
            width: cardColumn.width
            visible: sharingRepeater.count > 0
            Repeater {
                id: sharingRepeater
                model: root.sharing ? [root.sharing] : []
                delegate: SavedRequestSharing {
                    required property RequestSharingModel modelData
                    width: sharingHost.width
                    sharing: modelData
                    interested: root.viewActive && root.visible
                    surfaceLevel: root.modalView ? 1 : 0
                }
            }
        }
        CoreText {
            objectName: "paymentRequestCreatedDate"
            width: cardColumn.width
            visible: root.isSavedRequest && !isNaN(root.editor.created.getTime())
            text: visible ? qsTr("Created %1").arg(root.editor.created.toLocaleString(Qt.locale(), Locale.ShortFormat)) : ""
            textStyle: Theme.text.caption
            color: Theme.color.neutral7
            horizontalAlignment: Text.AlignHCenter
            wrap: true
        }
        // A different editor identity destroys the old native text/undo
        // context. Amount canonical state remains in that editor's model.
        // Keep repeated editors in Column positioners, not ColumnLayout:
        // a Repeater inside a Quick Layout crashes on Qt 6.4 (QTBUG-111792).
        Column {
            id: editorHost
            width: cardColumn.width
            visible: editorRepeater.count > 0
            Repeater {
                id: editorRepeater
                model: root.editor ? [root.editor] : []
                delegate: ReceiveEditorFields {
                    required property PaymentRequestEditorModel modelData
                    width: editorHost.width
                    editor: modelData
                    surfaceLevel: root.modalView ? 1 : 0
                }
            }
        }
        ReceiveEditorClosePrompt { editor: root.deleteEditor }
        CoreText {
            width: cardColumn.width
            horizontalAlignment: Text.AlignLeft
            textStyle: Theme.text.caption
            text: deletion.error
            visible: text.length > 0
            color: Theme.color.dangerText
        }
    }
    Connections {
        target: root.editor
        function onClosed(editorId) { if (root.editor && editorId === root.editor.editorId) root.closeRequested() }
    }
}
