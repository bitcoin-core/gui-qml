// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15

import "../../controls"
import "../../components"

OnboardingView {
    id: root
    objectName: "createWalletFormPage"
    showNavigationBar: false
    usesSharedNavigation: true
    property bool watchOnly: false
    property string multisigDescriptor: ""
    readonly property bool multisig: multisigDescriptor.length > 0
    property bool modalView: false
    property bool creating: false
    property string nameError: ""
    readonly property bool validXpub: loadedChildView
        && loadedChildView.xpubText.trim().length >= 100
        && walletController.validateXpub(loadedChildView.xpubText.trim())
    readonly property bool passwordsMatch: loadedChildView
        && loadedChildView.passwordText.length > 0
        && loadedChildView.passwordText === loadedChildView.confirmText
    readonly property bool canCreate: {
        if (!loadedChildView || !walletController.initialized || creating || walletController.walletLoadInProgress) return false
        if (loadedChildView.walletName.trim().length === 0) return false
        if (multisig) return loadedChildView.signersConfirmed
        if (watchOnly) return validXpub
        if (loadedChildView.encryptWallet) return passwordsMatch && loadedChildView.passwordLossAcknowledged
        return loadedChildView.unencryptedWalletAcknowledged
    }

    signal cancel()
    signal createRequested(string name, string xpub, string passphrase)

    function submit() {
        if (!canCreate) return
        const availabilityError = walletController.walletNameAvailabilityError(loadedChildView.walletName)
        if (availabilityError.length > 0) {
            nameError = availabilityError
            return
        }
        createRequested(loadedChildView.walletName.trim(), loadedChildView.xpubText.trim(),
            watchOnly || !loadedChildView.encryptWallet ? "" : loadedChildView.passwordText)
    }

    function clearSecrets() {
        if (loadedChildView) loadedChildView.clearSecrets()
    }

    title: ""
    heading: watchOnly ? qsTr("Watch-only wallet") : qsTr("Single-key wallet")
    subheading: multisig
        //: This new watch-only wallet does not scan for the full payment history of an existing wallet.
        ? qsTr("Track new payments to this multisig wallet. Each signer keeps their own keys.")
        : watchOnly
        ? qsTr("See balances and activity without keeping spending keys in this app. An external signer is needed to spend.")
        : qsTr("You can control it in this application.\nWallet data will be stored locally in your hard drive.")
    maximumContentWidth: 800
    showBackButton: !creating && navigationStack
        ? (navigationStack.canGoBack !== undefined
            ? navigationStack.canGoBack : navigationStack.depth > 1) : false
    showCloseButton: modalView && !creating
    primaryButtonText: creating ? qsTr("Creating…") : qsTr("Create wallet")
    primaryButtonObjectName: "createWalletFormCreateButton"
    primaryButtonEnabled: canCreate
    onCloseClicked: root.cancel()
    onPrimaryClicked: {
        if (!root.canCreate) return
        if (root.watchOnly || root.loadedChildView.encryptWallet) root.submit()
        else root.loadedChildView.openUnencryptedWarning()
    }

    Component.onCompleted: {
        walletController.clearWalletCreateStatus()
        walletController.clearWalletLoadStatus()
    }
    Component.onDestruction: clearSecrets()

    childView: ColumnLayout {
        id: fields
        property alias walletName: nameEntry.text
        property alias xpubText: xpubEntry.text
        readonly property bool signersConfirmed: confirmation.checked
        property alias encryptWallet: encryptCheck.checked
        property alias passwordText: passwordEntry.text
        property alias confirmText: confirmEntry.text
        readonly property bool passwordLossAcknowledged: acknowledgement.checked
        readonly property bool unencryptedWalletAcknowledged: unencryptedAcknowledgement.checked

        function clearSecrets() {
            passwordEntry.text = ""
            confirmEntry.text = ""
        }
        function openUnencryptedWarning() {
            unencryptedWarning.open()
        }

        spacing: 16

        LabeledTextField {
            id: nameEntry
            objectName: "createWalletNameEntry"
            Layout.fillWidth: true
            readOnly: root.creating
            label: qsTr("Wallet name")
            fieldObjectName: "createWalletNameInput"
            placeholderText: qsTr("e.g. My bitcoin wallet")
            supportingText: qsTr("You cannot change this later.")
            fieldSurface: true
            labelSpacing: 6
            messageSpacing: 8
            fieldBackgroundColor: Theme.color.surface2
            onAccepted: if (confirmation.checked) root.submit()
            onTextEdited: {
                root.nameError = ""
                walletController.clearWalletCreateStatus()
                walletController.clearWalletLoadStatus()
            }
        }

        // Consent in a form is a checkbox; nothing applies until Create.
        FormSection {
            objectName: "createWalletSecuritySection"
            visible: !root.watchOnly
            Layout.fillWidth: true
            Layout.topMargin: 8
            showBackground: false
            title: qsTr("Security")
            rowSpacing: 16

            CheckBox {
                id: encryptCheck
                objectName: "createWalletEncryptCheckBox"
                Layout.fillWidth: true
                text: qsTr("Encrypt this wallet with a strong password.")
                description: qsTr("Recommended")
                checked: true
                onCheckedChanged: {
                    if (!checked) acknowledgement.checked = false
                    if (checked) unencryptedAcknowledgement.checked = false
                }
            }

            PasswordTextField {
                id: passwordEntry
                objectName: "createWalletPasswordEntry"
                visible: encryptCheck.checked
                Layout.fillWidth: true
                label: qsTr("Password")
                fieldObjectName: "createWalletPasswordInput"
                placeholderText: qsTr("Enter password…")
                fieldSurface: true
                labelSpacing: 6
                messageSpacing: 8
                fieldBackgroundColor: Theme.color.surface2
                onTextEdited: walletController.clearWalletCreateStatus()
            }
            PasswordTextField {
                id: confirmEntry
                objectName: "createWalletConfirmPasswordEntry"
                visible: encryptCheck.checked
                Layout.fillWidth: true
                label: qsTr("Confirm password")
                fieldObjectName: "createWalletPasswordRepeatInput"
                placeholderText: qsTr("Enter password again…")
                fieldSurface: true
                labelSpacing: 6
                messageSpacing: 8
                fieldBackgroundColor: Theme.color.surface2
                errorText: text.length > 0 && passwordEntry.text !== text
                    ? qsTr("Passwords don't match") : ""
                onTextEdited: walletController.clearWalletCreateStatus()
            }

            CheckBox {
                id: acknowledgement
                objectName: "createWalletPasswordConfirmToggle"
                visible: encryptCheck.checked
                Layout.fillWidth: true
                text: qsTr("I understand that if I lose or forget this password I might lose access to the bitcoin stored in this wallet.")
            }

            CheckBox {
                id: unencryptedAcknowledgement
                objectName: "createWalletUnencryptedConfirmToggle"
                visible: !encryptCheck.checked
                Layout.fillWidth: true
                text: qsTr("I understand this wallet will be unencrypted. Anyone with access to its file may be able to spend my bitcoin. I cannot set a password later.")
            }
        }

        CheckBox {
            id: confirmation
            objectName: "multisigSignersConfirmed"
            visible: root.multisig
            enabled: !root.creating
            Layout.fillWidth: true
            //: The coordinator confirms that all signers independently checked the same descriptor.
            text: qsTr("All signers verified this descriptor.")
        }

        LabeledTextArea {
            id: xpubEntry
            objectName: "createWalletXpubEntry"
            visible: root.watchOnly && !root.multisig
            Layout.fillWidth: true
            label: qsTr("Extended public key (xpub)")
            inputObjectName: "watchOnlyXpubInput"
            placeholderText: qsTr("Enter your key…")
            supportingText: qsTr("Only public information is imported. Private keys stay with your signer.")
            fieldSurface: true
            labelSpacing: 6
            messageSpacing: 8
            fieldBackgroundColor: Theme.color.surface2
            errorText: text.trim().length > 0 && !root.validXpub
                ? qsTr("Enter a valid extended public key (xpub)") : ""
            onTextEdited: walletController.clearWalletLoadStatus()
        }

        CoreText {
            objectName: "createWalletFormErrorText"
            visible: text.length > 0
            Layout.fillWidth: true
            text: root.nameError.length > 0 ? root.nameError
                : root.watchOnly ? walletController.walletLoadError : walletController.walletCreateError
            color: Theme.color.dangerText
            textStyle: Theme.text.caption
            wrapMode: Text.WordWrap
            horizontalAlignment: Text.AlignLeft
        }

        AlertPopup {
            id: unencryptedWarning
            objectName: "createWalletUnencryptedWarning"
            parent: Overlay.overlay
            title: qsTr("Create without encryption?")
            message: qsTr("This wallet file will be unencrypted. Anyone with access to it may be able to spend your bitcoin. You won't be able to set a password later.")
            AlertAction {
                text: qsTr("Cancel")
                role: AlertAction.Cancel
                buttonObjectName: "createWalletWarningCancelButton"
            }
            AlertAction {
                text: qsTr("Create wallet")
                role: AlertAction.Normal
                buttonObjectName: "createWalletWarningConfirmButton"
                onTriggered: root.submit()
            }
        }
    }
}
