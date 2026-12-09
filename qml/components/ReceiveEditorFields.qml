// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
import QtQuick 2.15
import QtQml 2.15
import QtQuick.Layouts 1.15
import org.bitcoincore.qt 1.0
import "../controls"

ColumnLayout {
    id: root
    required property PaymentRequestEditorModel editor
    property int surfaceLevel: 0
    readonly property int rowFieldWidth: 260
    readonly property color rowFieldBackgroundColor: Theme.color.surface(root.surfaceLevel + 2)
    spacing: Theme.space.l
    Binding {
        target: root.editor ? root.editor.amount : null
        property: "unit"
        value: ApplicationModels.optionsModel.displayUnit
        when: root.editor !== null
    }
    FormSection {
        objectName: "receiveAddressSection"
        Layout.fillWidth: true
        surfaceLevel: root.surfaceLevel
        FormRow {
            Layout.fillWidth: true
            title: qsTr("Address")
            showDivider: false
            trailingItem: NeutralButton {
                objectName: "receiveCopyAddressButton"
                text: qsTr("Copy address")
                surfaceLevel: root.surfaceLevel + 1
                visible: root.editor !== null && root.editor.address.length > 0
                onClicked: Clipboard.setText(root.editor.address)
            }
            bodyItem: CoreText {
                objectName: "receiveEditorAddressText"
                Layout.fillWidth: true
                text: root.editor ? root.editor.address : ""
                textStyle: Theme.text.monoCaption
                color: Theme.color.neutral9
                horizontalAlignment: Text.AlignLeft
                wrapMode: Text.WrapAnywhere
            }
        }
    }
    CoreText {
        Layout.fillWidth: true
        visible: root.editor !== null && root.editor.historicallyUsed
        text: qsTr("This address has been used. Public payment details are read only; the private note can still be edited.")
        textStyle: Theme.text.caption
        color: Theme.color.neutral7
        horizontalAlignment: Text.AlignLeft
        wrapMode: Text.WordWrap
    }
    FormSection {
        objectName: "receivePublicDetailsSection"
        Layout.fillWidth: true
        surfaceLevel: root.surfaceLevel
        title: qsTr("Payment details")
        FormRow {
            Layout.fillWidth: true
            title: qsTr("Amount")
            dividerColor: Theme.color.surfaceDivider
            bodyItem: BitcoinAmountInputField {
                Layout.fillWidth: true
                showLabel: false
                amount: root.editor ? root.editor.amount : null
                readOnly: root.editor === null || !root.editor.publicFieldsEditable || root.editor.busy
                inputObjectName: "receiveAmountInput"
                unitToggleObjectName: "receiveAmountUnitButton"
            }
        }
        TextFieldRow {
            Layout.fillWidth: true
            title: qsTr("Recipient name")
            placeholderText: qsTr("Add name…")
            fieldObjectName: "receivePublicLabelInput"
            fieldWidth: root.rowFieldWidth
            fieldBackgroundColor: root.rowFieldBackgroundColor
            dividerColor: Theme.color.surfaceDivider
            textInput: root.editor ? root.editor.publicLabel : null
            maximumLength: 16384
            readOnly: root.editor === null || !root.editor.publicFieldsEditable || root.editor.busy
        }
        TextFieldRow {
            Layout.fillWidth: true
            title: qsTr("Public message")
            placeholderText: qsTr("Add message…")
            fieldObjectName: "receiveMessageInput"
            fieldWidth: root.rowFieldWidth
            fieldBackgroundColor: root.rowFieldBackgroundColor
            showDivider: false
            textInput: root.editor ? root.editor.message : null
            maximumLength: 16384
            readOnly: root.editor === null || !root.editor.publicFieldsEditable || root.editor.busy
        }
    }
    FormSection {
        objectName: "receivePrivateDetailsSection"
        Layout.fillWidth: true
        surfaceLevel: root.surfaceLevel
        title: qsTr("Private")
        TextFieldRow {
            Layout.fillWidth: true
            title: qsTr("Note to self")
            placeholderText: qsTr("Add note…")
            fieldObjectName: "receivePrivateNoteInput"
            fieldWidth: root.rowFieldWidth
            fieldBackgroundColor: root.rowFieldBackgroundColor
            showDivider: false
            textInput: root.editor ? root.editor.privateNote : null
            maximumLength: 16384
            readOnly: root.editor === null || !root.editor.available || root.editor.busy
        }
    }
    // Keep repeated conflict rows in a Column positioner, not ColumnLayout:
    // a Repeater inside a Quick Layout crashes on Qt 6.4 (QTBUG-111792).
    Column {
        id: conflictsColumn
        Layout.fillWidth: true
        visible: conflictRepeater.count > 0
        spacing: Theme.space.m
        Repeater {
            id: conflictRepeater
            model: root.editor ? root.editor.conflicts : []
            delegate: RowLayout {
                id: conflictRow
                required property var modelData
                width: conflictsColumn.width
                spacing: Theme.space.s
                CoreText {
                    Layout.fillWidth: true
                    text: conflictRow.modelData.fieldId + ": " + conflictRow.modelData.committedText
                    textStyle: Theme.text.caption
                    horizontalAlignment: Text.AlignLeft
                    wrapMode: Text.WordWrap
                }
                NeutralButton {
                    text: qsTr("Use current")
                    surfaceLevel: root.surfaceLevel
                    onClicked: root.editor.resolveConflict(conflictRow.modelData.fieldId, TextEditorModel.UseCurrent)
                }
                NeutralButton {
                    text: qsTr("Keep edit")
                    surfaceLevel: root.surfaceLevel
                    enabled: root.editor !== null && (root.editor.publicFieldsEditable || conflictRow.modelData.fieldId === "note")
                    onClicked: root.editor.resolveConflict(conflictRow.modelData.fieldId, TextEditorModel.KeepEdit)
                }
            }
        }
    }
    CoreText {
        objectName: "receiveEditorError"
        Layout.fillWidth: true
        visible: text.length > 0
        text: root.editor ? root.editor.error.message : ""
        color: Theme.color.dangerText
        textStyle: Theme.text.caption
        horizontalAlignment: Text.AlignLeft
        wrapMode: Text.WordWrap
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.space.m
        NeutralButton {
            objectName: "receiveDiscardEditsButton"
            buttonSize: NeutralButton.Large
            surfaceLevel: root.surfaceLevel
            visible: root.editor !== null && root.editor.canDiscard
            text: qsTr("Discard edits")
            enabled: root.editor !== null && root.editor.canDiscard
            onClicked: root.editor.discard()
        }
        PrimaryButton {
            objectName: "receiveSaveRequestButton"
            Layout.fillWidth: true
            text: root.editor && root.editor.mutationKind === PaymentRequestEditorModel.Create ? qsTr("Create request") : qsTr("Update request")
            enabled: root.editor !== null && root.editor.canSave
            busy: root.editor !== null && root.editor.busy
            onClicked: root.editor.save()
        }
    }
    ReceiveEditorClosePrompt { editor: root.editor }
}
