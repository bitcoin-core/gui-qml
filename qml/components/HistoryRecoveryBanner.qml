// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import org.bitcoincore.qt 1.0
import "../controls"

// Not dismissable: the wallet stays incomplete until the rescan ends.
InfoBanner {
    id: root

    enum Purpose { Activity, Receive, Send }

    property var wallet: null
    property int purpose: HistoryRecoveryBanner.Purpose.Activity
    readonly property string recovery: wallet && wallet.historyRecovery ? wallet.historyRecovery : ""
    readonly property int progress: wallet && wallet.historyRecoveryProgress !== undefined ? wallet.historyRecoveryProgress : -1
    readonly property bool running: recovery === "running"

    visible: purpose === HistoryRecoveryBanner.Purpose.Activity
        ? recovery.length > 0
        : !!wallet && wallet.newAddressesPaused === true
    contentMargin: Theme.space.l
    bannerLayout: SizeClass.isCompact(width) ? InfoBanner.Layout.Vertical : InfoBanner.Layout.Horizontal
    title: running ? qsTr("Finishing this wallet's import") : qsTr("This wallet's import didn't finish")
    message: {
        switch (purpose) {
        case HistoryRecoveryBanner.Purpose.Receive:
            if (!running) return qsTr("The search for this wallet's older transactions stopped before the end. New addresses are paused until it finishes, so one that was already used isn't given out again.")
            return progress >= 0
                //: %1 is how much of the blockchain has been searched, in percent.
                ? qsTr("New addresses are paused until the app finishes looking for this wallet's older transactions, so one that was already used isn't given out again. %1% done.").arg(progress)
                : qsTr("New addresses are paused until the app finishes looking for this wallet's older transactions, so one that was already used isn't given out again.")
        case HistoryRecoveryBanner.Purpose.Send:
            if (!running) return qsTr("The search for this wallet's older transactions stopped before the end. Sending is paused until it finishes, so change doesn't go to an address that was already used.")
            return progress >= 0
                //: %1 is how much of the blockchain has been searched, in percent.
                ? qsTr("Sending is paused until the app finishes looking for this wallet's older transactions, so change doesn't go to an address that was already used. %1% done.").arg(progress)
                : qsTr("Sending is paused until the app finishes looking for this wallet's older transactions, so change doesn't go to an address that was already used.")
        default:
            if (running) return progress >= 0
                //: %1 is how much of the blockchain has been searched, in percent.
                ? qsTr("The app closed while it was looking for this wallet's transactions. Older ones may be missing until the search ends. %1% done.").arg(progress)
                : qsTr("The app closed while it was looking for this wallet's transactions. Older ones may be missing until the search ends.")
            return recovery === "failed"
                ? qsTr("The search for this wallet's older transactions stopped before the end, so some may be missing.")
                : qsTr("The app closed before all of this wallet's descriptors were added, so some addresses and transactions may be missing. Import it again into a new wallet.")
        }
    }
    primaryButtonText: recovery === "failed" ? qsTr("Try again") : ""
    primaryButtonOutlined: true
    onPrimaryClicked: walletController.retryHistoryRecovery(root.wallet)
}
