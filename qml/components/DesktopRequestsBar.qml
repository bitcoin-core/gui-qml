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
    objectName: "desktopRequestsBar"
    property DesktopRequestModel desktopRequests: null
    property bool continuationAvailable: false
    signal continueRequested()
    visible: desktopRequests !== null && (desktopRequests.pendingCount > 0 || desktopRequests.hasPendingRequest || desktopRequests.error.length > 0)
    padding: Theme.space.l
    background: Rectangle {
        color: Theme.color.surface1
        Separator {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            color: Theme.color.surfaceDivider
        }
    }
    contentItem: ColumnLayout {
        spacing: Theme.space.m
        CoreText {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            textStyle: Theme.text.description
            horizontalAlignment: Text.AlignLeft
            text: root.desktopRequests && root.desktopRequests.hasPendingRequest
                ? root.desktopRequests.pendingRequestText
                : qsTr("Desktop requests waiting: %1").arg(root.desktopRequests ? root.desktopRequests.pendingCount : 0)
            wrapMode: Text.WordWrap
        }
        CoreText {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            textStyle: Theme.text.caption
            color: Theme.color.dangerText
            horizontalAlignment: Text.AlignLeft
            visible: text.length > 0
            text: root.desktopRequests ? root.desktopRequests.error : ""
            wrapMode: Text.WordWrap
        }
        RowLayout {
            spacing: Theme.space.s
            NeutralButton {
                objectName: "desktopRequestInspect"
                text: qsTr("Inspect")
                visible: root.desktopRequests !== null && !root.desktopRequests.hasPendingRequest
                enabled: root.desktopRequests !== null && root.desktopRequests.canInspect
                onClicked: root.desktopRequests.inspectNext()
            }
            PrimaryButton {
                objectName: "desktopRequestContinue"
                text: qsTr("Use in selected wallet")
                visible: root.desktopRequests !== null && root.desktopRequests.hasPendingRequest
                enabled: root.continuationAvailable && root.desktopRequests !== null && root.desktopRequests.canContinue
                onClicked: root.continueRequested()
            }
            NeutralButton {
                objectName: "desktopRequestCloseInspection"
                buttonSize: NeutralButton.Large
                text: qsTr("Close inspection")
                visible: root.desktopRequests !== null && root.desktopRequests.hasPendingRequest
                onClicked: root.desktopRequests.closePendingRequest()
            }
            NeutralButton {
                objectName: "desktopRequestDismiss"
                buttonSize: root.desktopRequests !== null && root.desktopRequests.hasPendingRequest ? NeutralButton.Large : NeutralButton.Medium
                text: root.desktopRequests && root.desktopRequests.pendingCount > 0 ? qsTr("Dismiss queued request") : qsTr("Dismiss message")
                enabled: root.desktopRequests !== null && root.desktopRequests.canDismiss
                onClicked: root.desktopRequests.dismiss()
            }
            NeutralButton {
                objectName: "desktopRequestRecheck"
                buttonSize: root.desktopRequests !== null && root.desktopRequests.hasPendingRequest ? NeutralButton.Large : NeutralButton.Medium
                text: qsTr("Check status")
                visible: root.desktopRequests !== null && root.desktopRequests.canRecheck
                onClicked: root.desktopRequests.recheck()
            }
        }
    }
}
