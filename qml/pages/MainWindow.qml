// Copyright (c) 2021 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import org.bitcoincore.qt 1.0
import "../components"
import "../controls"
import "./node"
import "./wallet"

ApplicationWindow {
    id: appWindow
    objectName: "appWindow"
    title: qsTr("Bitcoin Core App")
    minimumWidth: SizeClass.windowMinimumWidth
    minimumHeight: 665
    color: Theme.color.background
    palette.window: Theme.color.surface1 // Context menu background
    palette.windowText: Theme.color.neutral8 // Menu item text and icons
    palette.dark: Theme.color.menuBorder // Menu border
    palette.mid: Theme.color.menuDivider // Menu separators
    palette.light: Theme.color.surface3 // Highlighted menu item background
    palette.midlight: Theme.color.surface3 // Pressed menu item background
    palette.disabled.windowText: Theme.color.disabledContent // Disabled item text and icons
    palette.disabled.light: Theme.color.surface1 // Disabled item highlight background
    palette.disabled.midlight: Theme.color.surface1 // Disabled item pressed background
    palette.highlight: Theme.color.selection // Text selection in fields
    palette.highlightedText: Theme.color.selectedText

    // The window starts hidden and is shown at the end of Component.onCompleted,
    // after the saved size has been applied (below). Applying the size while
    // hidden, before the first expose, lays the scene out exactly once at the
    // final size. That avoids the Qt 6.4.x Quick Layouts crash from resizing an
    // already-laid-out scene, and it avoids a live size binding pinned to
    // minimumWidth during construction (which loops popup layout on Qt 6.4).
    visible: false
    width: minimumWidth
    height: minimumHeight
    property bool walletAvailableForUi: AppMode.walletEnabled
    property bool appModeDesktopForUi: AppMode.isDesktop
    property bool nativeMenuAvailableForUi: true
    property bool preInitOnboardingRanForUi: false
    readonly property bool desktopWalletMode: walletAvailableForUi && appModeDesktopForUi
    readonly property bool waitForPostOnboardingWalletRoute: preInitOnboardingRanForUi && desktopWalletMode
    property bool postOnboardingWalletRouteResolved: false
    property bool shutdownInProgress: false
    property bool paymentUriDeliveryInFlight: false
    property bool paymentUriAnnounced: false
    // A request interrupted by leaving Send waits for Send; one interrupted by a wallet change does not.
    property bool paymentUriInterrupted: false
    property var paymentUriDeliveredWallet: null
    readonly property var menuEditTarget: appWindow.editTarget(appWindow.activeFocusItem)
    readonly property var menuWalletController: appWindow.desktopWalletMode ? walletController : null
    readonly property bool menuNavigationEnabled: main.depth === 1
        && (!appWindow.waitForPostOnboardingWalletRoute || appWindow.postOnboardingWalletRouteResolved)

    function routeToShell(method, argument) {
        const shell = main.depth === 1 ? main.currentItem : null
        if (shell && typeof shell[method] === "function") {
            if (argument === undefined) {
                shell[method]()
            } else {
                shell[method](argument)
            }
        }
    }

    function editTarget(target) {
        if (!target) {
            return null
        }
        let item = target
        while (item) {
            if (item.visible === false) {
                return null
            }
            item = item.parent
        }
        return typeof target.undo === "function"
                || typeof target.redo === "function"
                || typeof target.copy === "function"
                || typeof target.paste === "function"
            ? target
            : null
    }

    function invokeEditCommand(method) {
        const target = appWindow.editTarget(appWindow.activeFocusItem)
        if (!target || typeof target[method] !== "function") {
            return
        }
        target[method]()
    }

    function openSettings(section) {
        appWindow.routeToShell("openSettings", section)
    }

    function openWalletCreation() {
        if (!appWindow.menuNavigationEnabled) {
            return
        }
        walletCreationModal.open()
    }

    // Raised once per request. The flag is cleared when the queue moves on, so
    // a repeated URI is announced again while a retry is not.
    function announcePendingPaymentUri(popup) {
        if (appWindow.paymentUriAnnounced) {
            return
        }
        appWindow.paymentUriAnnounced = true
        popup.open()
    }

    function discardPendingPaymentUri() {
        paymentUriHandler.completePendingRequest()
    }

    // A queued request that cannot be delivered now is retried on wallet changes.
    function deliverPendingPaymentUri() {
        if (appWindow.paymentUriDeliveryInFlight || !paymentUriHandler.hasPendingRequest) {
            return
        }
        // Wallet creation covers the shell without changing the stack depth.
        if (walletCreationModal.visible) {
            return
        }
        if (!appWindow.walletAvailableForUi) {
            appWindow.announcePendingPaymentUri(paymentUriWalletDisabledPopup)
            return
        }
        if (!appWindow.desktopWalletMode || !walletController.initialized) {
            return
        }
        const shell = main.depth === 1 ? main.currentItem : null
        if (!shell || typeof shell.applyIncomingPaymentUri !== "function") {
            return
        }
        // selectedWallet is never null: an empty model stands in until a wallet
        // is open. Every swap before initialization resets the Send form.
        if (!walletController.isWalletLoaded) {
            if (!walletController.walletLoadInProgress && !shell.walletSelectionOpen()) {
                appWindow.announcePendingPaymentUri(paymentUriNoWalletPopup)
            }
            return
        }
        paymentUriNoWalletPopup.close()
        appWindow.paymentUriAnnounced = false
        const waitForSend = appWindow.paymentUriInterrupted
            && shell.viewForWallet(appWindow.paymentUriDeliveredWallet) !== null
        if (!shell.canAcceptPaymentUri(waitForSend)) {
            return
        }
        appWindow.paymentUriDeliveredWallet = walletController.selectedWallet
        //: Source of a payment request passed on the command line, inserted as %1 in messages such as "Payment request imported from %1".
        const source = qsTr("command line")
        appWindow.paymentUriDeliveryInFlight = true
        if (!shell.applyIncomingPaymentUri(paymentUriHandler.pendingRequest(), source)) {
            appWindow.paymentUriDeliveryInFlight = false
        }
    }

    function finishPendingPaymentUri(outcome) {
        if (!appWindow.paymentUriDeliveryInFlight) {
            return
        }
        appWindow.paymentUriDeliveryInFlight = false
        appWindow.paymentUriInterrupted = outcome === "interrupted"
            && appWindow.paymentUriDeliveredWallet === walletController.selectedWallet
        if (outcome !== "interrupted") {
            paymentUriHandler.completePendingRequest()
        }
        Qt.callLater(appWindow.deliverPendingPaymentUri)
    }

    function resolvePostOnboardingWalletRoute() {
        if (appWindow.postOnboardingWalletRouteResolved) {
            return
        }
        if (!appWindow.waitForPostOnboardingWalletRoute) {
            return
        }
        if (!walletController.initialized || !walletListModel.walletDirLoaded) {
            return
        }
        appWindow.postOnboardingWalletRouteResolved = true
        if (walletController.noWalletsFound) {
            main.currentItem.openNode()
            Qt.callLater(function() { walletCreationModal.openForOnboarding() })
        } else {
            Qt.callLater(appWindow.deliverPendingPaymentUri)
        }
    }

    AppSettings {
        id: windowSettings
        property real windowX
        property real windowY
        property real windowWidth
        property real windowHeight
    }

    onXChanged: if (visibility === Window.Windowed) windowSettings.windowX = x
    onYChanged: if (visibility === Window.Windowed) windowSettings.windowY = y
    onWidthChanged: if (visibility === Window.Windowed) windowSettings.windowWidth = width
    onHeightChanged: if (visibility === Window.Windowed) windowSettings.windowHeight = height


    Behavior on color {
        enabled: Theme.motion.animated
        ColorAnimation { duration: Theme.motion.normal }
    }

    Loader {
        active: appWindow.nativeMenuAvailableForUi
            && appWindow.appModeDesktopForUi
        sourceComponent: Component {
            Item {
                DesktopNativeMenuBar {
                    window: appWindow
                    actions: desktopMenuActions
                    active: true
                }
            }
        }
    }

    DesktopMenuActions {
        id: desktopMenuActions
        objectName: "desktopMenuActions"
        walletMode: appWindow.desktopWalletMode
        walletInitialized: appWindow.menuWalletController
            ? appWindow.menuWalletController.initialized
            : false
        walletLoaded: appWindow.menuWalletController
            ? appWindow.menuWalletController.isWalletLoaded
                && appWindow.menuWalletController.selectedWallet !== null
            : false
        walletBusy: appWindow.menuWalletController
            ? appWindow.menuWalletController.walletLoadInProgress
            : false
        canUndo: appWindow.menuEditTarget
            && typeof appWindow.menuEditTarget.undo === "function"
            && appWindow.menuEditTarget.canUndo === true
        canRedo: appWindow.menuEditTarget
            && typeof appWindow.menuEditTarget.redo === "function"
            && appWindow.menuEditTarget.canRedo === true
        canCopy: appWindow.menuEditTarget
            && typeof appWindow.menuEditTarget.copy === "function"
            && appWindow.menuEditTarget.selectedText
            && appWindow.menuEditTarget.selectedText.length > 0
        canPaste: appWindow.menuEditTarget
            && typeof appWindow.menuEditTarget.paste === "function"
            && appWindow.menuEditTarget.readOnly !== true
            && appWindow.menuEditTarget.enabled !== false
        navigationEnabled: appWindow.menuNavigationEnabled
        shuttingDown: appWindow.shutdownInProgress || nodeModel.fatalException
        fatalException: nodeModel.fatalException
        isMacOs: Qt.platform.os === "osx"
        amountsHidden: optionsModel.hideAmounts

        onCreateWalletRequested: appWindow.openWalletCreation()
        onCloseWalletRequested: appWindow.routeToShell("requestCloseWallet")
        onBackupWalletRequested: appWindow.routeToShell("startWalletBackup")
        onOpenUriRequested: appWindow.routeToShell("openUriImporter")
        onSignMessageRequested: appWindow.routeToShell("openSignVerifyMessage", SignVerifyMessage.SignTab)
        onVerifyMessageRequested: appWindow.routeToShell("openSignVerifyMessage", SignVerifyMessage.VerifyTab)
        onLoadPsbtRequested: appWindow.routeToShell("openPsbtImporter")
        onExitRequested: nodeModel.requestShutdown()
        onSettingsRequested: appWindow.openSettings("display")
        onUndoRequested: appWindow.invokeEditCommand("undo")
        onRedoRequested: appWindow.invokeEditCommand("redo")
        onCopyRequested: appWindow.invokeEditCommand("copy")
        onPasteRequested: appWindow.invokeEditCommand("paste")
        onToggleDisplayUnitRequested: optionsModel.displayUnit = optionsModel.displayUnit === BitcoinAmount.SAT
            ? BitcoinAmount.BTC : BitcoinAmount.SAT
        onToggleHideAmountsRequested: optionsModel.hideAmounts = !optionsModel.hideAmounts
        onMinimizeRequested: appWindow.showMinimized()
        onZoomRequested: {
            if (appWindow.visibility === Window.Maximized) {
                appWindow.showNormal()
            } else {
                appWindow.showMaximized()
            }
        }
        onMainWindowRequested: desktopTrayIconController.showMainWindow()
        onNodeRequested: appWindow.routeToShell("openNode")
        onActivityRequested: appWindow.routeToShell("openActivity")
        onSendRequested: appWindow.routeToShell("openSend")
        onReceiveRequested: appWindow.routeToShell("openReceive")
        onInformationRequested: appWindow.openNodeInformation()
        onConsoleRequested: appWindow.routeToShell("openConsole")
        onNetworkTrafficRequested: appWindow.routeToShell("openNetworkTraffic")
        onPeersRequested: appWindow.routeToShell("openPeers")
        onRpcDocumentationRequested: rpcDocumentationLinkPopup.openLink("https://bitcoincore.org/en/doc/")
        onAboutRequested: appWindow.openSettings("about")
    }

    // Tracks the previous visibility state to distinguish a user-initiated minimize
    // (Windowed → Minimized) from a WM restore transition (Hidden → Minimized).
    // The latter occurs when showNormal() calls setVisible(true) before
    // setWindowState(NoState); without this guard the onVisibilityChanged handler
    // would immediately re-hide the window, making tray-icon restore a no-op.
    property int m_prevVisibility: Window.AutomaticVisibility

    onClosing: (close) => {
        close.accepted = false
        if (!nodeModel.fatalException && desktopWindowBehaviorModel.shouldMinimizeWindowOnClose()) {
            showMinimized()
        } else {
            nodeModel.requestShutdown()
        }
    }

    onVisibilityChanged: function(visibility) {
        const prev = m_prevVisibility
        m_prevVisibility = visibility

        // Capture geometry once the window reaches its normal (Windowed) state.
        // The onWidthChanged/onHeightChanged writes only fire on a *change*, and
        // the size is set before the window is Windowed (the onCompleted self-
        // assign that breaks the size binding doesn't re-trigger them), so without
        // this the initial size is never saved (windowWidth/Height stay 0).
        if (visibility === Window.Windowed) {
            windowSettings.windowX = x
            windowSettings.windowY = y
            windowSettings.windowWidth = width
            windowSettings.windowHeight = height
        }

        if (visibility === Window.Minimized &&
                prev !== Window.Hidden &&
                desktopWindowBehaviorModel.shouldHideToTrayOnMinimize()) {
            desktopTrayIconController.hideMainWindow()
        }
    }

    Connections {
        target: desktopWindowBehaviorModel
        function onShowTrayIconChanged(show) {
            desktopTrayIconController.visible = AppMode.isDesktop && show
        }
    }

    Binding {
        target: desktopTrayIconController
        property: "windowVisible"
        value: appWindow.visible &&
               appWindow.visibility !== Window.Hidden &&
               appWindow.visibility !== Window.Minimized
    }

    Connections {
        target: desktopTrayIconController
        function onShowRequested() {
            desktopTrayIconController.showMainWindow()
        }
        function onHideRequested() {
            desktopTrayIconController.hideMainWindow()
        }
        function onQuitRequested() {
            nodeModel.requestShutdown()
        }
    }

    PageStack {
        id: main
        objectName: "mainPageStack"
        enabled: !appWindow.shutdownInProgress && !nodeModel.fatalException
        initialItem: appWindow.desktopWalletMode ? desktopWallets : node
        anchors.fill: parent
        focus: true
        Keys.onReleased: (event) => {
            if (event.key == Qt.Key_Back) {
                nodeModel.requestShutdown()
                event.accepted = true
            }
        }
    }

    Connections {
        target: nodeModel
        function onFatalExceptionChanged() {
            if (!nodeModel.fatalException) return
            appWindow.showNormal()
            appWindow.raise()
            appWindow.requestActivate()
        }
        function onRequestedShutdown() {
            appWindow.shutdownInProgress = true
            main.clear()
            main.push(shutdown)
        }
    }

    AlertPopup {
        id: paymentUriNoWalletPopup
        objectName: "paymentUriNoWalletPopup"
        parent: Overlay.overlay
        //: Title of the notice shown when a payment request arrives and no wallet is open to receive it.
        title: qsTr("No wallet open")
        //: Message of the notice shown when a payment request arrives and no wallet is open. The request is kept until a wallet is opened or created.
        message: qsTr("A payment request is waiting. Open or create a wallet to review it.")
        messageObjectName: "paymentUriNoWalletMessage"

        AlertAction {
            //: Button in the no wallet notice that drops the waiting payment request. No wallet or Send form is changed.
            text: qsTr("Discard")
            role: AlertAction.Cancel
            buttonObjectName: "paymentUriNoWalletDiscardButton"
            onTriggered: appWindow.discardPendingPaymentUri()
        }

        AlertAction {
            //: Button in the no wallet notice that lists existing wallets to open. The payment request waits for the wallet.
            text: qsTr("Open wallet")
            buttonObjectName: "paymentUriNoWalletOpenButton"
            onTriggered: {
                appWindow.paymentUriAnnounced = false
                appWindow.routeToShell("toggleWalletSelection")
            }
        }

        AlertAction {
            //: Button in the no wallet notice that starts creating a new wallet. The payment request waits for the wallet.
            text: qsTr("Create wallet")
            buttonObjectName: "paymentUriNoWalletCreateButton"
            onTriggered: {
                appWindow.paymentUriAnnounced = false
                appWindow.openWalletCreation()
            }
        }
    }

    AlertPopup {
        id: paymentUriWalletDisabledPopup
        objectName: "paymentUriWalletDisabledPopup"
        parent: Overlay.overlay
        //: Title of the notice shown when a payment request arrives but the application runs without wallet support.
        title: qsTr("Payment request ignored")
        //: Message of the notice shown when a payment request arrives but the application runs without wallet support. The request is dropped.
        message: qsTr("This application was started without wallet support, so the payment request cannot be processed.")
        messageObjectName: "paymentUriWalletDisabledMessage"

        AlertAction {
            //: Button that closes the notice about a payment request that cannot be processed without wallet support.
            text: qsTr("OK")
            // Escape goes through this action too, so the next request is reported.
            role: AlertAction.Neutral
            buttonObjectName: "paymentUriWalletDisabledOkButton"
            onTriggered: appWindow.discardPendingPaymentUri()
        }
    }

    NodeRuntimeDialog {
        parent: Overlay.overlay
    }

    NodeFatalErrorPopup {
        parent: Overlay.overlay
    }

    // One of each for the whole window: the menu bar and every
    // NodeStatusActions open these.
    NodeInformationPopup {
        id: nodeInformationPopup
        parent: Overlay.overlay
    }

    NodeWarningsPopup {
        id: nodeWarningsPopup
        parent: Overlay.overlay
    }

    ExternalPopup {
        id: rpcDocumentationLinkPopup
        objectName: "rpcDocumentationLinkPopup"
        parent: Overlay.overlay
    }

    function openNodeInformation() {
        nodeInformationPopup.open()
    }

    function openNodeWarnings() {
        nodeWarningsPopup.open()
    }

    Connections {
        target: appWindow.desktopWalletMode ? walletController : null
        function onInitializedChanged() {
            appWindow.resolvePostOnboardingWalletRoute()
            Qt.callLater(appWindow.deliverPendingPaymentUri)
        }
        function onNoWalletsFoundChanged() {
            appWindow.resolvePostOnboardingWalletRoute()
        }
        function onSelectedWalletChanged() {
            Qt.callLater(appWindow.deliverPendingPaymentUri)
        }
        function onIsWalletLoadedChanged() {
            Qt.callLater(appWindow.deliverPendingPaymentUri)
        }
        function onWalletLoadInProgressChanged() {
            Qt.callLater(appWindow.deliverPendingPaymentUri)
        }
        function onWalletMigrationInProgressChanged() {
            Qt.callLater(appWindow.deliverPendingPaymentUri)
        }
    }

    Connections {
        target: paymentUriHandler
        function onPendingRequestChanged() {
            appWindow.paymentUriAnnounced = false
            appWindow.paymentUriInterrupted = false
            Qt.callLater(appWindow.deliverPendingPaymentUri)
        }
    }

    Connections {
        target: appWindow.desktopWalletMode ? walletListModel : null
        function onWalletDirLoadedChanged() {
            appWindow.resolvePostOnboardingWalletRoute()
        }
    }

    Component {
        id: desktopWallets
        DesktopWallets {
            objectName: "desktopWalletsPage"
            onAddWallet: {
                walletCreationModal.open()
            }
            onPaymentRequestOutcome: (outcome) => appWindow.finishPendingPaymentUri(outcome)
            onPaymentRequestAcceptable: Qt.callLater(appWindow.deliverPendingPaymentUri)
            onActiveViewChanged: Qt.callLater(appWindow.deliverPendingPaymentUri)
            onWalletSelectionClosed: Qt.callLater(appWindow.deliverPendingPaymentUri)
        }
    }

    WalletCreationModal {
        id: walletCreationModal
        parent: Overlay.overlay
        onFinished: function(openActivity, wallet) {
            if (openActivity) appWindow.routeToShell("openWallet", wallet)
        }
        onAboutToShow: {
            paymentUriNoWalletPopup.close()
            appWindow.paymentUriAnnounced = false
        }
        onClosed: Qt.callLater(appWindow.deliverPendingPaymentUri)
    }

    Component {
        id: shutdown
        Shutdown {}
    }

    Component.onCompleted: {
        // Apply the saved geometry once, while the window is still hidden, then
        // show it. Sizing before the first expose lays the scene out a single
        // time at the final size: there is no live size binding to oscillate and
        // no resize of an already-laid-out scene (which crashes Qt 6.4 Quick
        // Layouts). Position is restored imperatively; moving a window does not
        // relayout its contents.
        if (windowSettings.windowWidth > 0) {
            width = windowSettings.windowWidth
        }
        if (windowSettings.windowHeight > 0) {
            height = windowSettings.windowHeight
        }
        if (windowSettings.windowWidth > 0 && windowSettings.windowHeight > 0) {
            x = windowSettings.windowX
            y = windowSettings.windowY
        }
        visible = true
        if (appWindow.desktopWalletMode) {
            nodeModel.startNodeInitializionThread()
            if (appWindow.waitForPostOnboardingWalletRoute) {
                Qt.callLater(appWindow.resolvePostOnboardingWalletRoute)
            }
        }
        Qt.callLater(appWindow.deliverPendingPaymentUri)
    }

    Component {
        id: node
        PageStack {
            id: nodeStack
            vertical: true
            initialItem: node

            function resetToRoot() {
                peerTableModel.stopAutoRefresh()
                if (nodeStack.depth > 1) {
                    nodeStack.pop(null, StackView.Immediate)
                }
            }

            function openSettings(section) {
                nodeStack.resetToRoot()
                const page = nodeStack.push(settingsPage, {}, StackView.Immediate)
                if (section && page) {
                    page.selectSection(section)
                }
            }

            function openNode() {
                nodeStack.resetToRoot()
            }

            function openPeers() {
                nodeStack.resetToRoot()
                peerTableModel.startAutoRefresh()
                nodeStack.push(peersPage, {}, StackView.Immediate)
            }

            function openConsole() {
                nodeStack.openSettings("rpc-console")
            }

            function openNetworkTraffic() {
                nodeStack.openSettings("network-traffic")
            }
            Component {
                id: node
                NodeRunner {
                    onSettingsClicked: {
                        nodeStack.push(settingsPage)
                    }
                    onPeersClicked: {
                        peerTableModel.startAutoRefresh()
                        nodeStack.push(peersPage)
                    }
                }
            }
            Component {
                id: settingsPage
                SettingsView {
                    wallet: typeof walletController !== "undefined" && walletController.isWalletLoaded
                        ? walletController.selectedWallet : null
                    activeWalletName: wallet ? wallet.name : ""
                    onDoneClicked: nodeStack.pop()
                }
            }
            Component {
                id: peersPage
                PeersView {
                    onBack: {
                        nodeStack.pop()
                        peerTableModel.stopAutoRefresh()
                    }
                }
            }
        }
    }
}
