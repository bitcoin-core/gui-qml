// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.bitcoincore.qt 1.0

import "../../controls"
import "../../components"

SettingsPage {
    id: root
    objectName: "walletSettingsPage"
    title: qsTr("Wallet settings")
    showBackButton: false

    property var wallet: null
    property string errorText: ""
    readonly property bool walletLoaded: root.wallet !== null
    readonly property bool noWalletsAvailable: walletController.noWalletsFound
    readonly property bool canManagePassphrase: root.wallet !== null && root.wallet.canManagePassphrase

    signal selectWalletRequested()
    signal passwordRequested()
    signal signVerifyMessageRequested()
    signal addressesRequested()
    signal coinsRequested()

    function backupFileName() {
        const walletName = root.wallet && root.wallet.name.length > 0
            ? root.wallet.name.replace(/[\\/]/g, "_")
            : "wallet"
        return walletName + ".bak"
    }

    function backupDefaultFileUrl() {
        return "file://" + walletController.homePath() + "/" + root.backupFileName()
    }

    function resolvedBackupPath(rawPath) {
        let normalized = walletController.normalizeWalletPath(rawPath)
        if (normalized.length === 0) return ""

        const hasKnownSuffix = /\.(bak|dat)$/i.test(normalized)
        if (walletController.walletPathExists(normalized) && !hasKnownSuffix) {
            normalized += "/" + root.backupFileName()
        } else if (!hasKnownSuffix) {
            normalized += ".bak"
        }
        return normalized
    }

    function startBackup() {
        if (!root.wallet) return
        root.errorText = ""
        root.wallet.clearSettingsError()
        // A backup restored elsewhere loses the state that finishes the import.
        if (root.wallet.historyRecovery === "running") {
            root.errorText = qsTr("This wallet's import hasn't finished, so a backup could be missing older transactions. Back it up once the import is done.")
            return
        }
        if (root.wallet.historyRecovery) {
            incompleteBackupWarning.open()
            return
        }
        root.chooseBackupLocation()
    }

    function chooseBackupLocation() {
        if (!root.wallet) return
        if (backupAutomationPath.text.length > 0) {
            const automatedPath = root.resolvedBackupPath(backupAutomationPath.text)
            backupAutomationPath.text = ""
            if (!root.wallet.backupWallet(automatedPath)) root.errorText = root.wallet.settingsError
            return
        }
        backupDialog.targetWallet = root.wallet
        backupDialog.open()
    }

    AppFileDialog {
        id: backupDialog
        objectName: "walletSettingsBackupDialog"
        fileMode: AppFileDialog.SaveFile
        currentFolder: "file://" + walletController.homePath()
        currentFile: root.backupDefaultFileUrl()
        defaultSuffix: "bak"
        nameFilters: [qsTr("Wallet backup files (*.bak *.dat)"), qsTr("All files (*)")]
        property var targetWallet: null
        onAccepted: {
            const wallet = targetWallet
            targetWallet = null
            if (!wallet || wallet !== root.wallet || backupDialog.selectedFile.toString().length === 0) return
            const normalized = root.resolvedBackupPath(backupDialog.selectedFile.toString())
            if (!wallet.backupWallet(normalized)) root.errorText = wallet.settingsError
            else root.errorText = ""
        }
        onRejected: targetWallet = null
    }

    AlertPopup {
        id: incompleteBackupWarning
        objectName: "walletSettingsIncompleteBackupWarning"
        parent: Overlay.overlay
        title: qsTr("Back up an incomplete wallet?")
        message: qsTr("This wallet's import didn't finish, so some of its older transactions may be missing. The backup won't have them either, and restoring it won't look for them.")
        messageObjectName: "walletSettingsIncompleteBackupMessage"

        AlertAction {
            text: qsTr("Cancel")
            role: AlertAction.Cancel
            buttonObjectName: "walletSettingsIncompleteBackupCancelButton"
        }

        AlertAction {
            text: qsTr("Back up anyway…")
            role: AlertAction.Normal
            buttonObjectName: "walletSettingsIncompleteBackupConfirmButton"
            onTriggered: root.chooseBackupLocation()
        }
    }

    TextField {
        id: backupAutomationPath
        objectName: "walletSettingsBackupPathField"
        visible: false
    }

    Connections {
        target: root.wallet

        function onSettingsErrorChanged() {
            root.errorText = root.wallet ? root.wallet.settingsError : ""
        }
    }

    onWalletChanged: root.errorText = ""

    PageHeading {
        objectName: "walletSettingsEmptyHeading"
        visible: !root.walletLoaded
        Layout.fillWidth: true
        title: root.noWalletsAvailable ? "" : qsTr("No wallet selected")
        description: root.noWalletsAvailable
            ? qsTr("Add a wallet to manage its settings.")
            : qsTr("Select a wallet to manage wallet-specific settings.")
        titleAlignment: Text.AlignHCenter
    }

    NeutralButton {
        objectName: "walletSettingsEmptyAction"
        buttonSize: NeutralButton.Large
        visible: !root.walletLoaded
        Layout.preferredWidth: 220
        Layout.alignment: Qt.AlignHCenter
        text: root.noWalletsAvailable ? qsTr("Add wallet…") : qsTr("Select wallet…")
        onClicked: root.selectWalletRequested()
    }

    FormSection {
        objectName: "walletInfoSection"
        visible: root.walletLoaded
        Layout.fillWidth: true
        title: qsTr("Wallet info")

        ValueRow {
            objectName: "walletNameRow"
            Layout.fillWidth: true
            title: qsTr("Name")
            value: root.wallet ? root.wallet.displayName : ""
        }

        ValueRow {
            Layout.fillWidth: true
            title: qsTr("Key scheme")
            value: root.wallet ? root.wallet.keyScheme : ""
        }

        ValueRow {
            Layout.fillWidth: true
            title: qsTr("Private keys")
            value: root.wallet ? root.wallet.privateKeysStatus : ""
        }

        ValueRow {
            Layout.fillWidth: true
            title: qsTr("External signer")
            value: root.wallet ? root.wallet.externalSignerStatus : ""
            showDivider: false
        }
    }

    FormSection {
        objectName: "walletActionsSection"
        visible: root.walletLoaded
        Layout.fillWidth: true
        title: qsTr("Wallet actions")

        ListRow {
            objectName: "walletAddressesRow"
            Layout.fillWidth: true
            title: qsTr("Addresses")
            showsDisclosureIndicator: true
            onClicked: root.addressesRequested()
        }

        ListRow {
            objectName: "walletCoinsRow"
            Layout.fillWidth: true
            //: Opens the wallet's unspent coin browser.
            title: qsTr("View coins")
            showsDisclosureIndicator: true
            onClicked: root.coinsRequested()
        }

        ListRow {
            objectName: "walletPasswordRow"
            visible: root.canManagePassphrase
            Layout.fillWidth: true
            title: root.wallet && root.wallet.isEncrypted ? qsTr("Update password") : qsTr("Set password")
            showsDisclosureIndicator: true
            onClicked: root.passwordRequested()
        }

        ListRow {
            objectName: "walletBackupRow"
            Layout.fillWidth: true
            title: qsTr("Back up wallet")
            showsDisclosureIndicator: true
            onClicked: root.startBackup()
        }

        ListRow {
            objectName: "walletSignVerifyMessageRow"
            Layout.fillWidth: true
            title: qsTr("Sign or verify message")
            showDivider: false
            showsDisclosureIndicator: true
            onClicked: root.signVerifyMessageRequested()
        }
    }

    FormRow {
        visible: root.errorText.length > 0
        Layout.fillWidth: true
        errorText: root.errorText
    }
}
