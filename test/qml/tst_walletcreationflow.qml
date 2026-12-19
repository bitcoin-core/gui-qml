// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtTest 1.2
import org.bitcoincore.qt 1.0
import "../../qml/controls"
import "../../qml/components"
import "../../qml/pages/wallet"

TestCase {
    name: "WalletCreationFlow"
    when: windowShown
    visible: true
    width: 800
    height: 665

    readonly property string validXpub:
        "xpub661MyMwAqRbcFtXgS5sYJABqqG9YLmC4Q1Rdap9gSE8NqtwybGhePY2gZ29ESFjqJoCu1Rupje8YtGqsefD265TMg7usUDFdp6W1EGMcet8"

    Component {
        id: flowComponent
        WalletCreationFlow { width: 720; height: 660; modalView: true }
    }

    Component {
        id: modalComponent
        WalletCreationModal { }
    }

    function init() {
        walletController.reset()
        walletController.initialized = true
    }

    function createFlow() {
        const flow = createTemporaryObject(flowComponent, this)
        verify(flow !== null)
        return flow
    }

    function tabToItem(item, modifiers) {
        for (let i = 0; i < 20 && !item.activeFocus; ++i) {
            keyClick(Qt.Key_Tab, modifiers)
        }
        verify(item.activeFocus, "Keyboard navigation must reach " + item.objectName)
    }

    function verifyItemInViewport(item, viewport) {
        tryVerify(function() {
            const position = item.mapToItem(viewport, 0, 0)
            return position.y >= 8 && position.y + item.height <= viewport.height - 8
        }, 1000, item.objectName + " must be fully visible in the viewport")
    }

    function test_keyboard_navigation_scrolls_wallet_form_at_minimum_window_size() {
        const modal = createTemporaryObject(modalComponent, this)
        verify(modal !== null)
        modal.open()
        tryCompare(modal, "opened", true)
        compare(modal.width, 760)
        compare(modal.height, 625)
        mouseClick(findChild(modal, "walletTypeRegular"))
        tryCompare(modal.flow.currentItem, "objectName", "createWalletFormPage")
        tryCompare(modal.flow, "busy", false)
        const form = modal.flow.currentItem
        const name = findChild(form, "createWalletNameInput")
        const password = findChild(form, "createWalletPasswordInput")
        const confirm = findChild(form, "createWalletPasswordRepeatInput")
        const acknowledgement = findChild(form, "createWalletPasswordConfirmToggle")
        mouseClick(name)
        verify(name.activeFocus)
        verifyItemInViewport(name, form.scrollView)
        tabToItem(password, Qt.NoModifier)
        verifyItemInViewport(password, form.scrollView)
        tabToItem(confirm, Qt.NoModifier)
        verifyItemInViewport(confirm, form.scrollView)
        tabToItem(acknowledgement, Qt.NoModifier)
        verifyItemInViewport(acknowledgement, form.scrollView)
        verify(form.scrollView.contentItem.contentY > 0)
        tabToItem(confirm, Qt.ShiftModifier)
        verifyItemInViewport(confirm, form.scrollView)
        tabToItem(password, Qt.ShiftModifier)
        verifyItemInViewport(password, form.scrollView)
        tabToItem(name, Qt.ShiftModifier)
        verifyItemInViewport(name, form.scrollView)
        modal.close()
        tryCompare(modal, "visible", false)
    }

    function test_watch_only_validates_key_and_finishes_on_ready_page() {
        const flow = createFlow()
        findChild(flow, "walletTypeViewOnly").clicked()
        tryVerify(function() { return findChild(flow, "createWalletFormPage") !== null })

        const form = findChild(flow, "createWalletFormPage")
        verify(findChild(form, "onboardingScrollView") !== null)
        compare(form.showBackButton, true)
        compare(form.title, "")
        compare(form.heading, "Watch-only wallet")
        compare(findChild(form, "watchOnlyXpubPasteButton"), null)
        const name = findChild(form, "createWalletNameInput")
        const xpub = findChild(form, "watchOnlyXpubInput")
        const xpubEntry = findChild(form, "createWalletXpubEntry")
        const initialHeight = xpubEntry.height
        xpub.text = "line\nline\nline\nline\nline\nline"
        tryVerify(function() { return xpubEntry.height > initialHeight })
        name.text = "Watch wallet"
        xpub.text = "invalid"
        compare(form.canCreate, false)
        xpub.text = validXpub
        compare(form.canCreate, true)

        findChild(form, "createWalletFormCreateButton").clicked()
        tryVerify(function() { return findChild(flow, "walletCreationReadyPage") !== null })
        const ready = findChild(flow, "walletCreationReadyPage")
        compare(ready.backupRequired, false)
        compare(ready.loadedChildView, null)
        compare(ready.showBackButton, false)
        compare(ready.primaryButton.visible, false)
        compare(ready.secondaryButton, findChild(ready, "createWalletReadyDoneButton"))
        compare(ready.secondaryButton.buttonSize, NeutralButton.Large)
        let finished = false
        flow.finished.connect(function(openActivity) { finished = openActivity })
        findChild(ready, "createWalletReadyDoneButton").clicked()
        compare(finished, true)
    }

    function verifyCursorNavigation(input, viewport) {
        for (const key of [Qt.Key_Home, Qt.Key_End]) {
            keyClick(key, Qt.ControlModifier)
            compare(input.cursorPosition, key === Qt.Key_Home ? 0 : input.length)
            tryVerify(function() {
                const cursor = input.cursorRectangle
                const y = input.mapToItem(viewport, 0, cursor.y).y
                return y >= 0 && y + cursor.height <= viewport.height
            }, 1000, input.objectName + " must keep the caret visible")
        }
    }

    function test_watch_only_keeps_caret_visible_in_long_invalid_key() {
        const flow = createFlow()
        flow.width = 320
        flow.height = 440
        findChild(flow, "walletTypeViewOnly").clicked()
        tryCompare(flow, "busy", false)
        const input = findChild(flow, "watchOnlyXpubInput")
        input.forceActiveFocus(Qt.TabFocusReason)
        input.insert(0, "wsh(sortedmulti(2," + [validXpub, validXpub, validXpub].join(",") + "))")
        verify(findChild(flow, "createWalletXpubEntry").errorText.length > 0)
        verifyItemInViewport(findChild(flow, "createWalletXpubEntryMessage"), flow.currentItem.scrollView)
        verifyCursorNavigation(input, flow.currentItem.scrollView)
    }

    function test_multisig_explains_required_signatures() {
        const flow = createFlow()
        findChild(flow, "walletTypeMultisig").clicked()
        tryVerify(function() { return findChild(flow, "multisigPolicyFooter") !== null })

        const summary = findChild(flow, "multisigPolicyFooter")
        const threshold = findChild(flow, "multisigThreshold")
        const count = findChild(flow, "multisigSignerCount")
        verify(summary.visible)
        compare(summary.text, "Any 2 of the 3 keys can authorize a payment.")
        threshold.text = "1"
        compare(summary.text, "Any one of the 3 keys can authorize a payment.")
        threshold.text = "4"
        verify(!summary.visible)
        count.text = "4"
        verify(summary.visible)
        compare(summary.text, "All 4 keys are required to authorize a payment.")
        count.text = "20"
        verify(summary.visible)
        count.text = "21"
        verify(!summary.visible)
    }

    function test_multisig_rejects_multiple_keys_in_one_field() {
        const flow = createFlow()
        flow.width = 320
        flow.height = 440
        findChild(flow, "walletTypeMultisig").clicked()
        tryCompare(flow, "busy", false)

        const field = findChild(flow, "multisigKeyField0")
        const first = findChild(flow, "multisigKey0")
        const second = findChild(flow, "multisigKey1")
        const last = findChild(flow, "multisigKey2")
        const review = findChild(flow, "multisigBuildButton")
        const key = "[a1b2c3d4/87h/0h/0h]" + validXpub
        const keys = [key, key, key].join("\n")
        first.forceActiveFocus(Qt.TabFocusReason)
        first.insert(0, keys)
        compare(first.text, keys)
        compare(field.errorText, "Enter one public key per field.")
        verify(waitForRendering(flow))
        verify(field.height > flow.currentItem.scrollView.height)
        verifyItemInViewport(findChild(flow, "multisigKeyField0Message"), flow.currentItem.scrollView)
        verifyCursorNavigation(first, flow.currentItem.scrollView)
        compare(second.text, "")
        compare(last.text, "")
        second.text = "second"
        last.text = "third"
        verify(!review.enabled)
        first.undo()
        compare(first.text, "")
        verify(!review.enabled)
        first.text = "first"
        verify(review.enabled)
    }

    function test_multisig_keeps_signers_when_editing_key_count() {
        const flow = createFlow()
        findChild(flow, "walletTypeMultisig").clicked()
        tryCompare(flow, "busy", false)

        const count = findChild(flow, "multisigSignerCount")
        const first = findChild(flow, "multisigKey0")
        const second = findChild(flow, "multisigKey1")
        const last = findChild(flow, "multisigKey2")
        const name = findChild(flow, "multisigName2")
        const review = findChild(flow, "multisigBuildButton")
        first.text = "first"
        second.text = "second"
        last.text = "third"
        name.text = "Carol"
        findChild(flow, "multisigThreshold").text = "1"
        count.text = ""
        count.text = "2"
        verify(!last.visible)
        verify(review.enabled)
        review.clicked()
        tryCompare(flow, "busy", false)
        compare(walletController.lastMultisigKeys, ["first", "second"])
        compare(walletController.lastMultisigThreshold, 1)
        verify(!findChild(flow, "multisigSignerNames").visible)

        flow.goBack()
        tryCompare(flow, "busy", false)
        count.text = "3"
        verify(last.visible)
        compare(first.text, "first")
        compare(second.text, "second")
        compare(last.text, "third")
        compare(name.text, "Carol")
        verify(review.enabled)
    }

    function openMultisigPreview() {
        const flow = createFlow()
        findChild(flow, "walletTypeMultisig").clicked()
        tryCompare(flow, "busy", false)
        for (let i = 0; i < 3; ++i) findChild(flow, "multisigKey" + i).text = "key" + i
        findChild(flow, "multisigBuildButton").clicked()
        tryCompare(flow, "busy", false)
        return flow
    }

    function test_multisig_copy_keeps_buttons_in_place() {
        const flow = openMultisigPreview()
        const copy = findChild(flow, "multisigCopyDescriptorButton")
        const create = findChild(flow, "multisigWatchOnlyButton")
        const geometry = button => button.mapToItem(flow, 0, 0, button.width, button.height)
        const scale = Theme.textScale
        try {
            Theme.textScale = 1.3
            for (const width of [452, 720]) {
                tryCompare(copy, "text", "Copy descriptor")
                flow.width = width
                verify(waitForRendering(flow))
                const copyRect = geometry(copy)
                const createRect = geometry(create)
                Clipboard.setText("")
                mouseClick(copy)
                verify(waitForRendering(flow))
                compare(copy.text, "Copied")
                compare(Clipboard.text(), findChild(flow, "multisigDescriptor").text)
                compare(geometry(copy), copyRect)
                compare(geometry(create), createRect)
            }

            create.clicked()
            tryCompare(copy, "visible", false)
            compare(copy.text, "Copy descriptor")
            flow.goBack()
            tryCompare(copy, "visible", true)
            compare(copy.text, "Copy descriptor")
        } finally {
            Theme.textScale = scale
        }
    }

    function test_multisig_requires_confirmation_each_time() {
        const flow = openMultisigPreview()
        const preview = flow.currentItem
        for (let i = 0; i < 2; ++i) {
            findChild(preview, "multisigWatchOnlyButton").clicked()
            tryCompare(flow, "busy", false)
            const form = flow.currentItem
            compare(form.multisigDescriptor, preview.descriptor)
            verify(!findChild(form, "watchOnlyXpubInput").visible)
            const confirm = findChild(form, "multisigSignersConfirmed")
            verify(!confirm.checked)
            findChild(form, "createWalletNameInput").text = "Coordinator"
            verify(!form.canCreate)
            mouseClick(confirm)
            verify(form.canCreate)
            flow.goBack()
            tryCompare(flow, "busy", false)
            compare(flow.currentItem, preview)
        }
    }

    function test_external_signer_uses_onboarding_form_and_ready_page() {
        walletController.canCreateExternalSignerWallet = true
        walletController.externalSignerName = "trezor_t"
        walletController.suggestedExternalSignerWalletName = "trezor_t2"
        const flow = createFlow()
        findChild(flow, "walletTypeExternalSigner").clicked()
        tryVerify(function() { return findChild(flow, "externalSignerWalletFormPage") !== null })

        const form = findChild(flow, "externalSignerWalletFormPage")
        compare(form.heading, "External signer wallet")
        compare(form.subheading, "Connected signer: trezor_t")
        compare(form.title, "")
        compare(findChild(form, "externalWalletNameInput").text, "trezor_t2")
        compare(form.primaryButton, findChild(form, "createExternalWalletButton"))
        compare(form.primaryButton.enabled, true)
        form.primaryButton.clicked()

        tryVerify(function() { return findChild(flow, "externalWalletCreatedPage") !== null })
        const ready = findChild(flow, "externalWalletCreatedPage")
        verify(findChild(ready, "externalWalletSuccessBadge") !== null)
        compare(ready.showBackButton, false)
        compare(ready.primaryButton.visible, false)
        compare(ready.secondaryButton.buttonSize, NeutralButton.Large)
        let finished = false
        flow.finished.connect(function(openActivity) { finished = openActivity })
        findChild(ready, "externalWalletCreatedDoneButton").clicked()
        compare(finished, true)
    }

    function test_wallet_form_tab_order_data() {
        return [
            { tag: "encrypted", encrypted: true },
            { tag: "unencrypted", encrypted: false }
        ]
    }

    function test_wallet_form_tab_order(data) {
        const modal = createTemporaryObject(modalComponent, this)
        modal.open()
        tryCompare(modal, "opened", true)
        findChild(modal, "walletTypeRegular").clicked()
        tryCompare(modal.flow.currentItem, "objectName", "createWalletFormPage")
        tryCompare(modal.flow, "busy", false)
        const form = modal.flow.currentItem
        const name = findChild(form, "createWalletNameInput")
        name.text = "Keyboard wallet"
        findChild(form, "createWalletEncryptCheckBox").checked = data.encrypted
        if (data.encrypted) {
            findChild(form, "createWalletPasswordInput").text = "correct horse battery staple"
            findChild(form, "createWalletPasswordRepeatInput").text = "correct horse battery staple"
            findChild(form, "createWalletPasswordConfirmToggle").checked = true
        } else {
            findChild(form, "createWalletUnencryptedConfirmToggle").checked = true
        }
        verify(form.primaryButton.enabled)
        const back = findChild(modal.flow.navigationBar, "onboardingBackButton")
        const order = []
        let item = back
        do {
            order.push(item)
            item = item.nextItemInFocusChain(true)
        } while (item !== back && order.length < 100)
        const expected = [back, findChild(modal.flow.navigationBar, "onboardingCloseButton"),
                          name, findChild(form, "createWalletEncryptCheckBox")]
        if (data.encrypted) {
            expected.push(findChild(form, "createWalletPasswordInput"),
                          findChild(form, "createWalletPasswordRepeatInput"),
                          findChild(form, "createWalletPasswordConfirmToggle"))
        } else {
            expected.push(findChild(form, "createWalletUnencryptedConfirmToggle"))
        }
        expected.push(form.primaryButton)
        let previous = -1
        for (const control of expected) {
            const position = order.indexOf(control)
            verify(position > previous, control.objectName + " must follow the previous control")
            previous = position
        }
        modal.close()
        tryCompare(modal, "visible", false)
    }

    function test_regular_requires_acknowledgement_and_warns_for_unencrypted_creation() {
        const flow = createFlow()
        findChild(flow, "walletTypeRegular").clicked()
        tryVerify(function() { return findChild(flow, "createWalletFormPage") !== null })
        const form = findChild(flow, "createWalletFormPage")
        verify(form.scrollView.contentHeight > form.scrollView.height)
        const create = findChild(form, "createWalletFormCreateButton")
        const encrypt = findChild(form, "createWalletEncryptCheckBox")
        const password = findChild(form, "createWalletPasswordInput")
        const confirm = findChild(form, "createWalletPasswordRepeatInput")
        const warning = findChild(form, "createWalletUnencryptedWarning")
        const acknowledgement = findChild(form, "createWalletPasswordConfirmToggle")
        const unencryptedAcknowledgement = findChild(form, "createWalletUnencryptedConfirmToggle")

        compare(encrypt.checked, true)
        compare(form.title, "")
        compare(unencryptedAcknowledgement.visible, false)
        compare(form.heading, "Single-key wallet")
        compare(findChild(form, "createWalletNameEntry").supportingText,
            "You cannot change this later.")
        compare(encrypt.text, "Encrypt this wallet with a strong password.")
        compare(acknowledgement.checked, false)
        findChild(form, "createWalletNameInput").text = "Regular wallet"
        password.text = "correct horse battery staple"
        confirm.text = "different"
        compare(form.canCreate, false)
        confirm.text = password.text
        compare(form.canCreate, false)
        acknowledgement.toggle()
        compare(acknowledgement.checked, true)
        compare(form.canCreate, true)
        encrypt.checked = false
        compare(acknowledgement.checked, false)
        compare(unencryptedAcknowledgement.visible, true)
        compare(unencryptedAcknowledgement.checked, false)
        compare(form.canCreate, false)
        compare(create.enabled, false)
        unencryptedAcknowledgement.toggle()
        compare(unencryptedAcknowledgement.checked, true)
        compare(form.canCreate, true)
        encrypt.checked = true
        encrypt.checked = false
        compare(unencryptedAcknowledgement.checked, false)
        compare(form.canCreate, false)
        unencryptedAcknowledgement.toggle()
        create.clicked()
        verify(warning.message.indexOf("won't be able to set a password later") !== -1)
        compare(warning.visibleActions[1].role, 0)
        warning.close()
        warning.visibleActions[1].triggered()
        tryVerify(function() { return findChild(flow, "walletCreationReadyPage") !== null })
        const ready = findChild(flow, "walletCreationReadyPage")
        compare(ready.watchOnly, false)
        compare(ready.backupRequired, true)
        compare(ready.encryptedWallet, false)
    }

    function test_encrypted_ready_keeps_password_backup_guidance() {
        const flow = createFlow()
        findChild(flow, "walletTypeRegular").clicked()
        tryVerify(function() { return findChild(flow, "createWalletFormPage") !== null })
        const form = findChild(flow, "createWalletFormPage")
        findChild(form, "createWalletNameInput").text = "Encrypted wallet"
        findChild(form, "createWalletPasswordInput").text = "correct horse battery staple"
        findChild(form, "createWalletPasswordRepeatInput").text = "correct horse battery staple"
        compare(form.canCreate, false)
        findChild(form, "createWalletPasswordConfirmToggle").toggle()
        compare(form.canCreate, true)
        let warningOpened = false
        const warning = findChild(form, "createWalletUnencryptedWarning")
        warning.visibleChanged.connect(function() {
            if (warning.visible) warningOpened = true
        })
        findChild(form, "createWalletFormCreateButton").clicked()
        tryVerify(function() { return findChild(flow, "walletCreationReadyPage") !== null })
        compare(warningOpened, false)
        const ready = findChild(flow, "walletCreationReadyPage")
        compare(ready.encryptedWallet, true)
        verify(findChild(ready, "walletCreationBackupSection").description.indexOf("password") !== -1)
    }

    function test_import_choice_uses_onboarding_error_and_complete_pages() {
        const flow = createFlow()
        flow.importingWallet = true
        walletController.walletLoadError = "Data is not in recognized format."
        tryVerify(function() { return findChild(flow, "walletImportErrorPage") !== null })
        const errorPage = findChild(flow, "walletImportErrorPage")
        compare(findChild(errorPage, "importWalletErrorView").visible, true)
        compare(findChild(errorPage, "importWalletErrorTitle").text,
            walletController.walletImportErrorTitle)
        compare(findChild(errorPage, "importWalletErrorDescription").text,
            walletController.walletImportErrorDescription)

        walletController.lastImportedWalletName = "Imported wallet"
        walletController.lastImportedWalletKeyScheme = "Single-key"
        findChild(flow, "importWalletPathField").text = "/tmp/test-wallet.bak"
        findChild(errorPage, "importWalletChooseAnotherFileButton").clicked()
        tryVerify(function() { return findChild(flow, "importWalletSuccessPage") !== null })
        const complete = findChild(flow, "importWalletSuccessPage")
        compare(complete.heading, "Import complete")
        verify(findChild(complete, "importWalletSuccessBadge") !== null)
        const infoSection = findChild(complete, "importWalletInfoSection")
        compare(infoSection.showBackground, true)
        compare(infoSection.surfaceLevel, 1)
        compare(findChild(complete, "importWalletSuccessWalletName").text, "Imported wallet")
        compare(findChild(complete, "importWalletSuccessKeyScheme").text, "Single-key")
        compare(complete.primaryButton.visible, false)
        compare(complete.secondaryButton.buttonSize, NeutralButton.Large)
        let finished = false
        flow.finished.connect(function(openActivity) { finished = openActivity })
        findChild(complete, "importWalletSuccessOverviewButton").clicked()
        compare(finished, true)
    }

    function createEncryptedWallet(flow) {
        findChild(flow, "walletTypeRegular").clicked()
        tryVerify(function() { return findChild(flow, "createWalletFormPage") !== null })
        const form = findChild(flow, "createWalletFormPage")
        findChild(form, "createWalletNameInput").text = "Created wallet"
        findChild(form, "createWalletPasswordInput").text = "correct horse battery staple"
        findChild(form, "createWalletPasswordRepeatInput").text = "correct horse battery staple"
        findChild(form, "createWalletPasswordConfirmToggle").toggle()
        findChild(form, "createWalletFormCreateButton").clicked()
        tryVerify(function() { return findChild(flow, "walletCreationReadyPage") !== null })
        return findChild(flow, "walletCreationReadyPage")
    }

    // The completion page acts on the wallet it announces, not on whichever
    // wallet another action selected meanwhile.
    function test_completion_acts_on_the_created_wallet() {
        walletController.setOpenWallets([testWalletModel, testSecondWalletModel])
        walletController.setSelectedWalletObject(testWalletModel)
        walletController.openedWallet = testSecondWalletModel
        try {
            const flow = createFlow()
            const ready = createEncryptedWallet(flow)
            compare(flow.completedWallet, testSecondWalletModel)
            compare(ready.wallet, testSecondWalletModel)

            findChild(ready, "createWalletBackupViewFileButton").clicked()
            compare(walletController.lastLocationWallet, testSecondWalletModel)

            let finishedWallet = null
            flow.finished.connect(function(openActivity, wallet) { if (openActivity) finishedWallet = wallet })
            findChild(ready, "createWalletReadyDoneButton").clicked()
            compare(finishedWallet, testSecondWalletModel)
        } finally {
            walletController.setOpenWallets([testWalletModel])
        }
    }

    function test_completion_closes_when_its_wallet_closes() {
        walletController.setOpenWallets([testWalletModel, testSecondWalletModel])
        walletController.openedWallet = testSecondWalletModel
        try {
            let flow = createFlow()
            createEncryptedWallet(flow)
            let closed = false
            flow.finished.connect(function(openActivity, wallet) { closed = !openActivity && wallet === null })
            walletController.setOpenWallets([testWalletModel])
            verify(closed)

            walletController.setOpenWallets([testWalletModel, testSecondWalletModel])
            flow = createFlow()
            flow.importingWallet = true
            walletController.importWallet("/tmp/imported.bak")
            tryVerify(function() { return findChild(flow, "importWalletSuccessPage") !== null })
            closed = false
            flow.finished.connect(function(openActivity, wallet) { closed = !openActivity && wallet === null })
            testSecondWalletModel.available = false
            verify(closed)
        } finally {
            testSecondWalletModel.available = true
            walletController.setOpenWallets([testWalletModel])
        }
    }

    function test_import_choice_uses_selected_file() {
        const flow = createFlow()
        findChild(flow, "importWalletPathField").text = "/tmp/test-wallet.bak"
        findChild(flow, "walletTypeImport").clicked()
        tryVerify(function() { return findChild(flow, "importWalletSuccessPage") !== null })
        compare(findChild(flow, "importWalletPathField").text, "")
        compare(findChild(flow, "walletImportErrorPage"), null)
        compare(flow.importingWallet, false)
    }

    function test_import_file_dialog_selection_imports_file() {
        const flow = createFlow()
        const dialog = findChild(flow, "walletImportFileDialog")
        verify(dialog !== null)
        findChild(flow, "walletTypeImport").clicked()
        compare(dialog.openCalls, 1)
        dialog.selectAndAccept("file:///tmp/test-wallet.bak")
        tryVerify(function() { return findChild(flow, "importWalletSuccessPage") !== null })
        compare(findChild(flow, "walletImportErrorPage"), null)
        compare(flow.importingWallet, false)
    }

    function test_import_file_dialog_rejection_keeps_wallet_types() {
        const flow = createFlow()
        const dialog = findChild(flow, "walletImportFileDialog")
        verify(dialog !== null)
        verify(dialog.selectedFile !== undefined)
        compare(dialog.nameFilters.length, 2)
        dialog.rejected()
        compare(flow.depth, 1)
        compare(flow.currentItem.objectName, "walletCreationTypePage")
        compare(flow.importingWallet, false)
        compare(findChild(flow, "walletImportErrorPage"), null)
    }

    function test_import_file_dialog_acceptance_without_selection_does_not_import() {
        const flow = createFlow()
        const dialog = findChild(flow, "walletImportFileDialog")
        verify(dialog !== null)
        compare(dialog.selectedFile.toString(), "")
        dialog.accepted()
        compare(flow.depth, 1)
        compare(flow.currentItem.objectName, "walletCreationTypePage")
        compare(flow.importingWallet, false)
        compare(findChild(flow, "importWalletSuccessPage"), null)
    }
}
