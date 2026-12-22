// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Window 2.15
import QtTest 1.2
import "../../qml/controls"
import "../../qml/pages/wallet"

TestCase {
    name: "WalletPasswordSettings"
    when: windowShown
    width: 520
    height: 720

    Window {
        id: testWindow
        visible: true
        width: 520
        height: 720

        Item {
            id: testRoot
            anchors.fill: parent
            focus: true

            Loader {
                id: pageLoader
                anchors.fill: parent
            }
        }
    }

    Component {
        id: setPasswordComponent

        WalletPasswordSettings {
            updating: false
            wallet: testWalletModel
            width: 460
            height: 680
        }
    }

    Component {
        id: updatePasswordComponent

        WalletPasswordSettings {
            updating: true
            wallet: testWalletModel
            width: 460
            height: 680
        }
    }

    function createWalletPasswordSettingsPage(component) {
        pageLoader.sourceComponent = component
        const page = pageLoader.item
        verify(page !== null)
        testWindow.requestActivate()
        tryCompare(testWindow, "active", true)
        testRoot.forceActiveFocus()
        page.focusInitialPasswordField()
        wait(0)
        return page
    }

    function typeText(text) {
        for (let i = 0; i < text.length; ++i) {
            keyClick(text.charAt(i))
        }
    }

    function test_set_password_focuses_new_password_field() {
        const page = createWalletPasswordSettingsPage(setPasswordComponent)
        const currentPassword = findChild(page, "walletPasswordCurrentField")
        const newPassword = findChild(page, "walletPasswordNewField")
        const intro = findChild(page, "walletPasswordIntroTextDescription")
        const newEntry = findChild(page, "walletPasswordNewEntry")
        const formSection = findChild(page, "walletPasswordFormSection")
        const formCard = findChild(page, "walletPasswordFormSectionCard")
        const saveButton = findChild(page, "walletPasswordSaveButton")
        verify(currentPassword !== null)
        verify(newPassword !== null)
        verify(intro !== null)
        verify(newEntry !== null)
        verify(formSection !== null)
        verify(formCard !== null)
        verify(saveButton !== null)

        compare(page.updating, false)
        compare(page.maximumContentWidth, 640)
        verify(intro.text.indexOf("password encrypts the wallet") !== -1)
        compare(formCard.radius, 16)
        compare(newPassword.background.color, Theme.color.surface2)
        compare(currentPassword.focus, false)
        compare(newPassword.focus, true)
        compare(newPassword.echoMode, TextInput.Password)

        typeText("newsecret")
        compare(currentPassword.text, "")
        compare(newPassword.text, "newsecret")
    }

    // Reports the sizes behind a check box's height, so a failure on another
    // Qt version shows where the wrapped label's height was lost.
    function sizes(checkBox) {
        const content = checkBox.contentItem
        const label = content.children[0]
        const column = checkBox.parent
        return "box " + checkBox.width + "x" + checkBox.height
            + " implicit " + checkBox.implicitHeight + " content implicit " + checkBox.implicitContentHeight
            + "; contentItem " + content.width + "x" + content.height + " implicit " + content.implicitHeight
            + "; label " + label.width + "x" + label.height + " implicit " + label.implicitHeight
            + " lines " + label.lineCount
            + "; column " + column.width + "x" + column.height + " implicit " + column.implicitHeight
    }

    function test_wrapped_acknowledgement_keeps_clear_of_the_save_button() {
        const originalScale = Theme.textScale
        try {
            for (const scale of [1, 1.3]) {
                Theme.textScale = scale
                const page = createWalletPasswordSettingsPage(setPasswordComponent)
                const acknowledgement = findChild(page, "walletPasswordConfirmToggle")
                const saveButton = findChild(page, "walletPasswordSaveButton")
                const fits = function() { return acknowledgement.height >= acknowledgement.contentItem.implicitHeight }
                for (let i = 0; i < 50 && !fits(); ++i) wait(20)
                verify(fits(), "scale " + scale + ": " + sizes(acknowledgement))
                verify(acknowledgement.contentItem.implicitHeight > Theme.size.controlSmall, "scale " + scale)
                const bottom = acknowledgement.mapToItem(page, 0, acknowledgement.height).y
                tryVerify(function() { return saveButton.mapToItem(page, 0, 0).y >= bottom }, 1000, "scale " + scale)
                pageLoader.sourceComponent = undefined
            }
        } finally {
            Theme.textScale = originalScale
        }
    }

    function test_update_password_focuses_current_password_field() {
        const page = createWalletPasswordSettingsPage(updatePasswordComponent)
        const currentPassword = findChild(page, "walletPasswordCurrentField")
        const newPassword = findChild(page, "walletPasswordNewField")
        const currentEntry = findChild(page, "walletPasswordCurrentEntry")
        const currentLabel = findChild(page, "walletPasswordCurrentLabel")
        const currentToggle = findChild(page, "walletPasswordCurrentVisibilityToggle")
        verify(currentPassword !== null)
        verify(newPassword !== null)
        verify(currentEntry !== null)
        verify(currentLabel !== null)
        verify(currentToggle !== null)

        compare(page.updating, true)
        compare(currentLabel.text, "Current password")
        compare(currentPassword.focus, true)
        compare(newPassword.focus, false)
        compare(currentPassword.echoMode, TextInput.Password)

        currentToggle.clicked()
        compare(currentEntry.passwordVisible, true)
        compare(currentPassword.echoMode, TextInput.Normal)

        typeText("currentsecret")
        compare(currentPassword.text, "currentsecret")
        compare(newPassword.text, "")
    }

    function test_update_password_result_uses_toast_without_leaving_page() {
        const page = createWalletPasswordSettingsPage(updatePasswordComponent)
        const banner = findChild(page, "walletPasswordResultBanner")
        const resultText = findChild(page, "walletPasswordErrorText")
        verify(banner !== null)
        verify(resultText !== null)
        compare(banner.visible, false)

        let savedCount = 0
        page.saved.connect(function() { savedCount += 1 })

        page.errorText = "The current password is incorrect."
        tryCompare(banner, "visible", true)
        compare(resultText.text, "The current password is incorrect.")
        compare(banner.iconSource.toString(), "image://images/alert-filled")
        compare(banner.textColor, Theme.color.dangerText)

        page.clearResult()
        page.handleSaveResult(true)
        compare(savedCount, 0)
        compare(page.successText, "Password updated successfully.")
        tryCompare(banner, "visible", true)
        compare(resultText.text, "Password updated successfully.")
        compare(banner.iconSource.toString(), "image://images/check")
        compare(banner.textColor, Theme.color.successText)
    }

    function test_set_password_explains_older_backup_coverage() {
        const page = createWalletPasswordSettingsPage(setPasswordComponent)
        const intro = findChild(page, "walletPasswordIntroTextDescription")
        verify(intro !== null)
        verify(intro.text.indexOf("Older backups") !== -1)
    }

    function test_update_password_drops_pasted_line_endings_only_from_new_passphrase() {
        const page = createWalletPasswordSettingsPage(updatePasswordComponent)
        const currentField = findChild(page, "walletPasswordCurrentField")
        const newField = findChild(page, "walletPasswordNewField")
        const confirmField = findChild(page, "walletPasswordConfirmField")
        verify(currentField !== null)
        verify(newField !== null)
        verify(confirmField !== null)

        currentField.text = "existing-pass\n"
        newField.text = "new-pass\r\n"
        confirmField.text = "new-pass\n"

        compare(currentField.text, "existing-pass\n")
        compare(newField.text, "new-pass")
        compare(confirmField.text, "new-pass")
        pageLoader.sourceComponent = undefined
    }
}
