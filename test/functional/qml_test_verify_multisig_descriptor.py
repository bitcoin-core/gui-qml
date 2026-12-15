#!/usr/bin/env python3
# Copyright (c) 2026 The Bitcoin Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""End-to-end GUI tests for verifying a multisig descriptor before import."""

import argparse
import os
from datetime import datetime

from qml_test_wallet_settings import (
    WALLET_PASSWORD,
    dismiss_create_wallet_wizard,
    load_wallet,
    open_wallet_settings,
    prepare_managed_wallet,
    run_case,
    select_wallet,
)
from qml_wallet_test_lib import rpc_call


ACCOUNT_PATH = "m/48h/1h/0h/2h"


def parse_args():
    parser = argparse.ArgumentParser(
        description="Verify multisig descriptor GUI functional test",
        add_help=True,
    )
    parser.add_argument(
        "--save-screenshots",
        action="store_true",
        help="Save a PNG at each GUI checkpoint under test/artifacts/",
    )
    return parser.parse_args()


def make_screenshot_root():
    repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    timestamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    screenshot_root = os.path.join(repo_root, "test", "artifacts", f"qml_test_verify_multisig_descriptor-{timestamp}")
    os.makedirs(screenshot_root, exist_ok=True)
    return screenshot_root


def key_expression(port, wallet, private=False):
    """Return "[fingerprint/path]xpub" (or the xprv) for the wallet's multisig account."""
    derived = rpc_call(port, "derivehdkey", {"path": ACCOUNT_PATH, "private": private}, wallet=wallet)
    origin = derived["origin"]
    return f"{origin}{derived['xprv'] if private else derived['xpub']}"


def with_checksum(port, descriptor):
    # getdescriptorinfo's "descriptor" holds only the first path of a
    # multipath descriptor, so keep the original and add its checksum.
    return f"{descriptor}#{rpc_call(port, 'getdescriptorinfo', [descriptor])['checksum']}"


def multisig(port, threshold, keys, path="<0;1>"):
    body = ",".join(f"{key}/{path}/*" for key in keys)
    return with_checksum(port, f"wsh(sortedmulti({threshold},{body}))")


def first_address(port, threshold, keys, branch):
    """Index 0 of one path, derived from a single-path copy of the setup."""
    return rpc_call(port, "deriveaddresses", [multisig(port, threshold, keys, path=str(branch)), [0, 0]])[0]


def create_cosigner(port, name):
    """Create another participant's wallet, keep its key expression and
    private key, then unload it so it doesn't stay selected in the GUI."""
    rpc_call(port, "createwallet", {"wallet_name": name})
    public, private = key_expression(port, name), key_expression(port, name, private=True)
    rpc_call(port, "unloadwallet", [name])
    return public, private


def verify(gui, descriptor):
    gui.set_text("verifyMultisigDescriptorField", descriptor)
    gui.wait_for_property("verifyMultisigDescriptorButton", "enabled", True, timeout_ms=5000)
    gui.click("verifyMultisigDescriptorButton")


def verify_new(gui, descriptor):
    gui.click("verifyMultisigDescriptorNewButton")
    gui.wait_for_property("verifyMultisigDescriptorInputSection", "visible", True, timeout_ms=5000)
    verify(gui, descriptor)
    gui.wait_for_property("verifyMultisigDescriptorVerdict", "visible", True, timeout_ms=10000)


def assert_in_view(gui, object_name):
    """Fail unless the item is fully inside the visible part of the page,
    without scrolling."""
    page = "verifyMultisigDescriptorPage"
    top = gui.get_property(page, "scrollArea.contentY") - gui.get_property(page, "contentLayout.y")
    bottom = top + gui.get_property(page, "scrollArea.height")
    y = gui.get_property(object_name, "y")
    height = gui.get_property(object_name, "height")
    assert top <= y and y + height <= bottom, f"{object_name} at {y}..{y + height}, visible {top}..{bottom}"


def ownership(gui, index):
    return gui.get_property(f"verifyMultisigDescriptorKeyOwnership{index}", "text")


def case_verify_multisig_descriptor(harness, checkpoints):
    wallet_name = "alice"
    prepare_managed_wallet(harness, wallet_name, WALLET_PASSWORD)

    harness.start_gui()
    gui = harness.driver
    harness.finish_onboarding()
    dismiss_create_wallet_wizard(gui)
    load_wallet(gui, harness, wallet_name)
    port = harness.gui_rpc_port

    # The cosigners' keys. Alice's needs the wallet unlocked to derive; the
    # wallet is locked again before the GUI checks the descriptor.
    rpc_call(port, "walletpassphrase", [WALLET_PASSWORD, 60], wallet=wallet_name)
    alice = key_expression(port, wallet_name)
    rpc_call(port, "walletlock", [], wallet=wallet_name)
    bob, _ = create_cosigner(port, "bob")
    carol, carol_private = create_cosigner(port, "carol")
    dave, _ = create_cosigner(port, "dave")
    select_wallet(gui, wallet_name)
    setup = multisig(port, 2, [alice, bob, carol])
    receive = first_address(port, 2, [alice, bob, carol], 0)
    change = first_address(port, 2, [alice, bob, carol], 1)

    open_wallet_settings(gui)
    gui.click("walletVerifyMultisigDescriptorRow")
    gui.wait_for_page("verifyMultisigDescriptorPage", timeout_ms=10000)
    assert gui.get_property("verifyMultisigDescriptorWalletRowValue", "text") == wallet_name
    # The smallest window the app allows: results must stay in view there.
    gui.set_property("appWindow", "width", 800)
    gui.set_property("appWindow", "height", 665)
    gui.wait_for_property("appWindow", "height", 665, timeout_ms=5000)
    checkpoints.checkpoint("empty", gui)

    # The field grows with the descriptor, so all of it, checksum included,
    # can be read.
    gui.set_text("verifyMultisigDescriptorField", setup)
    gui.wait_for_property("verifyMultisigDescriptorField", "height",
                          lambda height: height >= gui.get_property("verifyMultisigDescriptorField", "implicitHeight"),
                          timeout_ms=5000)

    # Locked wallet: Alice's key has a hardened origin path, so it can't be
    # checked until the wallet is unlocked.
    verify(gui, setup)
    gui.wait_for_property("verifyMultisigDescriptorVerdict", "visible", True, timeout_ms=10000)
    # The input is gone, so keyboard focus moves to the review's first control.
    gui.wait_for_property("verifyMultisigDescriptorVerdictActionButton", "activeFocus", True, timeout_ms=5000)
    assert "Unlock the wallet" in gui.get_text("verifyMultisigDescriptorVerdictText")
    owners = [ownership(gui, i) for i in range(3)]
    assert owners.count("Locked") == 1 and owners.count("Not yours") == 2, owners
    assert gui.get_property("verifyMultisigDescriptorCanSignRowValue", "text") == "Unlock to check"
    checkpoints.checkpoint("locked wallet", gui)

    gui.click("verifyMultisigDescriptorVerdictActionButton")
    gui.wait_for_property("verifyMultisigDescriptorPassphrasePopup", "opened", True, timeout_ms=5000)
    gui.set_text("verifyMultisigDescriptorPassphraseField", "wrong password")
    gui.click("verifyMultisigDescriptorPassphraseConfirmButton")
    gui.wait_for_property("verifyMultisigDescriptorPassphraseErrorText", "visible", True, timeout_ms=5000)
    checkpoints.checkpoint("wrong password", gui)
    gui.set_text("verifyMultisigDescriptorPassphraseField", WALLET_PASSWORD)
    gui.click("verifyMultisigDescriptorPassphraseConfirmButton")
    gui.wait_for_property("verifyMultisigDescriptorPassphrasePopup", "opened", False, timeout_ms=10000)

    # Recognized 2-of-3 with one key of this wallet, and the wallet locked again.
    assert "one of its keys is yours" in gui.get_text("verifyMultisigDescriptorVerdictText")
    # Focus goes to the verdict, which stays in view, not to a control further
    # down that would scroll it away.
    gui.wait_for_property("verifyMultisigDescriptorReviewStart", "activeFocus", True, timeout_ms=5000)
    assert_in_view(gui, "verifyMultisigDescriptorVerdict")
    owners = [ownership(gui, i) for i in range(3)]
    assert owners.count("Yours") == 1 and owners.count("Not yours") == 2, owners
    assert gui.get_property("verifyMultisigDescriptorThresholdRowValue", "text") == "2 of 3"
    assert gui.get_property("verifyMultisigDescriptorAddressTypeRowValue", "text") == "Native SegWit (P2WSH)"
    assert gui.get_property("verifyMultisigDescriptorCanSignRowValue", "text") == "Yes"
    assert gui.get_property("verifyMultisigDescriptorAddressLabel0", "address") == receive
    assert gui.get_property("verifyMultisigDescriptorAddressLabel1", "address") == change
    assert gui.get_property("verifyMultisigDescriptorIssues", "visible") is False
    assert rpc_call(port, "getwalletinfo", wallet=wallet_name)["unlocked_until"] == 0
    checkpoints.checkpoint("recognized and yours", gui)

    # A setup this wallet is not part of.
    verify_new(gui, multisig(port, 2, [bob, carol, dave]))
    assert "none of its keys belongs to this wallet" in gui.get_text("verifyMultisigDescriptorVerdictText")
    assert gui.get_property("verifyMultisigDescriptorCanSignRowValue", "text") == "No"
    checkpoints.checkpoint("not a cosigner", gui)

    # The same key in two slots: not recognized, and the problem names both keys.
    verify_new(gui, multisig(port, 2, [bob, bob, carol]))
    assert "not a recognized multisig setup" in gui.get_text("verifyMultisigDescriptorVerdictText")
    assert gui.get_property("verifyMultisigDescriptorIssues", "visible") is True
    assert gui.get_property("verifyMultisigDescriptorAddresses", "visible") is False
    assert "Keys 1 and 2 are the same key" in gui.get_property("verifyMultisigDescriptorIssue0", "text")
    gui.wait_for_property("verifyMultisigDescriptorReviewStart", "activeFocus", True, timeout_ms=5000)
    assert_in_view(gui, "verifyMultisigDescriptorVerdict")
    assert_in_view(gui, "verifyMultisigDescriptorIssues")
    checkpoints.checkpoint("repeated key", gui)

    # A coordinator descriptor should never carry a cosigner's private key.
    verify_new(gui, multisig(port, 2, [bob, carol_private, dave]))
    assert gui.get_property("verifyMultisigDescriptorPrivateKeysBanner", "visible") is True
    checkpoints.checkpoint("private keys", gui)

    # Text that doesn't parse stays in the field with the parser's error.
    gui.click("verifyMultisigDescriptorNewButton")
    gui.wait_for_property("verifyMultisigDescriptorInputSection", "visible", True, timeout_ms=5000)
    assert gui.get_property("verifyMultisigDescriptorField", "activeFocus") is True
    verify(gui, "wsh(sortedmulti(2,not-a-key))")
    gui.wait_for_property("verifyMultisigDescriptorErrorText", "visible", True, timeout_ms=5000)
    assert gui.get_text("verifyMultisigDescriptorField") == "wsh(sortedmulti(2,not-a-key))"
    checkpoints.checkpoint("parse error", gui)


def run_test(args):
    screenshot_root = make_screenshot_root() if args.save_screenshots else None
    if screenshot_root:
        print(f"Checkpoint screenshots will be saved under: {screenshot_root}")
    return run_case(
        "qml_verify_multisig",
        460,
        case_verify_multisig_descriptor,
        save_screenshots=args.save_screenshots,
        screenshot_root=screenshot_root,
    )


if __name__ == "__main__":
    raise SystemExit(run_test(parse_args()))
