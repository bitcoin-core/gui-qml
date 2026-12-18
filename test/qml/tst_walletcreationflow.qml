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
        BuildInfo.externalSignerSupported = true
        externalSignerModel.reset()
        walletController.reset()
        walletController.initialized = true
    }

    // The signer state after checking a working signer command.
    function setSignerResponding(signerName) {
        externalSignerModel.savedPath = "/usr/local/bin/hwi"
        externalSignerModel.draftPath = "/usr/local/bin/hwi"
        externalSignerModel.status = signerName.length > 0 ? ExternalSignerModel.Ready : ExternalSignerModel.NoDevice
        externalSignerModel.deviceName = signerName
        externalSignerModel.suggestedWalletName = signerName.length > 0 ? signerName : "external_signer"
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

    function test_external_signer_uses_onboarding_form_and_ready_page() {
        setSignerResponding("trezor_t")
        externalSignerModel.suggestedWalletName = "trezor_t2"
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
        compare(form.secondaryButtonText, "")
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

    // With nothing set up, External signer is still offered and starts with
    // HWI setup, which continues into naming once a device is found.
    function test_external_signer_without_path_starts_with_hwi_setup() {
        const flow = createFlow()
        const typeRow = findChild(flow, "walletTypeExternalSigner")
        compare(typeRow.visible, true)
        compare(typeRow.title, "External signer")
        typeRow.clicked()
        tryVerify(function() { return findChild(flow, "externalSignerSetupPage") !== null })

        const setup = findChild(flow, "externalSignerSetupPage")
        compare(setup.heading, "Set up HWI")
        compare(setup.showBackButton, true)
        // The links are inside their sentences and reachable from the keyboard.
        const releasesLink = findChild(setup, "externalSignerSetupReleasesLink")
        const guideLink = findChild(setup, "externalSignerSetupGuideLink")
        // A link at the end takes the sentence's period, so its icon comes last.
        compare(releasesLink.sentence, "Download HWI for your operating system from its %1")
        compare(releasesLink.linkText, "releases page.")
        compare(releasesLink.link.toString(), "https://github.com/bitcoin-core/HWI/releases")
        compare(guideLink.sentence, "Need help? Follow the %1")
        compare(guideLink.linkText, "HWI setup guide.")
        compare(guideLink.link.toString(), "https://github.com/bitcoin-core/HWI#readme")
        compare(findChild(setup, "externalSignerSetupStepsTitle").text, "Install HWI")
        compare(releasesLink.activeFocusOnTab, true)
        compare(releasesLink.Accessible.role, Accessible.Link)
        compare(releasesLink.Accessible.name, "releases page")
        compare(setup.subheading, "HWI (Hardware Wallet Interface) lets Bitcoin Core communicate with your hardware wallet.")
        const warning = findChild(setup, "externalSignerSetupDownloadWarning")
        compare(warning.text,
                "Only use HWI from its official releases page. A modified executable can steal your coins.")
        // The RPC console's banner for the same risk, closed the same way.
        compare(warning.tone, ToastBanner.Error)
        compare(warning.showsCloseButton, true)
        compare(warning.shown, true)
        findChild(setup, "externalSignerSetupDownloadWarningCloseButton").clicked()
        tryCompare(warning, "visible", false)
        verify(findChild(setup, "externalSignerSetupBrowseButton") !== null)
        const pathSection = findChild(setup, "externalSignerSetupPathSection")
        compare(pathSection.title, "Signer executable")
        compare(findChild(setup, "externalSignerSetupPathDialog").title, "Select signer executable")
        // The placeholder is an example path, not an instruction.
        verify(findChild(setup, "externalSignerSetupPathInput").placeholderText.indexOf("hwi") >= 0)
        // The card sits one level up on the dialog's surface.
        compare(pathSection.surfaceLevel, setup.surfaceLevel)
        compare(findChild(setup, "externalSignerSetupCheckDeviceButton"), null)
        compare(findChild(setup, "externalSignerSetupCommandRow").value, "Not set")
        compare(findChild(setup, "externalSignerSetupDeviceRow").visible, false)
        compare(setup.primaryButton, findChild(setup, "externalSignerSetupContinueButton"))
        compare(setup.primaryButton.enabled, false)

        const pathField = findChild(setup, "externalSignerSetupPathInput")
        const commandRow = findChild(setup, "externalSignerSetupCommandRow")
        const checks = externalSignerModel.checkCalls
        // Typing goes to the shared model, which reports the path as unchecked.
        pathField.text = "/opt/hwi/hwi"
        compare(externalSignerModel.draftPath, "/opt/hwi/hwi")
        externalSignerModel.status = ExternalSignerModel.NotChecked
        compare(commandRow.value, "Not checked")
        // Leaving the field checks nothing; that takes the button.
        pathField.editingFinished()
        compare(externalSignerModel.checkCalls, checks)
        compare(setup.primaryButton.text, "Check device")
        compare(setup.primaryButton.enabled, true)
        externalSignerModel.holdChecks = true
        setup.primaryButton.clicked()
        compare(externalSignerModel.checkCalls, checks + 1)
        // The check shows that it runs until its result is in.
        compare(pathSection.checking, true)
        compare(commandRow.value, "Checking…")
        compare(setup.primaryButton.text, "Checking…")
        compare(setup.primaryButton.enabled, false)

        // HWI works but no device is connected yet.
        externalSignerModel.status = ExternalSignerModel.NoDevice
        externalSignerModel.finishCheckForTest()
        compare(pathSection.checking, false)
        compare(findChild(flow, "externalSignerWalletFormPage"), null)
        compare(commandRow.value, "Responding")
        compare(findChild(setup, "externalSignerSetupDeviceRow").value, "None found")
        compare(setup.primaryButton.text, "Check again")

        // The device turns up while the next check runs. That click only
        // checks; continuing takes another one.
        setup.primaryButton.clicked()
        externalSignerModel.status = ExternalSignerModel.Ready
        externalSignerModel.deviceName = "trezor_t"
        externalSignerModel.suggestedWalletName = "trezor_t"
        compare(setup.primaryButton.text, "Checking…")
        compare(findChild(setup, "externalSignerSetupDeviceRow").visible, false)
        externalSignerModel.finishCheckForTest()
        compare(findChild(flow, "externalSignerWalletFormPage"), null)
        compare(findChild(setup, "externalSignerSetupDeviceRow").value, "trezor_t")
        compare(setup.primaryButton.text, "Use this device")
        setup.primaryButton.clicked()
        tryVerify(function() { return findChild(flow, "externalSignerWalletFormPage") !== null })
        const form = findChild(flow, "externalSignerWalletFormPage")
        compare(findChild(form, "externalWalletNameInput").text, "trezor_t")
        compare(form.primaryButton.enabled, true)
        // Back already returns to setup, so the form doesn't offer a second
        // way there.
        compare(form.canChangeSigner, false)
        compare(findChild(form, "externalWalletChangeSignerButton").visible, false)
    }

    // The HWI links confirm before opening the browser, like every external link.
    function test_hwi_setup_links_confirm_before_opening() {
        const flow = createFlow()
        findChild(flow, "walletTypeExternalSigner").clicked()
        tryVerify(function() { return findChild(flow, "externalSignerSetupPage") !== null })
        const setup = findChild(flow, "externalSignerSetupPage")
        const popup = findChild(setup, "externalSignerSetupLinkPopup")
        verify(popup !== null)

        findChild(setup, "externalSignerSetupReleasesLink").linkActivated("https://github.com/bitcoin-core/HWI/releases")
        tryCompare(popup, "opened", true)
        compare(popup.link, "https://github.com/bitcoin-core/HWI/releases")
        popup.close()
        tryCompare(popup, "opened", false)

        // The keyboard opens the same link from the focused sentence.
        const guideLink = findChild(setup, "externalSignerSetupGuideLink")
        guideLink.forceActiveFocus()
        keyClick(Qt.Key_Return)
        tryCompare(popup, "opened", true)
        compare(popup.link, "https://github.com/bitcoin-core/HWI#readme")
        popup.close()
        tryCompare(popup, "opened", false)
    }

    // A saved path whose command does not respond is corrected in the flow.
    function test_external_signer_broken_path_opens_setup_with_its_error() {
        externalSignerModel.savedPath = "/usr/local/bin/hwi"
        externalSignerModel.status = ExternalSignerModel.NotResponding
        externalSignerModel.error = "The signer command did not return valid output. Check that the path is correct."
        const flow = createFlow()
        findChild(flow, "walletTypeExternalSigner").clicked()
        tryVerify(function() { return findChild(flow, "externalSignerSetupPage") !== null })
        // Choosing the type checks the saved path, not an unsaved edit.
        compare(externalSignerModel.revertCalls, 1)
        compare(externalSignerModel.checkCalls, 1)

        const setup = findChild(flow, "externalSignerSetupPage")
        compare(findChild(setup, "externalSignerSetupPathInput").text, "/usr/local/bin/hwi")
        const commandRow = findChild(setup, "externalSignerSetupCommandRow")
        compare(commandRow.value, "Not responding")
        compare(commandRow.errorText, externalSignerModel.error)
        compare(findChild(setup, "externalSignerSetupDeviceRow").visible, false)
        compare(setup.primaryButton.text, "Check device")
    }

    // A path set on the command line can't be changed in setup, but the step
    // can still check it again instead of only being left.
    function test_external_signer_command_line_path_can_be_checked_in_setup() {
        externalSignerModel.setCommandLinePathForTest("/usr/local/bin/hwi")
        externalSignerModel.status = ExternalSignerModel.NotResponding
        externalSignerModel.error = "The signer command did not return valid output. Check that the path is correct."
        const flow = createFlow()
        findChild(flow, "walletTypeExternalSigner").clicked()
        tryVerify(function() { return findChild(flow, "externalSignerSetupPage") !== null })

        const setup = findChild(flow, "externalSignerSetupPage")
        const checks = externalSignerModel.checkCalls
        compare(findChild(setup, "externalSignerSetupPathRow").enabled, false)
        compare(setup.primaryButton.text, "Check device")
        compare(setup.primaryButton.enabled, true)

        setup.primaryButton.clicked()
        compare(externalSignerModel.checkCalls, checks + 1)
        compare(externalSignerModel.draftPath, "/usr/local/bin/hwi")
    }

    // A working command skips setup. Without a device the form can check
    // again, and a device found that way names the wallet.
    function test_external_signer_responding_without_device_checks_again_on_form() {
        setSignerResponding("")
        // Opening Add wallet checks nothing; choosing the type checks once,
        // and the form it opens doesn't check again.
        const checks = externalSignerModel.checkCalls
        const flow = createFlow()
        compare(externalSignerModel.checkCalls, checks)
        findChild(flow, "walletTypeExternalSigner").clicked()
        tryVerify(function() { return findChild(flow, "externalSignerWalletFormPage") !== null })
        compare(externalSignerModel.checkCalls, checks + 1)
        compare(findChild(flow, "externalSignerSetupPage"), null)

        const form = findChild(flow, "externalSignerWalletFormPage")
        compare(form.subheading, "Connect and unlock your device, then check again.")
        compare(form.primaryButton.enabled, false)
        compare(form.secondaryButton, findChild(form, "externalWalletCheckAgainButton"))
        compare(form.secondaryButton.text, "Check again")

        externalSignerModel.holdChecks = true
        form.secondaryButton.clicked()
        // The subheading says a check runs; the button is gone meanwhile.
        compare(form.subheading, "Checking your signer…")
        compare(form.secondaryButtonText, "")
        externalSignerModel.status = ExternalSignerModel.Ready
        externalSignerModel.deviceName = "Coldcard Mk4"
        externalSignerModel.suggestedWalletName = "Coldcard_Mk4"
        compare(form.primaryButton.enabled, false)
        externalSignerModel.finishCheckForTest()
        compare(form.checking, false)
        compare(externalSignerModel.checkCalls, checks + 2)
        compare(form.subheading, "Connected signer: Coldcard Mk4")
        compare(findChild(form, "externalWalletNameInput").text, "Coldcard_Mk4")
        compare(form.primaryButton.enabled, true)
        // With a usable device there is nothing left to check.
        compare(form.secondaryButtonText, "")
    }

    // A slow signer doesn't hold the wizard on the wallet types: the form
    // opens at once and says the signer is being checked.
    function test_external_signer_form_opens_while_the_signer_is_checked() {
        setSignerResponding("Coldcard Mk4")
        externalSignerModel.holdChecks = true
        const flow = createFlow()
        findChild(flow, "walletTypeExternalSigner").clicked()
        tryVerify(function() { return findChild(flow, "externalSignerWalletFormPage") !== null })
        compare(externalSignerModel.checkCalls, 1)
        const form = findChild(flow, "externalSignerWalletFormPage")
        compare(form.heading, "External signer wallet")
        compare(form.subheading, "Checking your signer…")
        compare(form.primaryButton.enabled, false)
        compare(form.secondaryButtonText, "")

        externalSignerModel.finishCheckForTest()
        const pages = findChild(flow, "walletCreationPageStack")
        compare(pages.currentItem, form)
        compare(form.subheading, "Connected signer: Coldcard Mk4")
        compare(findChild(form, "externalWalletNameInput").text, "Coldcard Mk4")
        compare(form.primaryButton.enabled, true)
    }

    // A first check that finds the command not responding puts setup in the
    // form's place, so Back from setup goes to the wallet types.
    function test_external_signer_form_becomes_setup_when_the_command_does_not_respond() {
        externalSignerModel.savedPath = "/usr/local/bin/hwi"
        externalSignerModel.draftPath = "/usr/local/bin/hwi"
        externalSignerModel.status = ExternalSignerModel.NotResponding
        externalSignerModel.error = "The signer command did not return valid output. Check that the path is correct."
        externalSignerModel.holdChecks = true
        const flow = createFlow()
        const pages = findChild(flow, "walletCreationPageStack")
        findChild(flow, "walletTypeExternalSigner").clicked()
        tryCompare(pages, "depth", 2)
        compare(pages.currentItem.objectName, "externalSignerWalletFormPage")
        compare(pages.currentItem.subheading, "Checking your signer…")

        externalSignerModel.finishCheckForTest()
        tryCompare(pages.currentItem, "objectName", "externalSignerSetupPage")
        tryCompare(pages, "busy", false)
        compare(pages.depth, 2)
        compare(findChild(pages.currentItem, "externalSignerSetupCommandRow").value, "Not responding")
        flow.goBack()
        tryCompare(pages, "depth", 1)
        compare(pages.currentItem.objectName, "walletCreationTypePage")
    }

    // Leaving the form while its check runs drops that check's route: the
    // wallet type chosen next stays open when the result comes in.
    function test_external_signer_check_left_by_back_does_not_move_the_wizard_data() {
        return [
            { tag: "responding", status: ExternalSignerModel.Ready },
            { tag: "not responding", status: ExternalSignerModel.NotResponding }
        ]
    }

    function test_external_signer_check_left_by_back_does_not_move_the_wizard(data) {
        setSignerResponding("Coldcard Mk4")
        externalSignerModel.status = data.status
        externalSignerModel.holdChecks = true
        const flow = createFlow()
        const pages = findChild(flow, "walletCreationPageStack")
        findChild(flow, "walletTypeExternalSigner").clicked()
        tryCompare(pages, "depth", 2)
        tryCompare(pages, "busy", false)
        compare(pages.currentItem.objectName, "externalSignerWalletFormPage")
        flow.goBack()
        tryCompare(pages, "depth", 1)
        tryCompare(pages, "busy", false)

        findChild(flow, "walletTypeRegular").clicked()
        tryCompare(pages, "depth", 2)
        tryCompare(pages, "busy", false)
        const regular = pages.currentItem
        compare(regular.objectName, "createWalletFormPage")
        externalSignerModel.finishCheckForTest()
        wait(50)
        compare(pages.depth, 2)
        compare(pages.currentItem, regular)
        compare(findChild(flow, "externalSignerWalletFormPage"), null)
        compare(findChild(flow, "externalSignerSetupPage"), null)
    }

    // A working signer skips setup on the way to naming, but the form can
    // still go back to setup to choose another executable, and setup returns
    // to that same form.
    function test_external_signer_form_can_change_the_executable() {
        setSignerResponding("Coldcard Mk4")
        const flow = createFlow()
        findChild(flow, "walletTypeExternalSigner").clicked()
        tryVerify(function() { return findChild(flow, "externalSignerWalletFormPage") !== null })
        const pages = findChild(flow, "walletCreationPageStack")
        const form = pages.currentItem
        compare(form.objectName, "externalSignerWalletFormPage")
        const depth = pages.depth
        const change = findChild(form, "externalWalletChangeSignerButton")
        verify(change !== null)
        compare(form.canChangeSigner, true)
        compare(change.text, "Change signer executable")
        compare(change.enabled, true)

        // Back from setup returns to the form.
        change.clicked()
        tryCompare(pages, "depth", depth + 1)
        let setup = pages.currentItem
        compare(setup.objectName, "externalSignerSetupPage")
        compare(findChild(setup, "externalSignerSetupPathInput").text, "/usr/local/bin/hwi")
        compare(setup.showBackButton, true)
        flow.goBack()
        tryCompare(pages, "depth", depth)
        compare(pages.currentItem, form)

        // Another executable that finds a device continues with the same form.
        change.clicked()
        tryCompare(pages, "depth", depth + 1)
        setup = pages.currentItem
        findChild(setup, "externalSignerSetupPathInput").text = "/opt/hwi/hwi"
        compare(externalSignerModel.draftPath, "/opt/hwi/hwi")
        externalSignerModel.status = ExternalSignerModel.NotChecked
        compare(setup.primaryButton.text, "Check device")
        externalSignerModel.holdChecks = true
        setup.primaryButton.clicked()
        compare(setup.pathSection.checking, true)
        externalSignerModel.status = ExternalSignerModel.Ready
        externalSignerModel.finishCheckForTest()
        compare(setup.primaryButton.text, "Use this device")
        setup.primaryButton.clicked()
        tryCompare(pages, "depth", depth)
        compare(pages.currentItem, form)
        compare(findChild(form, "externalWalletNameInput").text, "Coldcard Mk4")
        compare(form.primaryButton.enabled, true)
    }

    // Without build support no signer can be used, whatever the signer
    // status says, so the other wallet types are all that is offered.
    function test_external_signer_hidden_without_build_support() {
        BuildInfo.externalSignerSupported = false
        setSignerResponding("trezor_t")
        const flow = createFlow()
        compare(findChild(flow, "walletTypeExternalSigner").visible, false)
        compare(findChild(flow, "walletTypeRegular").visible, true)
        compare(findChild(flow, "walletTypeViewOnly").visible, true)
        compare(findChild(flow, "walletTypeImport").visible, true)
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
