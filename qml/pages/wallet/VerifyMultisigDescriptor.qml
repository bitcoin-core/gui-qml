// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15

import org.bitcoincore.qt 1.0

import "../../controls"
import "../../components"

// Checks a multisig descriptor received from a coordinator against this
// wallet before anyone imports it: what the setup is, which keys are this
// wallet's, and the first addresses every cosigner should see. Nothing is
// imported or stored.
SettingsPage {
    id: root
    objectName: "verifyMultisigDescriptorPage"

    property WalletQmlModel wallet: null
    property var analysis: wallet ? wallet.descriptorAnalysisModel : null
    readonly property bool reviewing: !!root.analysis && root.analysis.hasResult

    title: qsTr("Verify multisig descriptor")
    backButtonObjectName: "verifyMultisigDescriptorBackButton"
    maximumContentWidth: 706
    contentSpacing: Theme.space.xxl

    // The input and the review replace each other, so move keyboard focus into
    // the review; otherwise it stays on a hidden button and Tab restarts from
    // the top of the window.
    function verify() {
        if (root.analysis && root.analysis.analyze(descriptorText.text)) {
            Qt.callLater(root.focusReview)
        }
    }

    // Focus the verdict, not a control further down: the page scrolls to keep
    // the focused item in view, and on a short window that would scroll the
    // verdict and any warnings out of sight. Tab goes on from there.
    function focusReview() {
        if (verdictBanner.focusAction()) return
        reviewStart.forceActiveFocus(Qt.OtherFocusReason)
    }

    function editDescriptor() {
        if (root.analysis) root.analysis.clear()
        descriptorText.field.forceActiveFocus(Qt.TabFocusReason)
    }

    function clearAll() {
        descriptorText.text = ""
        if (root.analysis) root.analysis.clear()
        descriptorText.field.forceActiveFocus(Qt.TabFocusReason)
    }

    function ownershipText(ownership) {
        switch (ownership) {
        //: Label next to a multisig key that this wallet holds and can sign with.
        case DescriptorAnalysisModel.Mine: return qsTr("Yours")
        //: Label next to a multisig key this wallet knows but has no private key for.
        case DescriptorAnalysisModel.WatchOnly: return qsTr("Watch-only")
        //: Label next to a multisig key the wallet can only check after it is unlocked with its password.
        case DescriptorAnalysisModel.Unknown: return qsTr("Locked")
        //: Label next to a multisig key that belongs to another cosigner.
        default: return qsTr("Not yours")
        }
    }

    function ownershipColor(ownership) {
        switch (ownership) {
        case DescriptorAnalysisModel.Mine: return Theme.color.success
        case DescriptorAnalysisModel.WatchOnly: return Theme.color.info
        case DescriptorAnalysisModel.Unknown: return Theme.color.warning
        default: return Theme.color.neutral7
        }
    }

    // One sentence that says what the user is looking at, in the order they
    // need it: is it a setup we recognize, and is this wallet part of it.
    function verdictText() {
        const a = root.analysis
        if (!a || !a.hasResult) return ""
        if (!a.recognized) return qsTr("This descriptor is not a recognized multisig setup. Don't use it before you know why.")
        //: %1-of-%2: signatures required out of the number of cosigners, e.g. "2-of-3".
        if (a.hasUnknownKeys) return qsTr("This is a %1-of-%2 multisig. Unlock the wallet to check which keys are yours.").arg(a.threshold).arg(a.cosignerCount)
        if (a.mineCount === 0) return qsTr("This is a %1-of-%2 multisig, but none of its keys belongs to this wallet. If you are a cosigner, check that you selected the right wallet.").arg(a.threshold).arg(a.cosignerCount)
        if (a.mineCount === 1) return qsTr("This is a %1-of-%2 multisig, and one of its keys is yours.").arg(a.threshold).arg(a.cosignerCount)
        return qsTr("This is a %1-of-%2 multisig, and %3 of its keys are yours. One person holding several keys can sign for several cosigners.").arg(a.threshold).arg(a.cosignerCount).arg(a.mineCount)
    }

    function verdictTone() {
        const a = root.analysis
        if (!a || !a.recognized) return ToastBanner.Error
        if (a.hasUnknownKeys) return ToastBanner.Info
        if (a.mineCount === 1) return ToastBanner.Success
        return ToastBanner.Warning
    }

    Component.onCompleted: {
        if (root.analysis) root.analysis.clear()
    }

    // A descriptor can carry private keys: don't keep it once the page closes.
    Component.onDestruction: {
        descriptorText.text = ""
        if (root.analysis) root.analysis.clear()
    }

    // Which wallet's keys the descriptor is checked against: a wrong wallet
    // would report "none of its keys is yours".
    FormSection {
        objectName: "verifyMultisigDescriptorWalletSection"
        Layout.fillWidth: true

        ValueRow {
            objectName: "verifyMultisigDescriptorWalletRow"
            Layout.fillWidth: true
            showDivider: false
            title: qsTr("Wallet")
            value: root.wallet ? root.wallet.displayName : ""
        }
    }

    // Enter the descriptor.
    FormSection {
        id: inputSection
        objectName: "verifyMultisigDescriptorInputSection"
        visible: !root.reviewing
        Layout.fillWidth: true

        ColumnLayout {
            Layout.fillWidth: true
            Layout.margins: inputSection.contentInset
            spacing: Theme.space.xl

            PageHeading {
                Layout.fillWidth: true
                description: qsTr("Before you import a multisig wallet, check the descriptor you received on this device. It shows the setup, which keys are yours, and the first addresses to compare with your cosigners. Nothing is imported.")
            }

            LabeledTextView {
                id: descriptorText
                objectName: "verifyMultisigDescriptorEntry"
                Layout.fillWidth: true
                label: qsTr("Descriptor")
                fieldObjectName: "verifyMultisigDescriptorField"
                placeholderText: "wsh(sortedmulti(2,[fingerprint/48h/0h/0h/2h]xpub…/<0;1>/*,…))#checksum"
                wrapMode: TextEdit.WrapAnywhere
                fieldTextStyle: Theme.text.monoCaption
                fieldBackgroundColor: Theme.color.surface2
                // Grow with the descriptor so all of it, checksum included,
                // can be read and checked; the page scrolls instead.
                fieldHeight: Math.max(132, descriptorText.field.implicitHeight)
                onTextEdited: if (root.analysis) root.analysis.clear()
            }

            CoreText {
                objectName: "verifyMultisigDescriptorErrorText"
                visible: !!root.analysis && root.analysis.errorText.length > 0 && !passphrasePopup.opened
                Layout.fillWidth: true
                text: root.analysis ? root.analysis.errorText : ""
                color: Theme.color.dangerText
                textStyle: Theme.text.caption
                wrap: true
                horizontalAlignment: Text.AlignLeft
            }

            // Stacks on narrow widths so neither label is cut.
            GridLayout {
                Layout.fillWidth: true
                columns: width < SizeClass.stackColumnsMax ? 1 : 2
                columnSpacing: Theme.space.ml
                rowSpacing: Theme.space.ml

                PrimaryButton {
                    objectName: "verifyMultisigDescriptorButton"
                    Layout.fillWidth: true
                    //: Button that checks the pasted multisig descriptor against this wallet. Nothing is imported.
                    text: qsTr("Verify descriptor")
                    enabled: !!root.analysis && descriptorText.text.trim().length > 0
                    onClicked: root.verify()
                }

                NeutralButton {
                    objectName: "verifyMultisigDescriptorClearButton"
                    buttonSize: NeutralButton.Large
                    Layout.fillWidth: true
                    text: qsTr("Clear all")
                    onClicked: root.clearAll()
                }
            }
        }
    }

    // Review the result.
    ToastBanner {
        id: verdictBanner
        objectName: "verifyMultisigDescriptorVerdict"
        textObjectName: "verifyMultisigDescriptorVerdictText"
        visible: root.reviewing
        shown: root.reviewing
        Layout.fillWidth: true
        tone: root.verdictTone()
        text: root.verdictText()
        actionText: root.reviewing && root.analysis.hasUnknownKeys ? qsTr("Unlock…") : ""
        onActionTriggered: {
            passphrasePopup.errorText = ""
            passphrasePopup.open()
        }

        // Where keyboard focus lands when the review appears. It covers the
        // banner, so the page keeps the verdict in view, and a screen reader
        // reads the verdict out.
        Item {
            id: reviewStart
            objectName: "verifyMultisigDescriptorReviewStart"
            anchors.fill: parent
            Accessible.role: Accessible.StaticText
            Accessible.name: verdictBanner.text
        }
    }

    ToastBanner {
        objectName: "verifyMultisigDescriptorPrivateKeysBanner"
        visible: root.reviewing && root.analysis.hasPrivateKeys
        shown: visible
        Layout.fillWidth: true
        tone: ToastBanner.Warning
        text: qsTr("This descriptor contains private keys: whoever has it can sign with them. A descriptor from a coordinator should only contain public keys.")
    }

    FormSection {
        id: issuesSection
        objectName: "verifyMultisigDescriptorIssues"
        visible: root.reviewing && root.analysis.issues.length > 0
        Layout.fillWidth: true
        title: qsTr("Problems found")

        // Each problem is a full sentence that explains a risk, so it wraps
        // instead of eliding like a row title would.
        ColumnLayout {
            Layout.fillWidth: true
            Layout.margins: issuesSection.contentInset
            spacing: Theme.space.ml

            Repeater {
                model: root.reviewing ? root.analysis.issues : []
                delegate: CoreText {
                    objectName: "verifyMultisigDescriptorIssue" + index
                    required property int index
                    required property string modelData
                    Layout.fillWidth: true
                    text: modelData
                    color: Theme.color.dangerText
                    textStyle: Theme.text.description
                    wrap: true
                    horizontalAlignment: Text.AlignLeft
                }
            }
        }
    }

    FormSection {
        objectName: "verifyMultisigDescriptorSetup"
        visible: root.reviewing && root.analysis.recognized
        Layout.fillWidth: true
        title: qsTr("Setup")

        ValueRow {
            objectName: "verifyMultisigDescriptorThresholdRow"
            Layout.fillWidth: true
            title: qsTr("Signatures required")
            //: Signatures needed to spend out of the total number of cosigners, e.g. "2 of 3".
            value: root.reviewing ? qsTr("%1 of %2").arg(root.analysis.threshold).arg(root.analysis.cosignerCount) : ""
        }
        ValueRow {
            objectName: "verifyMultisigDescriptorAddressTypeRow"
            Layout.fillWidth: true
            title: qsTr("Address type")
            value: root.reviewing ? root.analysis.addressType : ""
            // Long values: wrap, and go under the title on narrow widths, so
            // neither the title nor the value is cut.
            valueWrap: true
            stacksTrailingItem: width < SizeClass.stackColumnsMax
        }
        ValueRow {
            objectName: "verifyMultisigDescriptorKeyOrderRow"
            Layout.fillWidth: true
            title: qsTr("Key order")
            //: Sorted: the keys are sorted before building each address (sortedmulti), so the order cosigners list them in doesn't matter. As listed: the order in the descriptor matters.
            value: root.reviewing && root.analysis.sorted ? qsTr("Sorted") : qsTr("As listed")
        }
        ValueRow {
            objectName: "verifyMultisigDescriptorKeyPathRow"
            visible: root.reviewing && root.analysis.keyPath.length > 0
            Layout.fillWidth: true
            title: qsTr("Taproot key path")
            value: root.reviewing ? root.analysis.keyPath : ""
            valueWrap: true
            stacksTrailingItem: width < SizeClass.stackColumnsMax
        }
        ValueRow {
            objectName: "verifyMultisigDescriptorCanSignRow"
            Layout.fillWidth: true
            showDivider: false
            title: qsTr("This wallet can sign")
            value: !root.reviewing ? ""
                : root.analysis.signState === DescriptorAnalysisModel.Yes ? qsTr("Yes")
                : root.analysis.signState === DescriptorAnalysisModel.No ? qsTr("No")
                : qsTr("Unlock to check")
        }
    }

    FormSection {
        objectName: "verifyMultisigDescriptorKeys"
        visible: root.reviewing
        Layout.fillWidth: true
        title: root.reviewing && root.analysis.recognized ? qsTr("Cosigner keys") : qsTr("Keys")
        description: qsTr("Check each key against what the cosigner shared with you. Fingerprints only help tell keys apart; compare the full key.")

        Repeater {
            model: root.reviewing ? root.analysis.keys : []
            delegate: FormRow {
                id: keyRow
                objectName: "verifyMultisigDescriptorKey" + index
                required property int index
                required property var modelData
                Layout.fillWidth: true
                //: Numbered key of a multisig descriptor, e.g. "Key 2". Problems refer to keys by this number.
                title: qsTr("Key %1").arg(modelData.number)
                //: %1 is the 8-hex-digit master key fingerprint a cosigner key comes from.
                description: modelData.fingerprint !== undefined ? qsTr("Fingerprint %1").arg(modelData.fingerprint)
                    //: The key in the descriptor doesn't say which master key and path it comes from.
                    : qsTr("No origin information")
                // On its own line: a path wraps badly next to the fingerprint on narrow widths.
                supportingText: modelData.originPath || ""
                showDivider: index < root.analysis.keys.length - 1
                trailingItem: StatusPill {
                    objectName: "verifyMultisigDescriptorKeyOwnership" + keyRow.index
                    text: root.ownershipText(keyRow.modelData.ownership)
                    accentColor: root.ownershipColor(keyRow.modelData.ownership)
                }
                bodyItem: SelectableText {
                    objectName: "verifyMultisigDescriptorKeyText" + keyRow.index
                    Layout.fillWidth: true
                    text: keyRow.modelData.key || ""
                    textStyle: Theme.text.monoCaption
                    wrapMode: TextEdit.WrapAnywhere
                }
            }
        }
    }

    FormSection {
        id: addressesSection
        objectName: "verifyMultisigDescriptorAddresses"
        // Only for a recognized setup: comparing addresses of a descriptor
        // with problems would suggest it is fine to use.
        visible: root.reviewing && root.analysis.recognized && root.analysis.firstAddresses.length > 0
        Layout.fillWidth: true
        title: qsTr("Compare with your cosigners")
        description: qsTr("Every cosigner should see these same addresses on their own device. Compare them in full, over a channel where you know who you are talking to.")
        footerText: qsTr("Matching addresses are a quick check. To be certain everyone has the same setup, compare the whole descriptor.")

        Repeater {
            id: addressRepeater
            model: root.reviewing ? root.analysis.firstAddresses : []
            delegate: FormRow {
                id: addressRow
                readonly property Item focusTarget: addressLabel
                objectName: "verifyMultisigDescriptorAddress" + index
                required property int index
                required property var modelData
                Layout.fillWidth: true
                title: modelData.label
                showDivider: index < root.analysis.firstAddresses.length - 1
                bodyItem: AddressLabel {
                    id: addressLabel
                    objectName: "verifyMultisigDescriptorAddressLabel" + addressRow.index
                    Layout.fillWidth: true
                    address: addressRow.modelData.address
                    surfaceLevel: 1
                    textStyle: Theme.text.monoCaption
                }
            }
        }
    }

    // Stacks on narrow widths so neither label is cut.
    GridLayout {
        visible: root.reviewing
        Layout.fillWidth: true
        columns: width < SizeClass.stackColumnsMax ? 1 : 2
        columnSpacing: Theme.space.ml
        rowSpacing: Theme.space.ml

        NeutralButton {
            id: editButton
            objectName: "verifyMultisigDescriptorEditButton"
            buttonSize: NeutralButton.Large
            Layout.fillWidth: true
            //: Button that goes back to the pasted descriptor to change it.
            text: qsTr("Edit descriptor")
            onClicked: root.editDescriptor()
        }

        NeutralButton {
            objectName: "verifyMultisigDescriptorNewButton"
            buttonSize: NeutralButton.Large
            Layout.fillWidth: true
            //: Button that clears the result and the field to check a different descriptor.
            text: qsTr("Verify another")
            onClicked: root.clearAll()
        }
    }

    WalletPassphrasePopup {
        id: passphrasePopup
        parent: Overlay.overlay
        popupObjectName: "verifyMultisigDescriptorPassphrasePopup"
        passphraseFieldObjectName: "verifyMultisigDescriptorPassphraseField"
        errorTextObjectName: "verifyMultisigDescriptorPassphraseErrorText"
        cancelButtonObjectName: "verifyMultisigDescriptorPassphraseCancelButton"
        confirmButtonObjectName: "verifyMultisigDescriptorPassphraseConfirmButton"
        titleText: qsTr("Enter wallet password")
        descriptionText: qsTr("Enter the wallet password to check which keys are yours. The wallet is locked again afterwards.")
        confirmText: qsTr("Unlock and check")
        busyConfirmText: qsTr("Checking…")
        onSubmitted: (passphrase) => {
            passphrasePopup.busy = true
            const done = root.analysis.analyzeWithPassphrase(descriptorText.text, passphrase)
            passphrasePopup.busy = false
            if (done) {
                passphrasePopup.close()
                // The popup hands focus back to "Unlock…", which is gone now.
                Qt.callLater(root.focusReview)
                return
            }
            passphrasePopup.errorText = root.analysis.errorText
        }
    }
}
