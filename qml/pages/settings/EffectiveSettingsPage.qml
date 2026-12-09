// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
import QtQuick
import QtQuick.Layouts
import org.bitcoincore.qt 1.0
import "../../components"
import "../../controls"
SettingsPage {
    id: root
    required property SettingsEditorModel editor
    property bool settingsEditable: true
    required property string section
    objectName: root.section === "connection" ? "connectionSettingsPage" : root.section === "storage" ? "storageSettingsPage" : root.section === "mempool" ? "mempoolSettingsPage" : "externalSignerSettingsPage"
    showBackButton: false
    title: section === "connection" ? qsTr("Connection") : section === "storage" ? qsTr("Storage") : section === "mempool" ? qsTr("Mempool") : qsTr("External signer")
    readonly property int lastSectionEntryIndex: {
        const entries = root.editor ? root.editor.entries : []
        let last = -1
        for (let i = 0; i < entries.length; ++i) {
            if (entries[i].section === root.section) last = i
        }
        return last
    }
    CoreText {
        Layout.fillWidth: true
        text: qsTr("Edit this section, then save the complete settings batch. Use configuration removes the GUI override and follows bitcoin.conf or defaults.")
        textStyle: Theme.text.description
        color: Theme.color.neutral7
        horizontalAlignment: Text.AlignLeft
        wrap: true
    }
    FormSection {
        objectName: "mempoolSummarySection"
        Layout.fillWidth: true
        visible: root.section === "mempool"
        title: qsTr("Current mempool")
        ValueRow {
            objectName: "mempoolTransactionsRow"
            Layout.fillWidth: true
            title: qsTr("Transactions")
            value: Number(ApplicationModels.nodeModel.mempoolTransactionCount).toLocaleString(Qt.locale(), "f", 0)
        }
        ValueRow {
            objectName: "mempoolMemoryUsedRow"
            Layout.fillWidth: true
            showDivider: false
            title: qsTr("Memory used (MB)")
            value: qsTr("%1 / %2").arg(Number(ApplicationModels.nodeModel.mempoolUsageMB).toLocaleString(Qt.locale(), "f", 2)).arg(Number(ApplicationModels.nodeModel.mempoolMaxUsageMB).toLocaleString(Qt.locale(), "f", 2))
        }
    }
    Binding {
        target: ApplicationModels.nodeModel
        property: "mempoolInfoPollingActive"
        when: root.section === "mempool"
        value: root.visible
        restoreMode: Binding.RestoreBindingOrValue
    }
    // Qt may destroy the binding without a final visible=false update.
    Component.onDestruction: if (section === "mempool") ApplicationModels.nodeModel.mempoolInfoPollingActive = false
    // Keep repeated rows in a Column positioner, not SettingsPage's ColumnLayout:
    // a Repeater inside a Quick Layout crashes on Qt 6.4 (QTBUG-111792).
    FormSection {
        objectName: "effectiveSettingsSection"
        Layout.fillWidth: true
        visible: entriesRepeater.count > 0 && root.lastSectionEntryIndex >= 0
        Column {
            id: entriesColumn
            Layout.fillWidth: true
            spacing: 0
            Repeater {
                id: entriesRepeater
                model: root.editor ? root.editor.entries : []
                EffectiveSettingRow {
                    required property SettingsEntryModel modelData
                    required property int index
                    width: entriesColumn.width
                    visible: modelData.section === root.section
                    enabled: root.settingsEditable
                    entry: modelData
                    showDivider: index < root.lastSectionEntryIndex
                }
            }
        }
    }
}
