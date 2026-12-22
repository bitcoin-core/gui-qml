// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Window 2.15
import QtTest 1.2
import org.bitcoincore.qt 1.0
import "../../qml/controls"
import "../../qml/pages/wallet"

TestCase {
    name: "DesktopWallets"
    when: windowShown
    visible: true
    width: 900
    height: 600

    Window {
        id: testWindow
        width: 900
        height: 600
        visible: true
    }

    Component {
        id: desktopWalletsComponent

        DesktopWallets {
            width: 900
            height: 600
        }
    }

    function init() {
        walletController.reset()
        walletController.initialized = true
        walletController.isWalletLoaded = true
        walletController.noWalletsFound = false
        walletController.setOpenWallets([testWalletModel])
        walletController.setSelectedWalletObject(testWalletModel)
        walletListModel.reset()
        nodeModel.numPeers = 0
        nodeModel.initialSyncComplete = false
        nodeModel.verificationProgress = 0
        nodeModel.remainingSyncTime = 0
        nodeModel.headerSyncActive = false
        nodeModel.headerPresync = false
        nodeModel.pause = false
        nodeModel.faulted = false
        nodeModel.blockTipHeight = 0
    }

    function test_leaving_peers_tab_stops_refresh() {
        const page = createDesktopWallets()
        const peers = findChild(page, "peersTabButton")
        const activity = findChild(page, "activityTabButton")
        verify(peers !== null)
        verify(activity !== null)
        peers.checked = true
        tryCompare(peerTableModel, "autoRefreshActive", true)
        activity.checked = true
        tryCompare(peers, "checked", false)
        tryCompare(peerTableModel, "autoRefreshActive", false)
    }

    function createDesktopWallets() {
        const page = createTemporaryObject(desktopWalletsComponent, this)
        verify(page !== null)
        const popup = findChild(page, "walletSelectPopup")
        verify(popup !== null)
        const badge = findChild(page, "walletBadge")
        verify(badge !== null)
        return page
    }

    function test_wallet_badge_refreshes_wallet_list_once_before_opening() {
        const page = createDesktopWallets()
        const popup = findChild(page, "walletSelectPopup")
        const badge = findChild(page, "walletBadge")

        verify(waitForItemPolished(page))
        compare(walletListModel.listWalletDirCalls, 0)

        mouseClick(badge, badge.width / 2, badge.height / 2)
        compare(walletListModel.listWalletDirCalls, 1)
        tryCompare(popup, "opened", true)

        mouseClick(badge, badge.width / 2, badge.height / 2)
        compare(walletListModel.listWalletDirCalls, 1)
        tryCompare(popup, "opened", false)
        tryCompare(popup, "visible", false)

        mouseClick(badge, badge.width / 2, badge.height / 2)
        compare(walletListModel.listWalletDirCalls, 2)
        tryCompare(popup, "opened", true)

        mouseClick(page, page.width - 10, page.height - 10)
        tryCompare(popup, "visible", false)
        compare(walletListModel.listWalletDirCalls, 2)
    }

    function test_explicit_open_wallet_selection_refreshes_wallet_list() {
        const page = createDesktopWallets()
        const popup = findChild(page, "walletSelectPopup")

        page.openWalletSelection()
        compare(walletListModel.listWalletDirCalls, 1)
        tryCompare(popup, "opened", true)
    }

    function test_wallet_badge_balance_uses_money_font() {
        const page = createDesktopWallets()
        const balanceText = findChild(page, "walletBadgeBalanceText")
        verify(balanceText !== null)

        compare(balanceText.font.family, optionsModel.moneyFont.family)
        compare(balanceText.font.weight, optionsModel.moneyFont.weight)
    }

    function test_wallet_badge_balance_updates_unit_suffix() {
        const originalUnit = optionsModel.displayUnit
        const page = createDesktopWallets()
        const balanceText = findChild(page, "walletBadgeBalanceText")
        verify(balanceText !== null)
        try {
            for (const unit of [0, 3, 0]) {
                optionsModel.displayUnit = unit
                for (const satoshi of [0, 1, 2, 1000]) {
                    findChild(page, "walletBadge").balanceSatoshi = satoshi
                    compare(balanceText.text, balanceText.amount + (unit === 3
                        ? (satoshi === 1 ? " sat" : " sats") : " BTC"))
                }
            }
        } finally {
            optionsModel.displayUnit = originalUnit
        }
    }

    function test_desktop_top_nav_icon_buttons_match_design_size() {
        const page = createDesktopWallets()
        const tabs = [
            findChild(page, "blockClockTabButton"),
            findChild(page, "peersTabButton"),
            findChild(page, "desktopWalletSettingsTabButton")
        ]

        for (let i = 0; i < tabs.length; ++i) {
            verify(tabs[i] !== null)
            tryCompare(tabs[i], "width", 30)
            compare(tabs[i].height, 60)
        }

        compare(tabs[1].iconSize, 24)
        compare(tabs[2].iconSize, 30)
        compare(tabs[2].iconSource, "image://images/gear-outline")
        compare(findChild(page, "consoleTabButton"), null)
        compare(findChild(page, "desktopWalletSettingsPreviewTabButton"), null)
    }

    function test_settings_is_lazilyLoadedAndRetained() {
        const page = createDesktopWallets()
        const settingsTab = findChild(page, "desktopWalletSettingsTabButton")
        const settingsLoader = findChild(page, "settingsLoader")

        verify(settingsTab !== null)
        verify(settingsLoader !== null)
        compare(settingsLoader.active, false)
        compare(settingsLoader.item, null)

        settingsTab.checked = true
        tryCompare(settingsTab, "checked", true)
        tryCompare(settingsLoader, "active", true)
        tryVerify(function() { return settingsLoader.item !== null })
        compare(settingsLoader.item.objectName, "settingsView")
        const settingsView = settingsLoader.item

        settingsTab.checked = false
        compare(settingsLoader.item, settingsView)
        compare(settingsLoader.active, true)
    }

    function test_full_block_clock_is_active_only_on_its_tab() {
        const page = createTemporaryObject(desktopWalletsComponent, testWindow.contentItem)
        verify(page !== null)
        const clock = findChild(page, "blockClock")
        const sendTab = findChild(page, "sendTabButton")
        const blockClockTab = findChild(page, "blockClockTabButton")
        verify(clock !== null)
        verify(sendTab !== null)
        verify(blockClockTab !== null)

        tryCompare(page, "visible", true)
        compare(blockClockTab.checked, true)
        tryCompare(clock, "renderingActive", true)

        sendTab.checked = true
        tryCompare(sendTab, "checked", true)
        tryCompare(clock, "renderingActive", false)

        blockClockTab.checked = true
        tryCompare(blockClockTab, "checked", true)
        tryCompare(clock, "renderingActive", true)
    }

    function test_block_clock_tooltip_uses_latched_sync_completion() {
        nodeModel.numPeers = 1
        nodeModel.verificationProgress = 0.9999
        nodeModel.blockTipHeight = 313899

        const page = createDesktopWallets()
        const tooltip = findChild(page, "blockClockTooltip")
        verify(tooltip !== null)

        compare(tooltip.text, "Downloading blocks\nEstimating")

        nodeModel.initialSyncComplete = true
        wait(0)

        compare(tooltip.text, "Blocktime\n" + Number(nodeModel.blockTipHeight).toLocaleString(Qt.locale(), "f", 0))
    }

    function test_receive_view_addresses_opens_address_settings() {
        const page = createDesktopWallets()
        findChild(page, "receiveTabButton").clicked()
        const view = page.activeView
        findChild(view, "receiveMoreButton").clicked()
        tryCompare(findChild(view, "receiveMoreMenu"), "opened", true)
        const historyButton = findChild(view, "requestPaymentHistoryButton")
        verify(historyButton !== null)
        historyButton.clicked()
        compare(findChild(page, "desktopWalletSettingsTabButton").checked, true)
        const walletSettings = page.activeView.settingsStack
        tryCompare(walletSettings, "parent", page.walletSettingsHost)
        tryCompare(walletSettings, "depth", 2)
        compare(walletSettings.currentItem.objectName, "addressListPage")
    }
    function test_addresses_settings_preserves_details_popup() {
        const page = createDesktopWallets()
        page.openSettingsRoute("addresses")
        wait(0)
        const settingsTab = findChild(page, "desktopWalletSettingsTabButton")
        verify(settingsTab !== null)
        compare(settingsTab.checked, true)

        const settingsPage = findChild(page, "settingsView")
        verify(settingsPage !== null)

        const settingsContainer = findChild(page, "settingsPageContainer")
        verify(settingsContainer !== null)
        tryCompare(settingsPage, "selectedSectionId", "wallet")
        tryCompare(settingsContainer, "currentSectionId", "wallet")
        compare(settingsContainer.currentItem.objectName, "walletSettingsHost")
        const walletSettings = page.activeView.settingsStack
        tryCompare(walletSettings, "parent", page.walletSettingsHost)
        tryCompare(walletSettings, "depth", 2)
        compare(walletSettings.currentItem.objectName, "addressListPage")
        compare(walletSettings.get(0).objectName, "walletSettingsPage")

        const introduction = findChild(walletSettings, "addressListIntroduction")
        verify(introduction !== null)
        compare(introduction.descriptionTextFormat, Text.StyledText)
        compare(introduction.description,
            "View addresses generated by this wallet.<br><br>"
            + "<b>Single-use</b> addresses are intended for receiving one payment; avoiding address reuse helps protect your privacy.<br>"
            + "<b>Change</b> addresses are created and managed automatically when you send bitcoin, receiving any remaining amount back into your wallet.")

        const detailsPopup = findChild(walletSettings, "addressDetailsPopup")
        verify(detailsPopup !== null)
        compare(detailsPopup.background.color, Theme.color.surface1)
        compare(detailsPopup.background.border.color, Theme.color.surface2)
        verify(detailsPopup.enterTransition !== null)
        verify(detailsPopup.exitTransition !== null)

        detailsPopup.open()
        tryCompare(detailsPopup, "opened", true)
        tryCompare(detailsPopup, "opacity", 1)
        compare(detailsPopup.verticalOffset, 0)
        compare(detailsPopup.parent, Overlay.overlay)
        compare(detailsPopup.x, Math.round((Overlay.overlay.width - detailsPopup.width) / 2))
        compare(detailsPopup.y, Math.round((Overlay.overlay.height - detailsPopup.height) / 2))

        detailsPopup.close()
        tryCompare(detailsPopup, "visible", false)
    }

    function test_close_prompt_warns_about_pruning_only_on_pruned_node_and_ignores_return() {
        const page = createDesktopWallets()
        const popup = findChild(page, "walletCloseConfirmationPopup")
        verify(popup !== null)

        const origPrune = optionsModel.prune
        try {
            optionsModel.prune = false
            page.requestCloseWallet()
            tryCompare(popup, "opened", true)
            verify(popup.message.indexOf("pruned") === -1)
            // Return key must not confirm closing the wallet (#1139).
            keyClick(Qt.Key_Return)
            compare(popup.opened, true)
            popup.close()
            tryCompare(popup, "opened", false)

            optionsModel.prune = true
            page.requestCloseWallet()
            tryCompare(popup, "opened", true)
            verify(popup.message.indexOf("pruned") !== -1)
            popup.close()
            tryCompare(popup, "opened", false)
        } finally {
            optionsModel.prune = origPrune
        }
    }

    function test_return_key_in_update_prompt_does_not_confirm() {
        const page = createDesktopWallets()
        const popup = findChild(page, "walletMigrationPopup")
        verify(popup !== null)
        popup.open()
        tryCompare(popup, "opened", true)
        keyClick(Qt.Key_Return)
        compare(popup.opened, true)
        popup.close()
        tryCompare(popup, "opened", false)
    }
}
