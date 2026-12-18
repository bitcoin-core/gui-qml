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
            onWatchOnlySelected: root.push(formPage, { "watchOnly": true,
                                                         "modalView": root.modalView })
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
                if (watchOnly) walletController.createWatchOnlyWallet(name, xpub)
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
            //: The coordinator enters one extended public key from each signer.
            subheading: qsTr("Paste one extended public key from each independent signer, one per line.")
            //: Checks the public keys and shows the resulting multisig descriptor.
            primaryButtonText: qsTr("Build descriptor")
            primaryButtonObjectName: "multisigBuildButton"
            primaryButtonEnabled: !!form && form.canBuild
            onPrimaryClicked: form.buildDescriptor()

            childView: ColumnLayout {
                id: fields
                spacing: Theme.space.l
                readonly property bool canBuild: threshold.valid && signers.valid && keys.text.trim().length > 0

                function scrollToError() {
                    const view = keysPage.scrollView.contentItem
                    view.contentY = Math.max(0, view.contentHeight - view.height)
                }

                onHeightChanged: if (keys.errorText) Qt.callLater(scrollToError)

                function buildDescriptor() {
                    const k = Number(threshold.text)
                    const n = Number(signers.text)
                    const result = walletController.createMultisigDescriptor(keys.text, k, n)
                    if (result.error) {
                        keys.errorText = result.error
                        // Enter in a number field would otherwise scroll back to the top of the form.
                        if (!keysPage.primaryButton.activeFocus)
                            keysPage.primaryButton.forceActiveFocus(Qt.TabFocusReason)
                        Qt.callLater(scrollToError)
                        return
                    }
                    root.push(multisigPreview, { "setup": result, "threshold": k, "signerCount": n })
                }

                FormSection {
                    Layout.fillWidth: true
                    surfaceLevel: 1

                    TextFieldRow {
                        id: threshold
                        readonly property bool valid: field.acceptableInput && Number(text) <= Number(signers.text)
                        fieldObjectName: "multisigThreshold"
                        Layout.fillWidth: true
                        //: Minimum number of signatures needed to spend from the multisig wallet.
                        title: qsTr("Required signatures")
                        fieldWidth: 48
                        text: "2"
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 1; locale: "C" }
                        onAccepted: if (fields.canBuild) fields.buildDescriptor()
                        //: %1 is the total number of signers.
                        errorText: signers.valid && !valid ? qsTr("Enter a number from 1 to %1.").arg(signers.text) : ""
                    }

                    TextFieldRow {
                        id: signers
                        readonly property bool valid: field.acceptableInput && Number(text) <= 20
                        fieldObjectName: "multisigSignerCount"
                        Layout.fillWidth: true
                        showDivider: false
                        //: Each signer contributes one public key to the descriptor.
                        title: qsTr("Total signers")
                        fieldWidth: 48
                        text: "3"
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 2; locale: "C" }
                        onAccepted: if (fields.canBuild) fields.buildDescriptor()
                        //: A P2WSH multisig descriptor supports between 2 and 20 public keys.
                        errorText: valid ? "" : qsTr("Enter a number from 2 to 20.")
                        onTextEdited: keys.errorText = ""
                    }
                }

                LabeledTextArea {
                    id: keys
                    objectName: "multisigKeysField"
                    inputObjectName: "multisigCosignerKeys"
                    Layout.fillWidth: true
                    //: Label for the public key expressions pasted by the coordinator.
                    label: qsTr("Cosigner keys")
                    //: %1 is a public key example with a fingerprint and a BIP 87 path for the current network.
                    supportingText: qsTr("Include the fingerprint and derivation path, for example %1")
                        .arg(chainModel.networkName === "MAIN" ? "[a1b2c3d4/87h/0h/0h]xpub..." : "[a1b2c3d4/87h/1h/0h]tpub...")
                    fieldSurface: true
                    textStyle: Theme.text.monoBody
                    onTextChanged: errorText = ""
                }
            }
        }
    }

    Component {
        id: multisigPreview
        OnboardingView {
            id: preview
            objectName: "multisigDescriptorPage"
            required property var setup
            required property int threshold
            required property int signerCount
            showNavigationBar: false
            usesSharedNavigation: true
            showCloseButton: root.modalView
            onCloseClicked: root.finished(false, null)
            maximumContentWidth: 700
            //: %1 is the number of required signatures and %2 is the total number of signers.
            heading: qsTr("%1-of-%2 P2WSH multisig").arg(threshold).arg(signerCount)
            //: The coordinator may or may not be one of the signers.
            subheading: qsTr("Ask each signer to verify this descriptor. No wallet has been created.")
            //: Closes the multisig descriptor preview without saving a wallet.
            primaryButtonText: qsTr("Close preview")
            primaryButtonObjectName: "multisigCloseButton"
            onPrimaryClicked: root.finished(false, null)

            childView: ColumnLayout {
                id: review
                readonly property var setup: preview.setup
                spacing: Theme.space.l

                ToastBanner {
                    objectName: "multisigFingerprintWarning"
                    shown: {
                        const fingerprints = review.setup.origins.map(key => key.fingerprint)
                        return new Set(fingerprints).size < fingerprints.length
                    }
                    Layout.fillWidth: true
                    tone: ToastBanner.Warning
                    //: Matching master key fingerprints may mean that one signer controls multiple keys.
                    text: qsTr("Some keys have the same fingerprint. Check that each key belongs to an independent signer.")
                }

                FormSection {
                    Layout.fillWidth: true
                    surfaceLevel: 1
                    //: Lists each cosigner's master fingerprint and derivation path in descriptor order.
                    title: qsTr("Cosigner keys")

                    Column {
                        Layout.fillWidth: true
                        Repeater {
                            model: review.setup.origins
                            delegate: ValueRow {
                                required property int index
                                required property var modelData
                                objectName: "multisigOrigin" + index
                                width: parent.width
                                showDivider: !Positioner.isLastItem
                                //: %1 is the position of the cosigner's key in the multisig descriptor.
                                title: qsTr("Key %1").arg(index + 1)
                                //: %1 is the eight-digit hexadecimal fingerprint of a cosigner's master key.
                                description: qsTr("Fingerprint %1").arg(modelData.fingerprint)
                                value: modelData.originPath
                                valueTextStyle: Theme.text.monoCaption
                                valueWrap: true
                                stacksTrailingItem: SizeClass.isCompact(width)
                            }
                        }
                    }
                }

                FormSection {
                    Layout.fillWidth: true
                    surfaceLevel: 1
                    //: The coordinator and cosigners compare the first addresses before importing the descriptor.
                    title: qsTr("Compare addresses")
                    //: These addresses belong to a proposed multisig setup that has not been saved.
                    description: qsTr("Check each address in full with your cosigners. Do not send funds to either address.")

                    Column {
                        Layout.fillWidth: true
                        Repeater {
                            model: review.setup.addresses
                            delegate: FormRow {
                                id: addressRow
                                required property int index
                                required property string modelData
                                width: parent.width
                                showDivider: !Positioner.isLastItem
                                //: The first address for incoming payments in the multisig preview.
                                title: index === 0 ? qsTr("First receive address")
                                    //: The first address for change returned to the multisig wallet after a payment.
                                    : qsTr("First change address")
                                bodyItem: AddressLabel {
                                    objectName: "multisigAddress" + addressRow.index
                                    Layout.fillWidth: true
                                    address: addressRow.modelData
                                    interactive: false
                                    textStyle: Theme.text.monoCaption
                                }
                            }
                        }
                    }
                }

                LabeledTextArea {
                    Layout.fillWidth: true
                    inputObjectName: "multisigDescriptor"
                    //: Label for the public descriptor that the coordinator can copy.
                    label: qsTr("Descriptor")
                    text: review.setup.descriptor
                    textStyle: Theme.text.monoBody
                    fieldSurface: true
                    readOnly: true
                    showCopyButton: true
                    copyButtonObjectName: "multisigCopyDescriptorButton"
                    onCopyRequested: Clipboard.setText(text)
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
