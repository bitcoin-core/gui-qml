// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.


import QtQuick 2.15
import QtQuick.Layouts 1.15

Item {
    id: root

    property string title: ""
    property var model: []
    property string textRole: "text"
    property string valueRole: "value"
    property string subtitleRole: ""
    property string iconRole: ""
    property string objectNameRole: ""
    // Without objectNameRole, name each row objectNamePrefix + its value.
    property string objectNamePrefix: ""
    property string subtitleObjectNameRole: ""
    property bool multiSelect: false
    property var selectedValues: []
    property var currentValue
    property url selectionIconSource: "image://images/check"
    property int iconSize: 18
    property int rowHeight: Theme.size.control
    property int subtitleRowHeight: 52
    readonly property alias titleItem: _title

    signal activated(var value)

    Layout.fillWidth: true
    implicitWidth: _column.implicitWidth
    implicitHeight: _column.implicitHeight

    function _rowText(item) {
        return (typeof item === 'object' && item !== null) ? item[root.textRole] : item
    }
    function _rowValue(item) {
        return (typeof item === 'object' && item !== null) ? item[root.valueRole] : item
    }
    function _rowSubtitle(item) {
        if (root.subtitleRole === "" || typeof item !== 'object' || item === null) return ""
        const v = item[root.subtitleRole]
        return v === undefined || v === null ? "" : v
    }
    function _rowIconSource(item) {
        if (root.iconRole === "" || typeof item !== 'object' || item === null) return ""
        const v = item[root.iconRole]
        return v === undefined || v === null ? "" : v
    }
    function _rowHeight(item) {
        const subtitleHeight = _rowSubtitle(item) !== "" ? subtitleRowHeight : rowHeight
        const icon = _rowIconSource(item)
        const iconHeight = icon.toString() !== "" ? iconSize + 12 : 0
        return Math.max(subtitleHeight, iconHeight)
    }
    readonly property int rowsHeight: {
        let total = 0
        for (let i = 0; i < model.length; ++i) total += _rowHeight(model[i])
        return total
    }
    function _rowOffset(index) {
        let offset = 0
        for (let i = 0; i < index; ++i) offset += _rowHeight(model[i])
        return offset
    }
    function _rowObjectName(item) {
        if (typeof item !== 'object' || item === null) return ""
        const role = root.objectNameRole !== "" ? root.objectNameRole : root.objectNamePrefix !== "" ? root.valueRole : ""
        if (role === "") return ""
        const v = item[role]
        if (v === undefined || v === null) return ""
        return root.objectNameRole !== "" ? v : root.objectNamePrefix + v
    }
    function _rowSubtitleObjectName(item) {
        if (root.subtitleObjectNameRole === "" || typeof item !== 'object' || item === null) return ""
        const v = item[root.subtitleObjectNameRole]
        return v === undefined || v === null ? "" : v
    }

    function itemAtIndex(index) {
        return _repeater.itemAt(index)
    }

    ColumnLayout {
        id: _column
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 0

        CoreText {
            id: _title
            visible: root.title !== ""
            Layout.fillWidth: true
            Layout.leftMargin: 10
            Layout.rightMargin: Theme.space.m
            Layout.topMargin: visible ? 8 : 0
            Layout.bottomMargin: visible ? 4 : 0
            text: root.title
            horizontalAlignment: Text.AlignLeft
            textStyle: Theme.text.captionStrong
            wrap: false
            color: Theme.color.neutral6
        }

        // Keep repeated rows out of Quick Layouts; Qt 6.4 can read freed delegates.
        Item {
            id: rowsContainer
            Layout.fillWidth: true
            implicitWidth: 0
            implicitHeight: root.rowsHeight

            Repeater {
                id: _repeater
                model: root.model

                delegate: ContextMenuButton {
                    id: _row
                    required property int index
                    required property var modelData
                    readonly property var rowData: modelData
                    property string rowText: root._rowText(rowData)
                    property var rowValue: root._rowValue(rowData)
                    property string subtitle: root._rowSubtitle(rowData)
                    property url rowIconSource: root._rowIconSource(rowData)
                    property string subtitleObjectName: root._rowSubtitleObjectName(rowData)
                    objectName: root._rowObjectName(rowData)
                    highlightSelected: false
                    selected: root.multiSelect ? root.selectedValues.indexOf(rowValue) >= 0 : root.currentValue === rowValue
                    readonly property int _effectiveHeight: root._rowHeight(rowData)

                    Accessible.name: rowText
                    Accessible.checkable: true
                    Accessible.checked: selected

                    autoClose: false
                    text: rowText
                    width: rowsContainer.width
                    height: _effectiveHeight
                    y: root._rowOffset(index)
                    implicitHeight: _effectiveHeight

                    onTriggered: root.activated(_row.rowValue)

                    contentItem: RowLayout {
                        spacing: Theme.space.m

                        Item {
                            visible: _row.rowIconSource.toString() !== ""
                            Layout.alignment: Qt.AlignVCenter
                            Layout.preferredWidth: visible && root ? root.iconSize : 0
                            Layout.preferredHeight: visible && root ? root.iconSize : 0

                            Icon {
                                anchors.centerIn: parent
                                source: _row.rowIconSource
                                color: _row._highlighted ? _row._hoverColor : _row._idleColor
                                size: root.iconSize
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.alignment: Qt.AlignVCenter
                            spacing: Theme.space.xxs

                            CoreText {
                                Layout.fillWidth: true
                                text: _row.rowText
                                horizontalAlignment: Text.AlignLeft
                                textStyle: Theme.text.menuItem
                                wrap: false
                                elide: Text.ElideRight
                                color: _row._highlighted ? _row._hoverColor : _row._idleColor
                            }

                            CoreText {
                                objectName: _row.subtitleObjectName
                                visible: _row.subtitle !== ""
                                Layout.fillWidth: true
                                text: _row.subtitle
                                horizontalAlignment: Text.AlignLeft
                                textStyle: Theme.text.caption
                                wrap: false
                                elide: Text.ElideRight
                                color: Theme.color.neutral6
                            }
                        }

                        Item {
                            Layout.alignment: Qt.AlignVCenter
                            Layout.preferredWidth: 18
                            Layout.preferredHeight: 18

                            Icon {
                                anchors.centerIn: parent
                                visible: _row.selected
                                source: root.selectionIconSource
                                color: Theme.color.neutral9
                                size: Theme.size.icon.l
                            }
                        }
                    }
            }
        }
    }
}
}
