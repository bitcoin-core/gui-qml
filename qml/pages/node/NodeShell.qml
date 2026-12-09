// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Controls 2.15
import org.bitcoincore.qt 1.0
import "../../components"
import "../../controls"

PageStack {
    id: root
    objectName: "nodeShellPage"
    vertical: true
    required property bool navigationAllowed
    required property bool stopping
    required property Component settingsComponent
    signal settingsRequested(string section)
    signal peersRequested()

    property bool settingsInstantiated: false
    property bool pendingSettingsOpen: false
    property string pendingSettingsSection: ""
    readonly property SettingsView settingsView: nodeSettings.item as SettingsView
    readonly property bool modalNavigationBlocked: settingsView !== null && settingsView.visible
        && (settingsView.navigation.pending
            || (settingsView.navigation.editor !== null && settingsView.navigation.editor.hasClosePrompt))
    initialItem: nodePage

    onStoppingChanged: if (root.stopping) root.pendingSettingsOpen = false

    function resetToRoot() {
        root.pendingSettingsOpen = false
        ApplicationModels.peerTableModel.stopAutoRefresh()
        if (root.depth > 1) root.pop(null, StackView.Immediate)
    }

    function openSettings(section: string) {
        root.resetToRoot()
        root.pendingSettingsSection = section
        root.pendingSettingsOpen = true
        root.settingsInstantiated = true
        root.presentSettingsIfReady()
    }

    function presentSettingsIfReady() {
        const page = root.settingsView
        if (!root.pendingSettingsOpen || page === null || !root.navigationAllowed || root.stopping) return
        const section = root.pendingSettingsSection
        root.pendingSettingsOpen = false
        root.push(page, {}, StackView.Immediate)
        if (section.length > 0 && root.currentItem === page && root.navigationAllowed
                && !root.stopping && root.pendingSettingsSection === section) page.selectSection(section)
    }

    Timer {
        interval: 0
        repeat: false
        running: root.pendingSettingsOpen && root.settingsView !== null && root.navigationAllowed && !root.stopping
        onTriggered: root.presentSettingsIfReady()
    }

    function openNode() { root.resetToRoot() }
    function openPeers() {
        root.resetToRoot()
        ApplicationModels.peerTableModel.startAutoRefresh()
        root.push(peersPage, {}, StackView.Immediate)
    }
    function openConsole() { root.openSettings("rpc-console") }
    function openNetworkTraffic() { root.openSettings("network-traffic") }
    function closeSettings() {
        if (root.currentItem === root.settingsView) root.pop()
    }

    // StackView hides/reparents this Item; keep the Loader alive until this shell closes.
    Loader {
        id: nodeSettings
        active: root.settingsInstantiated
        visible: false
        width: root.width
        height: root.height
        sourceComponent: root.settingsComponent
        onLoaded: root.presentSettingsIfReady()
    }
    Component {
        id: nodePage
        NodeRunner {
            onSettingsClicked: root.settingsRequested("")
            onPeersClicked: root.peersRequested()
        }
    }
    Component {
        id: peersPage
        PeersView {
            onBack: {
                root.pop()
                ApplicationModels.peerTableModel.stopAutoRefresh()
            }
        }
    }
}
