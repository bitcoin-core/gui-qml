// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
import QtQuick 2.15
import QtQml 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.bitcoincore.qt 1.0
import "../controls"

ColumnLayout {
    id: root
    required property RequestSharingModel sharing
    property bool interested: true
    property int surfaceLevel: 1
    // The sharing model owns its export and cancels it while it is inactive.
    readonly property RequestImageExportOperation exportOperation: sharing ? sharing.qrExport : null
    readonly property bool exportPending: exportOperation !== null && exportOperation.busy
    spacing: Theme.space.m
    Binding { target: root.sharing; property: "active"; value: root.visible && root.interested; when: root.sharing !== null }
    onVisibleChanged: if (!visible) { saveDialog.close(); qrMenu.close() }
    onInterestedChanged: if (!interested) { saveDialog.close(); qrMenu.close() }
    Component.onDestruction: if (sharing) sharing.close()
    Rectangle {
        id: qrFrame
        objectName: "savedRequestQrFrame"
        Layout.alignment: Qt.AlignHCenter
        Layout.preferredWidth: 240
        Layout.preferredHeight: 240
        radius: 10
        color: Theme.color.qrBackground
        border.width: 1
        border.color: Theme.color.surfaceDivider
        QrImageItem {
            id: qr
            objectName: "savedRequestQrImage"
            anchors.centerIn: parent
            width: 216
            height: 216
            pixels: root.sharing ? root.sharing.image : qr.empty
        }
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.RightButton
            onClicked: function(mouse) {
                qrMenu.x = mouse.x
                qrMenu.y = mouse.y
                qrMenu.open()
            }
        }
        ContextMenu {
            id: qrMenu
            objectName: "savedRequestQrContextMenu"
            modal: true
            dim: false
            ContextMenuButton {
                text: qsTr("Copy QR code")
                enabled: root.sharing !== null && root.sharing.canCopyQr
                onTriggered: if (root.sharing) root.sharing.copyQr()
            }
            ContextMenuButton {
                text: qsTr("Save QR code…")
                enabled: root.sharing !== null && root.sharing.canExportQr && !root.exportPending
                onTriggered: if (root.sharing) root.sharing.beginQrExport()
            }
        }
    }
    CoreText {
        objectName: "savedRequestSharingError"
        Layout.fillWidth: true
        horizontalAlignment: Text.AlignLeft
        textStyle: Theme.text.caption
        wrapMode: Text.WordWrap
        text: root.exportOperation && root.exportOperation.error.length > 0 ? root.exportOperation.error
            : root.sharing && root.sharing.lastOperation && root.sharing.lastOperation.errorText.length > 0 ? root.sharing.lastOperation.errorText : root.sharing ? root.sharing.disabledReason : ""
        visible: text.length > 0
        color: Theme.color.dangerText
    }
    NeutralButton {
        objectName: "savedRequestCopyUriButton"
        Layout.fillWidth: true
        buttonSize: NeutralButton.Large
        surfaceLevel: root.surfaceLevel
        text: qsTr("Copy request")
        enabled: root.sharing !== null && root.sharing.canCopyUri
        onClicked: root.sharing.copyUri()
    }
    Instantiator {
        model: root.exportOperation ? [root.exportOperation] : []
        delegate: SaveConfirmationPopup {
            required property FileSaveOperation modelData
            objectName: "savedRequestExportConfirmation"
            // Keeps the overlay when the page leaves the window. A popup whose parent
            // goes null there loses its window while its item is still in the overlay,
            // and a hover event then crashes Qt 6.8.4 and newer.
            Binding on parent {
                when: root.Overlay.overlay !== null
                value: root.Overlay.overlay
                restoreMode: Binding.RestoreNone
            }
            operation: modelData
            active: root.visible && root.interested
            saveTitle: qsTr("Save QR image?")
            replaceTitle: qsTr("Replace QR image?")
            pathObjectName: "savedRequestExportPath"
            approveObjectName: "savedRequestApproveExportButton"
            refuseObjectName: "savedRequestCancelExportButton"
        }
    }
    AppFileDialog {
        id: saveDialog
        objectName: "savedRequestPngDialog"
        fileMode: AppFileDialog.SaveFile
        nameFilters: [qsTr("PNG images (*.png)")]
        suggestedName: "payment-request.png"
        confirmOverwrite: false
        contextObject: root.exportOperation
        enabled: root.visible && root.interested && root.sharing !== null && root.sharing.active
        onChosen: function(context, file) {
            const operation = context as RequestImageExportOperation
            if (operation) operation.choose(file)
        }
        onRejected: if (root.exportOperation) root.exportOperation.cancel()
    }
    // The export asks for its file; the native dialog is the view's.
    readonly property bool chooserRequested: visible && interested && exportOperation !== null && exportOperation.choosing
    onChooserRequestedChanged: if (chooserRequested && !saveDialog.visible && !saveDialog.open()) exportOperation.chooserFailed()
}
