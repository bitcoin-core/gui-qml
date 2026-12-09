// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.bitcoincore.qt 1.0

AbstractButton {
    id: root

    enum Size { Medium, Large }

    property int buttonSize: NeutralButton.Medium
    readonly property bool large: buttonSize === NeutralButton.Large
    property url iconSource: ""
    property int iconSize: large ? 20 : 15
    property int contentSpacing: large ? 4 : 8
    property var textStyle: large ? Theme.text.buttonStrong : Theme.text.captionStrong
    property color textColor: enabled ? Theme.color.neutral9 : Theme.color.disabledContent
    property int surfaceLevel: 1
    property color backgroundColor: Theme.color.surface(surfaceLevel + 1)
    property color hoverBackgroundColor: Theme.color.surface(surfaceLevel + 2)
    property bool forceHoverBackground: false
    property bool showBorder: surfaceLevel > 0
    property int backgroundRadius: Theme.radius.s
    property string focusBorderObjectName: objectName.length > 0 ? objectName + "FocusBorder" : ""
    readonly property color currentBackgroundColor: forceHoverBackground || hovered || down
        ? hoverBackgroundColor : backgroundColor
    readonly property bool useSurface1BorderGradient: Qt.colorEqual(backgroundColor, Theme.color.surface1)
    readonly property color borderReferenceColor: useSurface1BorderGradient ? Theme.color.surface1 : Theme.color.surface2
    readonly property var borderGradientReference: useSurface1BorderGradient
        ? Theme.color.surface1BorderGradient : Theme.color.surface2BorderGradient
    readonly property color borderTopReferenceColor: borderGradientReference[0]
    readonly property color borderBottomReferenceColor: borderGradientReference[1]
    readonly property color borderTopColor: shiftedBorderColor(currentBackgroundColor, borderTopReferenceColor)
    readonly property color borderBottomColor: shiftedBorderColor(currentBackgroundColor, borderBottomReferenceColor)

    function shiftedBorderColor(base, referenceBorder) {
        const reference = borderReferenceColor
        return Qt.rgba(
            Math.max(0, Math.min(1, base.r + referenceBorder.r - reference.r)),
            Math.max(0, Math.min(1, base.g + referenceBorder.g - reference.g)),
            Math.max(0, Math.min(1, base.b + referenceBorder.b - reference.b)),
            base.a)
    }

    implicitHeight: large ? 46 : 34
    implicitWidth: contentItem.implicitWidth + leftPadding + rightPadding
    horizontalPadding: large ? 20 : 13
    hoverEnabled: enabled && AppMode.isDesktop
    focusPolicy: Qt.StrongFocus
    scale: enabled && down ? Theme.motion.pressScale : 1
    Accessible.name: text

    Behavior on scale {
        enabled: Theme.motion.animated
        NumberAnimation { duration: Theme.motion.fast; easing.type: Theme.motion.easing.enter }
    }

    HoverHandler { cursorShape: Qt.PointingHandCursor }

    contentItem: Item {
        implicitWidth: Math.ceil(contentRow.implicitWidth)
        implicitHeight: contentRow.implicitHeight

        // The row fills the button; spacers centre the content and the label
        // elides only when the button is narrower than the content. A width
        // bound to the row's own implicit width loops on Qt 6.2. Ceil the
        // text's preferred/maximum width so integer layout rounding never
        // trims a fractional pixel and elides text that fits.
        RowLayout {
            id: contentRow
            anchors.fill: parent
            spacing: 0
            Item { visible: root.iconSource.toString().length > 0; Layout.fillWidth: true; Layout.preferredWidth: 0 }
            Icon {
                Layout.rightMargin: root.text.length > 0 ? root.contentSpacing : 0
                visible: root.iconSource.toString().length > 0
                source: root.iconSource
                size: root.iconSize
                color: root.textColor
            }
            CoreText {
                objectName: root.objectName.length > 0 ? root.objectName + "Label" : ""
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                Layout.preferredWidth: Math.ceil(implicitWidth)
                Layout.maximumWidth: root.iconSource.toString().length > 0
                    ? Math.ceil(implicitWidth) + 1 : Number.POSITIVE_INFINITY
                wrap: false
                elide: Text.ElideRight
                visible: root.text.length > 0
                text: root.text
                textStyle: root.textStyle
                color: root.textColor
                horizontalAlignment: Text.AlignHCenter
            }
            Item { visible: root.iconSource.toString().length > 0; Layout.fillWidth: true; Layout.preferredWidth: 0 }
        }
    }

    background: Rectangle {
        objectName: root.objectName.length > 0 ? root.objectName + "Background" : ""
        radius: root.backgroundRadius
        color: root.currentBackgroundColor
        gradient: Gradient {
            GradientStop {
                position: 0
                color: root.showBorder ? root.borderTopColor : root.currentBackgroundColor
                Behavior on color { enabled: Theme.motion.animated; ColorAnimation { duration: Theme.motion.normal } }
            }
            GradientStop {
                position: 1
                color: root.showBorder ? root.borderBottomColor : root.currentBackgroundColor
                Behavior on color { enabled: Theme.motion.animated; ColorAnimation { duration: Theme.motion.normal } }
            }
        }

        Rectangle {
            visible: root.showBorder
            anchors.fill: parent
            anchors.margins: 1
            radius: Math.max(0, parent.radius - 1)
            color: root.currentBackgroundColor
            Behavior on color { enabled: Theme.motion.animated; ColorAnimation { duration: Theme.motion.normal } }
        }

        FocusBorder {
            objectName: root.focusBorderObjectName
            visible: root.visualFocus
            targetRadius: root.backgroundRadius
        }
    }
}
