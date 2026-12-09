// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
import QtQuick 2.15

// Presentation fixture. The production owner/factory and Native timing are
// exercised separately through the existing C++ unit/integration runners.
QtObject {
    enum State { WaitingReady, Ready, Delivering, RecheckingDelivery, Stopping, Stopped, Forwarding }
    property int state: DesktopRequestModel.WaitingReady
    property int pendingCount: 0
    property bool canInspect: false
    property bool canDismiss: false
    property bool canRecheck: false
    property string error: ""
    property PaymentImportOperation pendingRequest: null
    readonly property bool hasPendingRequest: pendingRequest !== null
    readonly property bool pendingRequestLoading: pendingRequest !== null && pendingRequest.pending
    readonly property bool canContinue: pendingRequest !== null && !pendingRequest.pending && pendingRequest.state === PaymentImportOperation.Inspecting
    readonly property string pendingRequestText: pendingRequest ? pendingRequest.address : ""
    property int takenCount: 0
    property var beforeReturn: null
    function takePendingRequest(receiver) {
        const original = pendingRequest
        if (!original) return null
        pendingRequest = null
        takenCount++
        if (beforeReturn) beforeReturn(receiver)
        return original
    }
    function closePendingRequest() { if (pendingRequest) pendingRequest.cancel(); pendingRequest = null }
    function inspectNext() {}
    function dismiss() {}
    function recheck() {}
}
