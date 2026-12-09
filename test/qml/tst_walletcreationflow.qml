// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtTest 1.2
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
        }, 1000, "Focused control and its focus outline must be visible")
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
        const highlighter = findChild(form, "watchOnlyImportHighlighter")
        verify(highlighter.textDocument !== null)
        compare(highlighter.errorLine, -1)
        xpub.text = "invalid"
        compare(form.canCreate, false)
        compare(xpubEntry.errorText, "Enter descriptors, or an extended public key (xpub).")
        xpub.text = validXpub
        compare(xpubEntry.errorText, "")
        compare(xpubEntry.supportingText, "Extended key. Choose its address type below.")
        compare(findChild(form, "watchOnlyImportRows").visible, false)
        verify(findChild(form, "watchOnlyAddressType").visible)
        const birthDate = findChild(form, "watchOnlyBirthDate")
        verify(birthDate.visible)
        findChild(form, "watchOnlyBirth_year").clicked()
        compare(form.canCreate, false)
        const taproot = findChild(form, "watchOnlyAddressType_bech32m")
        taproot.clicked()
        compare(findChild(form, "watchOnlyAddressType_bech32m"), taproot)
        verify(taproot.checked)
        verify(xpubEntry.supportingText.indexOf("Bech32m (Taproot)") >= 0)
        compare(form.canCreate, true)

        xpub.text = " " + validXpub + "\n"
        compare(form.canCreate, true)
        const otherXpub = "xpub" + validXpub.slice(5) + "A"
        xpub.text = otherXpub
        compare(form.canCreate, false)
        verify(!findChild(form, "watchOnlyAddressType_bech32m").checked)
        verify(!findChild(form, "watchOnlyBirth_year").checked)
        xpub.text = validXpub
        findChild(form, "watchOnlyBirth_year").clicked()
        findChild(form, "watchOnlyAddressType_bech32m").clicked()
        compare(form.canCreate, true)

        const before = Math.floor(Date.now() / 1000)
        findChild(form, "createWalletFormCreateButton").clicked()
        compare(walletController.lastWatchOnlyImport(), validXpub)
        compare(walletController.lastWatchOnlyAddressType(), "bech32m")
        const birthTime = walletController.lastWatchOnlyBirthTime()
        verify(birthTime <= before - 366 * 86400 + 1 && birthTime >= before - 366 * 86400 - 5)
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

    function test_watch_only_descriptor_json_keeps_its_dates() {
        const flow = createFlow()
        findChild(flow, "walletTypeViewOnly").clicked()
        tryVerify(function() { return findChild(flow, "createWalletFormPage") !== null })
        const form = findChild(flow, "createWalletFormPage")
        findChild(form, "createWalletNameInput").text = "Imported"
        const json = '{"wallet_name": "hot", "descriptors": []}'
        findChild(form, "watchOnlyXpubInput").text = json
        const entry = findChild(form, "createWalletXpubEntry")
        verify(entry.supportingText.indexOf("4 descriptors") === 0)
        verify(entry.supportingText.indexOf("Created ") > 0)
        verify(findChild(form, "watchOnlyImportRows").visible)
        tryVerify(function() { return findChild(form, "watchOnlyImportRow_1") !== null })
        const segwitRow = findChild(form, "watchOnlyImportRow_0")
        compare(findChild(segwitRow, "watchOnlyImportRowCoverage").text, "receive and change")
        compare(findChild(segwitRow, "watchOnlyImportRowInactive").visible, false)
        compare(findChild(segwitRow, "watchOnlyImportRowCreated").text, "")
        const segwitCoverage = findChild(segwitRow, "watchOnlyImportRowCoverage")
        const taprootCoverage = findChild(findChild(form, "watchOnlyImportRow_1"), "watchOnlyImportRowCoverage")
        compare(segwitCoverage.mapToItem(form, 0, 0).x, taprootCoverage.mapToItem(form, 0, 0).x)
        compare(segwitCoverage.width, taprootCoverage.width)
        const taprootRow = findChild(form, "watchOnlyImportRow_1")
        compare(findChild(taprootRow, "watchOnlyImportRowCoverage").text, "receive")
        verify(findChild(taprootRow, "watchOnlyImportRowInactive").visible)
        verify(findChild(taprootRow, "watchOnlyImportRowCreated").text.indexOf("created ") === 0)
        compare(findChild(form, "watchOnlyBirthDate").visible, false)
        compare(form.canCreate, true)

        findChild(form, "createWalletFormCreateButton").clicked()
        compare(walletController.lastWatchOnlyImport(), json)
        compare(walletController.lastWatchOnlyBirthTime(), -1)
        compare(walletController.lastWatchOnlyAddressType(), "")
        compare(findChild(form, "watchOnlyAddressType").visible, false)
    }

    function openWatchOnlyForm(flow) {
        if (!flow) flow = createFlow()
        findChild(flow, "walletTypeViewOnly").clicked()
        tryVerify(function() { return findChild(flow, "createWalletFormPage") !== null })
        return findChild(flow, "createWalletFormPage")
    }

    function test_watch_only_birth_dates_follow_the_oldest_block() {
        const day = 24 * 60 * 60
        const kept = Math.floor(Date.now() / 1000) - 7 * day
        walletController.importHistoryStart = kept
        const form = openWatchOnlyForm()
        findChild(form, "createWalletNameInput").text = "Watch wallet"
        findChild(form, "watchOnlyXpubInput").text = validXpub
        verify(walletController.refreshImportHistoryStartCalls > 0)
        findChild(form, "watchOnlyAddressType_bech32").clicked()
        for (const choice of ["month", "year", "unknown"]) {
            const option = findChild(form, "watchOnlyBirth_" + choice)
            compare(option.enabled, false, choice)
            verify(option.description.indexOf("doesn't have the blocks") >= 0, choice)
        }
        const since = findChild(form, "watchOnlyBirth_kept")
        verify(since.enabled)
        verify(since.text.indexOf("Since ") === 0)
        tryVerify(function() { return since.y < findChild(form, "watchOnlyBirth_month").y })
        findChild(form, "watchOnlyBirth_month").clicked()
        compare(form.canCreate, false)
        since.clicked()
        compare(form.canCreate, true)
        findChild(form, "createWalletFormCreateButton").clicked()
        compare(walletController.lastWatchOnlyBirthTime(), kept)
    }

    function test_watch_only_birth_dates_keep_what_the_node_has() {
        const day = 24 * 60 * 60
        walletController.importHistoryStart = Math.floor(Date.now() / 1000) - 200 * day
        const form = openWatchOnlyForm()
        findChild(form, "watchOnlyXpubInput").text = validXpub
        verify(findChild(form, "watchOnlyBirth_month").enabled)
        verify(!findChild(form, "watchOnlyBirth_year").enabled)
        verify(!findChild(form, "watchOnlyBirth_unknown").enabled)
        const since = findChild(form, "watchOnlyBirth_kept")
        tryVerify(function() {
            return since.y > findChild(form, "watchOnlyBirth_month").y && since.y < findChild(form, "watchOnlyBirth_year").y
        })

        walletController.importHistoryStart = -1
        tryCompare(findChild(form, "watchOnlyBirth_unknown"), "enabled", true)
        compare(findChild(form, "watchOnlyBirth_kept"), null)
    }

    function test_watch_only_rows_never_elide_keys_away() {
        const scale = Theme.textScale
        try {
            const flow = createFlow()
            const form = openWatchOnlyForm(flow)
            findChild(form, "watchOnlyXpubInput").text = '{"descriptors": []}'
            tryVerify(function() { return findChild(form, "watchOnlyImportRow_1") !== null })
            const rows = findChild(form, "watchOnlyImportRows")
            const row = findChild(form, "watchOnlyImportRow_0")
            const inlineKey = findChild(row, "watchOnlyImportRowKey")
            const keyLine = findChild(row, "watchOnlyImportRowKeyLine")
            tryVerify(function() { return rows.width > 0 })
            compare(inlineKey.visible, !rows.keysOnOwnLine)
            compare(keyLine.visible, rows.keysOnOwnLine)
            tryCompare(rows.keysOnOwnLine ? keyLine : inlineKey, "truncated", false)

            Theme.textScale = Theme.textScales[Theme.textScales.length - 1]
            flow.width = 480
            tryCompare(rows, "keysOnOwnLine", true)
            verify(keyLine.visible)
            compare(inlineKey.visible, false)
            compare(keyLine.text, "[d34db33f/84h/0h/0h]")
            tryCompare(keyLine, "truncated", false)
            verify(keyLine.mapToItem(row, 0, 0).y > findChild(row, "watchOnlyImportRowCoverage").mapToItem(row, 0, 0).y)
        } finally {
            Theme.textScale = scale
        }
    }

    function test_watch_only_import_shows_progress_and_can_be_cancelled() {
        walletController.holdWatchOnlyImport = true
        const flow = createFlow()
        findChild(flow, "walletTypeViewOnly").clicked()
        tryVerify(function() { return findChild(flow, "createWalletFormPage") !== null })
        const form = findChild(flow, "createWalletFormPage")
        findChild(form, "createWalletNameInput").text = "Imported"
        findChild(form, "watchOnlyXpubInput").text = '{"wallet_name": "hot", "descriptors": []}'
        const cancel = findChild(form, "createWalletFormCancelImportButton")
        verify(!cancel.visible)
        findChild(form, "createWalletFormCreateButton").clicked()

        const note = findChild(form, "watchOnlyScanNote")
        verify(note.visible)
        verify(note.text.indexOf("This can take a while") > 0)
        walletController.importProgress = 42
        verify(note.text.indexOf("42% done") > 0)
        verify(cancel.visible)
        verify(!form.showBackButton)
        verify(!findChild(form, "watchOnlyXpubInput").enabled)
        verify(!findChild(form, "createWalletNameInput").enabled)
        cancel.clicked()
        compare(walletController.cancelImportCalls, 1)
        tryCompare(form, "creating", false)
        verify(!cancel.visible)
        verify(!note.visible)
        compare(findChild(form, "createWalletFormErrorText").text, "The import was cancelled, and its wallet was deleted.")
        verify(form.showBackButton)
        verify(findChild(form, "watchOnlyXpubInput").enabled)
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
