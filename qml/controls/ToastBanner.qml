// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15

Rectangle {
    id: root

    // The tone picks the icon and colors; set iconSource or tintColor only
    // to depart from it.
    enum Tone { Info, Success, Warning, Error }

    property int tone: ToastBanner.Info
    property url iconSource: tone === ToastBanner.Success ? "image://images/check"
        : tone === ToastBanner.Info ? "image://images/info-filled"
        : "image://images/alert-filled"
    property color tintColor: tone === ToastBanner.Success ? Theme.color.success
        : tone === ToastBanner.Warning ? Theme.color.warning
        : tone === ToastBanner.Error ? Theme.color.danger
        : Theme.color.info
    property color iconColor: tintColor
    property string text: ""
    property string textObjectName: ""
    property color textColor: Theme.color.textFor(tintColor)
    property var messageTextStyle: Theme.text.description
    property color backgroundColor: Theme.color.tint(tintColor)
    property bool showsCloseButton: false
    property string actionText: ""
    // When > 0, auto-emits dismissed() after this many seconds while visible.
    property int dismissAfter: 0
    // Bind shown rather than visible, so the banner fades out instead of snapping.
    property bool shown: true
    // The last message, shown while the banner fades out after its text is cleared.
    property string _displayedText: text

    signal actionTriggered()
    signal dismissed()

    // Moves keyboard focus to the action, for a page that shows the banner in
    // place of the control that had focus. Returns false when there is none.
    function focusAction() {
        if (!actionButton.visible) return false
        actionButton.forceActiveFocus(Qt.TabFocusReason)
        return true
    }

    color: backgroundColor
    radius: Theme.radius.card
    implicitHeight: contentRow.height + 16
    // Follows the initial visibility instead of always starting transparent.
    // A banner whose condition already holds when it is built inside an
    // already visible page never sees visible change, so the fade-in below
    // would not run and the banner would keep its space in the layout while
    // drawing nothing. Whether that happens depends on creation order (a page
    // whose tree becomes visible only after construction still gets the
    // change), so both orders must draw. The animations assign opacity
    // directly, which drops this binding once one of them runs.
    opacity: visible ? 1 : 0
    visible: shown || hideAnim.running

    onTextChanged: if (text.length > 0) _displayedText = text
    onShownChanged: {
        if (shown) {
            // Shown again mid fade-out: visible never went false, so fade back in here.
            if (hideAnim.running) {
                hideAnim.stop()
                fadeInAnim.restart()
            }
            return
        }
        fadeInAnim.stop()
        fadeOutAnim.stop()
        dismissTimer.stop()
        hideAnim.restart()
    }

    onVisibleChanged: {
        if (visible) {
            fadeOutAnim.stop()
            hideAnim.stop()
            dismissTimer.stop()
            fadeInAnim.restart()
        } else {
            fadeInAnim.stop()
            fadeOutAnim.stop()
            dismissTimer.stop()
            opacity = 0
        }
    }

    // Shown outright rather than faded in, so the auto-dismiss countdown that
    // normally starts when the fade completes has to be started here instead.
    Component.onCompleted: {
        if (root.opacity === 1 && root.dismissAfter > 0) dismissTimer.start()
    }

    NumberAnimation {
        id: fadeInAnim
        target: root
        property: "opacity"
        to: 1
        duration: Theme.motion.normal
        easing.type: Theme.motion.easing.enter
        onStopped: {
            if (root.dismissAfter > 0) {
                dismissTimer.start()
            }
        }
    }

    NumberAnimation {
        id: fadeOutAnim
        target: root
        property: "opacity"
        to: 0
        duration: Theme.motion.fast
        easing.type: Theme.motion.easing.exit
        onStopped: root.dismissed()
    }

    NumberAnimation {
        id: hideAnim
        target: root
        property: "opacity"
        to: 0
        duration: Theme.motion.fast
        easing.type: Theme.motion.easing.exit
    }

    Timer {
        id: dismissTimer
        interval: root.dismissAfter * 1000
        onTriggered: fadeOutAnim.start()
    }

    Item {
        id: contentFrame
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        anchors.leftMargin: Theme.space.l
        anchors.rightMargin: Theme.space.l
        height: contentRow.height
    }

    RowLayout {
        id: contentRow
        parent: contentFrame
        width: parent.width
        spacing: Theme.space.m

        Icon {
            objectName: root.objectName !== "" ? root.objectName + "Icon" : ""
            visible: root.iconSource != ""
            source: root.iconSource
            color: root.iconColor
            size: Theme.size.icon.xl
            Layout.preferredWidth: 24
            Layout.preferredHeight: 24
            Layout.alignment: Qt.AlignVCenter
        }

        CoreText {
            objectName: root.textObjectName
            Layout.fillWidth: true
            Layout.rightMargin: root.iconSource != ""
                && root.actionText === ""
                && !root.showsCloseButton
                ? 24
                : 0
            text: hideAnim.running ? root._displayedText : root.text
            // Banner text is a message, never markup. Without this the Text
            // default of AutoText would silently upgrade markup-looking
            // strings (an error can interpolate a filesystem path) to rich
            // text.
            textFormat: Text.PlainText
            color: root.textColor
            textStyle: root.messageTextStyle
            horizontalAlignment: root.iconSource != "" ? Text.AlignLeft : Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.WordWrap
        }

        LinkButton {
            id: actionButton
            objectName: root.objectName !== "" ? root.objectName + "ActionButton" : ""
            visible: root.actionText !== ""
            text: root.actionText
            textStyle: Theme.text.menuItemStrong
            textColor: Qt.rgba(root.textColor.r, root.textColor.g, root.textColor.b,
                actionButton.down ? 0.6 : actionButton.hovered ? 0.75 : 1)
            onClicked: root.actionTriggered()
        }

        Rectangle {
            visible: root.actionText !== "" && root.showsCloseButton
            Layout.preferredWidth: 1
            Layout.preferredHeight: 20
            color: Qt.rgba(root.textColor.r, root.textColor.g, root.textColor.b, 0.4)
        }

        IconButton {
            id: closeButton
            objectName: root.objectName !== "" ? root.objectName + "CloseButton" : ""
            visible: root.showsCloseButton
            size: 24
            iconSize: Theme.size.icon.s
            iconSource: "image://images/cross"
            iconColor: root.textColor
            hoverColor: root.textColor
            activeColor: root.textColor
            accessibleName: qsTr("Dismiss")
            background: Rectangle {
                radius: closeButton.backgroundRadius
                color: Qt.rgba(root.textColor.r, root.textColor.g, root.textColor.b,
                    closeButton.down ? 0.2 : closeButton.hovered ? 0.12 : 0)
            }
            onClicked: root.dismissed()
        }
    }
}
