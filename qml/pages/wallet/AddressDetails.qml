// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Layouts 1.15
import org.bitcoincore.qt 1.0

import "../../controls"

ColumnLayout {
    id: root
    objectName: "addressDetails"

    property string address
    property string label
    property string amount
    property bool hasAmount
    property string category
    property string scriptType
    property bool used
    property bool hasPaymentRequest: false
    property bool canEditLabel: category !== "change"
    property TextEditorModel editor: null
    property string noteErrorText: ""

    signal closeRequested
    signal createPaymentRequestRequested
    signal editLabelRequested(string address, string label)

    function resetNoteEditor() {
        if (!root.editor) {
            noteRow.text = root.label
        }
        root.noteErrorText = ""
    }

    onLabelChanged: {
        if (!root.editor && noteRow.field && !noteRow.field.activeFocus) {
            noteRow.text = root.label
        }
    }

    spacing: 0

    DialogHeader {
        Layout.fillWidth: true
        Layout.bottomMargin: Theme.space.xl
        title: qsTr("Address details")
        closeButtonObjectName: "addressDetailsCloseButton"
        onCloseRequested: root.editor ? root.editor.requestClose() : root.closeRequested()
    }

    FormSection {
        objectName: "addressDetailsSection"
        Layout.fillWidth: true
        backgroundColor: Theme.color.surface2

        ValueRow {
            objectName: "addressDetailsAddressRow"
            Layout.fillWidth: true
            title: qsTr("Address")
            minimumRowHeight: 76
            dividerColor: Theme.color.surfaceDivider

            trailingItem: AddressLabel {
                objectName: "addressDetailsAddressLabel"
                Layout.preferredWidth: Math.min(380, Math.max(200, root.width * 0.68))
                address: root.address
                surfaceLevel: 2
                textStyle: Theme.text.monoCaption
                textAlignment: Text.AlignRight
                leftPadding: 0
                rightPadding: 0
                topPadding: 2
                bottomPadding: 2
            }
        }

        ValueRow {
            objectName: "addressDetailsAmountRow"
            amountValue: true
            hidesAmount: true
            Layout.fillWidth: true
            title: qsTr("Amount")
            value: root.amount
            valueColor: root.hasAmount ? Theme.color.txIncoming : Theme.color.neutral6
            dividerColor: Theme.color.surfaceDivider
        }

        TextFieldRow {
            id: noteRow
            objectName: "addressDetailsNoteRow"
            visible: root.canEditLabel
            Layout.fillWidth: true
            //: Private address note, also used as the payment request's note to self.
            title: qsTr("Note to self")
            fieldObjectName: "addressDetailsNoteField"
            fieldWidth: Math.min(320, Math.max(180, root.width * 0.55))
            text: root.label
            textInput: root.editor ? root.editor.text : null
            //: Placeholder shown when an address has no private note yet.
            placeholderText: qsTr("Add note…")
            enabled: root.canEditLabel
            readOnly: !root.canEditLabel || (root.editor !== null && !root.editor.available)
            errorText: root.editor ? root.editor.error.message : root.noteErrorText
            dividerColor: Theme.color.surfaceDivider
            onEditingFinished: {
                if (!root.editor && text !== root.label) {
                    root.editLabelRequested(root.address, text)
                }
            }
        }

        ValueRow {
            objectName: "addressDetailsTypeRow"
            Layout.fillWidth: true
            title: qsTr("Type")
            value: root.category === "change" ? qsTr("Change") : qsTr("Receive")
            dividerColor: Theme.color.surfaceDivider
        }

        ValueRow {
            objectName: "addressDetailsAddressTypeRow"
            Layout.fillWidth: true
            title: qsTr("Address type")
            value: root.scriptType === "" ? qsTr("Unknown") : root.scriptType
            showDivider: false
        }
    }

    GridLayout {
        columns: 2
        columnSpacing: Theme.space.m
        rowSpacing: Theme.space.m
        visible: root.editor !== null && (root.editor.dirty || root.editor.conflict)
        Layout.fillWidth: true
        Layout.topMargin: Theme.space.l
        NeutralButton {
            objectName: "addressDetailsDiscardNoteButton"
            buttonSize: NeutralButton.Large
            Layout.fillWidth: true
            text: qsTr("Discard edits")
            enabled: root.editor !== null && root.editor.canDiscard
            onClicked: root.editor.discard()
        }
        NeutralButton {
            objectName: "addressDetailsUseCurrentNoteButton"
            buttonSize: NeutralButton.Large
            Layout.fillWidth: true
            text: qsTr("Use current note")
            visible: root.editor !== null && root.editor.conflict
            onClicked: root.editor.resolveConflict("text", TextEditorModel.UseCurrent)
        }
        NeutralButton {
            objectName: "addressDetailsKeepEditedNoteButton"
            buttonSize: NeutralButton.Large
            Layout.fillWidth: true
            text: qsTr("Keep my edit")
            visible: root.editor !== null && root.editor.conflict
            onClicked: root.editor.resolveConflict("text", TextEditorModel.KeepEdit)
        }
        PrimaryButton {
            objectName: "addressDetailsSaveNoteButton"
            Layout.fillWidth: true
            text: qsTr("Save note")
            enabled: root.editor !== null && root.editor.canSave
            onClicked: root.editor.save()
        }
    }

    AlertPopup {
        id: noteCloseDialog
        objectName: "addressNoteClosePrompt"
        shown: root.visible && root.editor !== null && root.editor.available && root.editor.closePrompt !== null
        title: qsTr("Save note edits?")
        message: qsTr("You have unsaved changes to this address note.")
        escapeAction: keepEditingAction
        onCloseRequested: root.answerNoteClosePrompt(TextEditClosePrompt.KeepEditing)

        AlertAction {
            id: keepEditingAction
            text: qsTr("Keep editing")
            role: AlertAction.Cancel
            enabled: root.editor !== null && !root.editor.busy
            buttonObjectName: "addressNoteKeepEditingButton"
        }
        AlertAction {
            text: qsTr("Discard")
            role: AlertAction.Neutral
            enabled: root.editor !== null && !root.editor.busy
            buttonObjectName: "addressNoteDiscardAndCloseButton"
            closesPopup: false
            onTriggered: root.answerNoteClosePrompt(TextEditClosePrompt.Discard)
        }
        AlertAction {
            text: qsTr("Save")
            enabled: root.editor !== null && root.editor.valid && !root.editor.conflict && !root.editor.busy
            buttonObjectName: "addressNoteSaveAndCloseButton"
            closesPopup: false
            onTriggered: root.answerNoteClosePrompt(TextEditClosePrompt.Save)
        }
    }
    function answerNoteClosePrompt(choice) {
        if (root.editor && root.editor.closePrompt) root.editor.closePrompt.answer(choice)
    }
    Keys.onEscapePressed: function(event) {
        if (root.editor) root.editor.requestClose()
        else root.closeRequested()
        event.accepted = true
    }

    PrimaryButton {
        objectName: "addressDetailsCreatePaymentRequestButton"
        Layout.fillWidth: true
        Layout.topMargin: 24
        text: root.hasPaymentRequest
            //: Opens the payment request already saved for this address
            ? qsTr("View payment request")
            //: Starts a new payment request for this address
            : qsTr("Create payment request")
        visible: root.category === "single-use" && !root.used
        enabled: !root.editor || (!root.editor.dirty && !root.editor.busy)
        onClicked: root.createPaymentRequestRequested()
    }
}
