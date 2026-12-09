// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
import QtQuick 2.15
import org.bitcoincore.qt 1.0
import "../controls"

AlertPopup {
    id: root
    objectName: "receiveEditorClosePrompt"
    property PaymentRequestEditorModel editor: null
    readonly property bool deleting: editor !== null && editor.mutationKind === PaymentRequestEditorModel.Delete
    shown: editor !== null && editor.closePrompt !== null
    title: deleting ? qsTr("Delete this saved request?") : qsTr("Save this request before closing?")
    message: deleting
        ? qsTr("This removes the payment request from your history. The address remains in your wallet.")
        : qsTr("You have unsaved edits to this payment request.")
    tone: deleting ? AlertPopup.Warning : AlertPopup.Default
    escapeAction: keepAction
    actionList: deleting ? [keepAction, confirmAction] : [keepAction, discardAction, confirmAction]
    onCloseRequested: root.answer(TextEditClosePrompt.KeepEditing)
    function answer(choice) {
        if (root.editor && root.editor.closePrompt) root.editor.closePrompt.answer(choice)
    }
    AlertAction {
        id: keepAction
        text: root.deleting ? qsTr("Cancel") : qsTr("Keep editing")
        role: AlertAction.Cancel
        buttonObjectName: root.visible ? "receiveKeepEditingButton" : ""
    }
    AlertAction {
        id: discardAction
        text: qsTr("Discard")
        role: AlertAction.Neutral
        buttonObjectName: root.visible ? "receiveDiscardCloseButton" : ""
        closesPopup: false
        onTriggered: root.answer(TextEditClosePrompt.Discard)
    }
    AlertAction {
        id: confirmAction
        text: root.deleting ? qsTr("Delete") : qsTr("Save")
        role: root.deleting ? AlertAction.Destructive : AlertAction.Normal
        enabled: root.editor !== null && root.editor.canSave
        buttonObjectName: root.visible ? "receiveSaveCloseButton" : ""
        closesPopup: false
        onTriggered: root.answer(TextEditClosePrompt.Save)
    }
}
