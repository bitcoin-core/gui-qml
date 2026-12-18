// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.bitcoincore.qt 1.0
import "../../controls"
import "../../components"

Item {
    id: root
    objectName: "createWalletWizard"
    clip: true
    property bool modalView: false
    property bool onboardingEntry: false
    property bool waitForWalletDiscovery: false
    property bool creatingWallet: false
    property bool importingWallet: false
    property string pendingImportResult: ""
    property bool completedWatchOnly: false
    property bool completedEncrypted: false
    property bool readyPending: false
    // The wallet just created or imported. The completion pages act on it,
    // even if another wallet is selected meanwhile.
    property QtObject completedWallet: null
    readonly property alias currentItem: pages.currentItem
    readonly property alias depth: pages.depth
    readonly property alias busy: pages.busy
    readonly property alias pageStack: pages
    readonly property alias navigationBar: navigationBar
    readonly property bool walletDiscoveryReady: walletController.initialized
        && (!waitForWalletDiscovery || walletListModel.walletDirLoaded)
    signal finished(bool openActivity, var wallet)

    function showingCompletion() {
        const page = root.currentItem ? root.currentItem.objectName : ""
        return page === "walletCreationReadyPage" || page === "importWalletSuccessPage"
            || page === "externalWalletCreatedPage"
    }

    function completedWalletIsOpen() {
        return root.completedWallet !== null && root.completedWallet.available !== false
            && walletController.openWallets.indexOf(root.completedWallet) >= 0
    }

    // A completion page for a wallet that has since closed has nothing
    // left to go to, so it closes too.
    function closeIfCompletedWalletClosed() {
        if (root.showingCompletion() && !root.completedWalletIsOpen()) root.finished(false, null)
    }

    function push(item, properties, operation) {
        if (operation !== undefined) return pages.push(item, properties, operation)
        if (properties !== undefined) return pages.push(item, properties)
        return pages.push(item)
    }
    function pop() { return pages.pop() }
    function goBack() { pages.goBack() }

    function showWatchOnlyForm(descriptor = "") {
        root.push(formPage, { "watchOnly": true, "modalView": root.modalView,
                              "multisigDescriptor": descriptor })
    }

    function showReady() {
        if (root.busy) {
            root.readyPending = true
            return
        }
        root.readyPending = false
        root.push(readyPage, { "wallet": root.completedWallet,
                               "watchOnly": root.completedWatchOnly,
                               "encryptedWallet": root.completedEncrypted,
                               "modalView": root.modalView }, StackView.Immediate)
    }

    function chooseImportFile() {
        if (root.importingWallet) return
        if (automationPathField.text.length > 0) {
            const path = automationPathField.text
            automationPathField.text = ""
            root.importFile(path)
            return
        }
        importFileDialog.open()
    }

    function importFile(path) {
        if (!path || root.importingWallet) return
        root.importingWallet = true
        walletController.importWallet(walletController.normalizeWalletPath(path))
    }

    function showImportResult() {
        if (root.busy || root.pendingImportResult.length === 0) return
        const result = root.pendingImportResult
        root.pendingImportResult = ""
        if (result === "success") root.push(importSuccess, {}, StackView.Immediate)
        else if (!root.currentItem || root.currentItem.objectName !== "walletImportErrorPage")
            root.push(importError, { "modalView": root.modalView }, StackView.Immediate)
    }

    Component.onCompleted: {
        if (!walletController.initialized) nodeModel.startNodeInitializionThread()
        walletController.refreshExternalSignerStatus()
    }

    AppFileDialog {
        id: importFileDialog
        objectName: "walletImportFileDialog"
        nameFilters: [qsTr("Wallet backup files (*.bak *.dat)"), qsTr("All files (*)")]
        onAccepted: {
            if (selectedFile.toString().length > 0) root.importFile(selectedFile.toString())
        }
    }

    // The native file picker is not available to the QML functional test bridge.
    TextField {
        id: automationPathField
        objectName: "importWalletPathField"
        visible: false
    }

    Connections {
        target: root.completedWallet
        ignoreUnknownSignals: true
        function onAvailableChanged() {
            root.closeIfCompletedWalletClosed()
        }
    }

    Connections {
        target: walletController
        function onWalletCreateSucceeded(wallet) {
            if (!root.creatingWallet) return
            root.creatingWallet = false
            root.completedWallet = wallet
            if (root.currentItem && root.currentItem.clearSecrets)
                root.currentItem.clearSecrets()
            root.showReady()
        }
        function onWalletCreateErrorChanged() {
            if (root.creatingWallet && walletController.walletCreateError.length > 0)
                root.creatingWallet = false
        }
        function onOpenWalletsChanged() {
            root.closeIfCompletedWalletClosed()
        }
        function onWalletLoadErrorChanged() {
            if (root.creatingWallet && walletController.walletLoadError.length > 0)
                root.creatingWallet = false
            if (root.importingWallet && walletController.walletLoadError.length > 0) {
                root.importingWallet = false
                root.pendingImportResult = "error"
                root.showImportResult()
            }
        }
        function onWalletImportSucceeded(wallet) {
            if (!root.importingWallet) return
            root.importingWallet = false
            root.completedWallet = wallet
            root.pendingImportResult = "success"
            root.showImportResult()
        }
    }

    OnboardingNavigationBar {
        id: navigationBar
        objectName: "walletCreationNavigationBar"
        width: parent.width
        surfaceLevel: root.modalView ? 1 : 0
        buttonSidePadding: SizeClass.isCompact(width) ? 16 : 24
        visible: root.currentItem && root.currentItem.usesSharedNavigation === true
        height: visible ? implicitHeight : 0
        title: visible ? root.currentItem.title : ""
        showBackButton: visible && root.currentItem.showBackButton
        showCloseButton: visible && root.currentItem.showCloseButton
        onBackClicked: root.goBack()
        onCloseClicked: {
            if (root.currentItem) root.currentItem.closeClicked()
        }
    }

    PageStack {
        id: pages
        objectName: "walletCreationPageStack"
        anchors.top: navigationBar.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        clip: true
        initialItem: root.modalView ? typePage : startPage
        onBusyChanged: {
            if (!busy && root.readyPending) root.showReady()
            if (!busy && root.pendingImportResult.length > 0) root.showImportResult()
        }
    }

    Component {
        id: startPage
        OnboardingView {
            objectName: "walletCreationStartPage"
            showNavigationBar: false
            usesSharedNavigation: true
            title: ""
            maximumContentWidth: 640
            heading: qsTr("Your wallet starts here")
            subheading: qsTr("Create a wallet to manage your keys in this app, or import an existing wallet file.")
            showCloseButton: !root.importingWallet
            primaryButtonText: qsTr("Create wallet")
            secondaryButtonText: qsTr("Import wallet")
            primaryButtonObjectName: "createWalletButton"
            secondaryButtonObjectName: "importWalletButton"
            primaryButtonEnabled: root.walletDiscoveryReady && !root.importingWallet
            secondaryButtonEnabled: root.walletDiscoveryReady && !root.importingWallet
            onCloseClicked: root.finished(false, null)
            onPrimaryClicked: root.push(typePage)
            onSecondaryClicked: root.chooseImportFile()

            childView: Item {
                implicitHeight: root.walletDiscoveryReady ? 0 : 48
                SpinningIndicator {
                    objectName: "createWalletDiscoveryBusyIndicator"
                    size: 32
                    color: Theme.color.neutral7
                    anchors.centerIn: parent
                    visible: !root.walletDiscoveryReady
                    running: visible
                }
            }
        }
    }

    Component {
        id: typePage
        WalletCreationTypePage {
            modalView: root.modalView
            onboardingEntry: root.onboardingEntry
            importingWallet: root.importingWallet
            onCancel: root.finished(false, null)
            onRegularSelected: root.push(formPage, { "watchOnly": false,
                                                       "modalView": root.modalView })
            onWatchOnlySelected: root.showWatchOnlyForm()
            onMultisigSelected: root.push(multisigKeys)
            onExternalSignerSelected: {
                walletController.clearWalletLoadStatus()
                walletController.refreshExternalSignerStatus()
                root.push(externalWallet, {
                    "defaultWalletName": walletController.suggestedExternalSignerWalletName
                })
            }
            onImportSelected: root.chooseImportFile()
        }
    }

    Component {
        id: formPage
        CreateWalletForm {
            creating: root.creatingWallet || root.readyPending
            onCancel: root.finished(false, null)
            onCreateRequested: function(name, xpub, passphrase) {
                root.completedWatchOnly = watchOnly
                root.completedEncrypted = !watchOnly && passphrase.length > 0
                root.creatingWallet = true
                if (multisig) walletController.createMultisigWatchOnlyWallet(name, multisigDescriptor)
                else if (watchOnly) walletController.createWatchOnlyWallet(name, xpub)
                else walletController.createSingleSigWallet(name, passphrase)
            }
        }
    }

    Component {
        id: multisigKeys
        OnboardingView {
            id: keysPage
            objectName: "multisigKeysPage"
            readonly property var form: loadedChildView
            showNavigationBar: false
            usesSharedNavigation: true
            showCloseButton: root.modalView
            onCloseClicked: root.finished(false, null)
            maximumContentWidth: 700
            //: Heading for the coordinator collecting public keys for a multisig descriptor.
            heading: qsTr("Collect cosigner keys")
            //: Signer names help the coordinator identify keys during this preview only.
            subheading: qsTr("Paste one extended public key per independent signer. The descriptor won't include names.")
            //: Opens a preview of the multisig setup without creating a wallet.
            primaryButtonText: qsTr("Review setup")
            primaryButtonObjectName: "multisigBuildButton"
            primaryButtonEnabled: !!form && form.canBuild
            onPrimaryClicked: form.buildDescriptor()

            childView: ColumnLayout {
                id: fields
                spacing: Theme.space.l
                readonly property var page: keysPage
                readonly property int keyCount: signers.valid ? Number(signers.text) : 0
                readonly property var publicKeys: {
                    const keys = []
                    for (let i = 0; i < keyCount; ++i) keys.push(cosigners.get(i).key)
                    return keys
                }
                readonly property bool canBuild: threshold.valid && signers.valid
                    && publicKeys.every(key => key.length > 0 && !key.includes("\n"))
                property var keyError: null

                ListModel { id: cosigners }

                onPublicKeysChanged: keysError.text = ""
                onKeyCountChanged: {
                    if (keyError && keyCount > 0 && keyError.keyIndex >= keyCount) keyError = null
                    while (cosigners.count < keyCount) cosigners.append({ "key": "", "name": "" })
                }

                function scrollToError() {
                    const view = page.scrollView.contentItem
                    view.contentY = Math.max(0, view.contentHeight - view.height)
                }

                onHeightChanged: if (keysError.shown) Qt.callLater(scrollToError)

                function buildDescriptor() {
                    const k = Number(threshold.text)
                    const result = walletController.createMultisigDescriptor(publicKeys, k)
                    if (result.keyIndex !== undefined) {
                        keyError = result
                        return
                    }
                    if (result.error) {
                        keysError.text = result.error
                        if (!page.primaryButton.activeFocus)
                            page.primaryButton.forceActiveFocus(Qt.TabFocusReason)
                        Qt.callLater(scrollToError)
                        return
                    }
                    root.push(multisigPreview, {
                        "descriptor": result.descriptor,
                        "threshold": k,
                        "signerCount": keyCount,
                        "signerNames": result.keyOrder.map(i => cosigners.get(i).name.trim()),
                        "duplicateFingerprint": result.duplicateFingerprint
                    })
                }

                FormSection {
                    objectName: "multisigPolicy"
                    Layout.fillWidth: true
                    surfaceLevel: 1
                    footerText: {
                        if (!signers.valid || !threshold.valid) return ""
                        const k = Number(threshold.text)
                        const n = Number(signers.text)
                        //: In a 1-of-n setup, any single key can spend. %1 is the total number of keys.
                        if (k === 1) return qsTr("Any one of the %1 keys can authorize a payment.").arg(n)
                        //: The multisig setup requires a signature from every key. %1 is the total number of keys.
                        if (k === n) return qsTr("All %1 keys are required to authorize a payment.").arg(n)
                        //: %1 is the number of signatures required to spend and %2 is the total number of keys.
                        return qsTr("Any %1 of the %2 keys can authorize a payment.").arg(k).arg(n)
                    }

                    TextFieldRow {
                        id: signers
                        readonly property bool valid: field.acceptableInput && Number(text) <= 20
                        fieldObjectName: "multisigSignerCount"
                        Layout.fillWidth: true
                        //: Each signer contributes one public key to the descriptor.
                        title: qsTr("Total keys")
                        fieldWidth: 48
                        text: "3"
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 2; locale: "C" }
                        onAccepted: if (fields.canBuild) fields.buildDescriptor()
                        //: A P2WSH multisig descriptor supports between 2 and 20 public keys.
                        errorText: valid ? "" : qsTr("Enter a number from 2 to 20.")
                    }

                    TextFieldRow {
                        id: threshold
                        readonly property bool valid: field.acceptableInput && Number(text) <= Number(signers.text)
                        fieldObjectName: "multisigThreshold"
                        Layout.fillWidth: true
                        showDivider: false
                        //: Minimum number of signatures needed to spend from the multisig wallet.
                        title: qsTr("Required signatures")
                        fieldWidth: 48
                        text: "2"
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 1; locale: "C" }
                        onAccepted: if (fields.canBuild) fields.buildDescriptor()
                        //: %1 is the total number of keys.
                        errorText: signers.valid && !valid ? qsTr("Enter a number from 1 to %1.").arg(signers.text) : ""
                    }
                }

                Column {
                    Layout.fillWidth: true
                    spacing: Theme.space.l
                    Repeater {
                        model: cosigners
                        delegate: ColumnLayout {
                            id: signer
                            required property int index
                            required property var model
                            readonly property var form: fields
                            width: parent.width
                            visible: index < form.keyCount
                            spacing: Theme.space.s

                            LabeledTextArea {
                                readonly property var keyError: {
                                    const error = signer.form.keyError
                                    return error && error.keyIndex === signer.index ? error : null
                                }
                                onKeyErrorChanged: if (keyError) field.forceActiveFocus(Qt.TabFocusReason)
                                objectName: "multisigKeyField" + signer.index
                                inputObjectName: "multisigKey" + signer.index
                                Layout.fillWidth: true
                                //: %1 identifies the signer whose extended public key goes in this field.
                                label: qsTr("Public key %1").arg(signer.index + 1)
                                //: %1 is a public key example with a fingerprint and a BIP 87 path for the current network.
                                supportingText: signer.index === 0 ? qsTr("Include the fingerprint and derivation path, for example %1")
                                    .arg(chainModel.networkName === "MAIN" ? "[a1b2c3d4/87h/0h/0h]xpub..." : "[a1b2c3d4/87h/1h/0h]tpub...") : ""
                                fieldSurface: true
                                textStyle: Theme.text.monoBody
                                //: The field contains several lines instead of one signer's public key.
                                errorText: signer.model.key.includes("\n") ? qsTr("Enter one public key per field.")
                                    : keyError ? keyError.error : ""
                                onTextChanged: {
                                    const key = text.trim()
                                    if (keyError && key !== signer.model.key) signer.form.keyError = null
                                    signer.model.key = key
                                }
                            }

                            LabeledTextField {
                                fieldObjectName: "multisigName" + signer.index
                                Layout.fillWidth: true
                                //: %1 is the number of the signer. The name is a local label for their key.
                                label: qsTr("Signer %1's name (optional)").arg(signer.index + 1)
                                fieldSurface: true
                                onTextChanged: signer.model.name = text
                                onAccepted: if (signer.form.canBuild) signer.form.buildDescriptor()
                            }
                        }
                    }
                }

                ToastBanner {
                    id: keysError
                    objectName: "multisigKeysError"
                    Layout.fillWidth: true
                    shown: text.length > 0
                    tone: ToastBanner.Error
                }
            }
        }
    }

    Component {
        id: multisigPreview
        OnboardingView {
            id: preview
            objectName: "multisigDescriptorPage"
            required property string descriptor
            required property int threshold
            required property int signerCount
            required property var signerNames
            required property bool duplicateFingerprint
            showNavigationBar: false
            usesSharedNavigation: true
            showCloseButton: true
            onCloseClicked: root.finished(false, null)
            maximumContentWidth: 700
            //: %1 is the number of required signatures and %2 is the total number of signers.
            heading: qsTr("%1-of-%2 P2WSH multisig").arg(threshold).arg(signerCount)
            //: The coordinator shares the public descriptor for each signer to check independently.
            subheading: qsTr("Ask each signer to check the keys and spending rules on their own device. Once everyone agrees, you can create a watch-only wallet.")
            //: Copies the public multisig descriptor to the clipboard for sharing with the signers.
            readonly property string copyText: qsTr("Copy descriptor")
            //: Brief confirmation on the multisig preview button after copying the descriptor.
            readonly property string copiedText: qsTr("Copied")
            primaryButtonText: copiedResetTimer.running ? copiedText : copyText
            primaryButton.alternateText: copiedResetTimer.running ? copyText : copiedText
            primaryButtonObjectName: "multisigCopyDescriptorButton"
            onPrimaryClicked: {
                Clipboard.setText(descriptor)
                copiedResetTimer.restart()
            }
            //: Opens a form to name the watch-only wallet before importing this descriptor.
            secondaryButtonText: qsTr("Create wallet…")
            secondaryButtonObjectName: "multisigWatchOnlyButton"
            onSecondaryClicked: root.showWatchOnlyForm(descriptor)
            onVisibleChanged: if (!visible) copiedResetTimer.stop()

            Timer {
                id: copiedResetTimer
                interval: 1000
            }

            childView: ColumnLayout {
                id: details
                readonly property var page: preview
                spacing: Theme.space.l

                ToastBanner {
                    objectName: "multisigFingerprintWarning"
                    shown: details.page.duplicateFingerprint
                    Layout.fillWidth: true
                    tone: ToastBanner.Warning
                    //: Matching master key fingerprints may mean that one signer controls multiple keys.
                    text: qsTr("Some keys have the same fingerprint. Check that each key belongs to an independent signer.")
                }

                LabeledField {
                    visible: details.page.signerNames.some(name => name.length > 0)
                    Layout.fillWidth: true
                    //: Optional names entered by the coordinator. They are not included in the descriptor.
                    label: qsTr("Signer names")

                    CoreText {
                        objectName: "multisigSignerNames"
                        Layout.fillWidth: true
                        //: %1 is the key's position in the descriptor. %2 is the local signer name or a dash if omitted.
                        text: details.page.signerNames.map((name, i) => qsTr("Key %1: %2").arg(i + 1).arg(name || "—")).join("\n")
                        textFormat: Text.PlainText
                        textStyle: Theme.text.description
                        horizontalAlignment: Text.AlignLeft
                        wrapMode: Text.Wrap
                    }
                }

                LabeledTextArea {
                    Layout.fillWidth: true
                    inputObjectName: "multisigDescriptor"
                    //: Label for the public descriptor that the coordinator can copy.
                    label: qsTr("Descriptor")
                    text: details.page.descriptor
                    textStyle: Theme.text.monoBody
                    fieldSurface: true
                    readOnly: true
                }
            }
        }
    }

    Component {
        id: readyPage
        WalletCreationReadyPage {
            onDone: root.finished(true, root.completedWallet)
        }
    }

    Component {
        id: importError
        WalletImportErrorPage {
            onCancel: root.finished(false, null)
            onRetryRequested: root.chooseImportFile()
        }
    }
    Component {
        id: importSuccess
        WalletImportCompletePage {
            onDone: root.finished(true, root.completedWallet)
        }
    }
    Component {
        id: externalWallet
        ExternalSignerWalletForm {
            modalView: root.modalView
            onCancel: root.finished(false, null)
            onCreated: function(wallet) {
                root.completedWallet = wallet
                root.push(externalConfirm, {}, StackView.Immediate)
            }
        }
    }
    Component {
        id: externalConfirm
        WalletCreationExternalReadyPage {
            onDone: root.finished(true, root.completedWallet)
        }
    }
}
