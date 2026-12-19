#!/usr/bin/env python3
# Copyright (c) 2026 The Bitcoin Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Send silent payments through QML and scan the original and replacement transactions."""

from decimal import Decimal
import os
import re
import sys
from unittest.mock import patch

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "bitcoin", "test", "functional"))

from qml_process_checks import report_gui_failure
from qml_test_send_receive import assert_receiver_output, wait_for_wallet_balance
from qml_wallet_test_lib import WalletFlowHarness, rpc_call
from test_framework.address import ADDRESS_BCRT1_P2WSH_OP_TRUE
from test_framework.bip352 import make_sp_addr, scan
from test_framework.messages import COIN, tx_from_hex
from test_framework.script import CScript
from test_framework.script_util import output_key_to_p2tr_script
from test_framework.util import assert_raises_message
from test_framework.wallet_util import generate_keypair


WALLET_NAME = "silentpayments_sender"
WALLET_PASSWORD = "silent payments test password"


class SilentPaymentRecipient:
    def __init__(self):
        scan_key, _ = generate_keypair()
        spend_key, self.spend_pubkey = generate_keypair()
        self.address = make_sp_addr(scan_key, spend_key)
        self.scan_privkey = scan_key.get_bytes()

    def assert_received(self, port, tx, amount):
        inputs = []
        for index, txin in enumerate(tx.vin):
            prevout = rpc_call(port, "gettxout", [f"{txin.prevout.hash:064x}", txin.prevout.n, False])
            witness = tx.wit.vtxinwit[index].scriptWitness.stack
            inputs.append((txin.prevout, CScript(txin.scriptSig), witness, bytes.fromhex(prevout["scriptPubKey"]["hex"])))
        matches = scan(inputs, [out.scriptPubKey for out in tx.vout], self.scan_privkey, self.spend_pubkey)
        assert len(matches) == 1, (self.address, matches)
        script = output_key_to_p2tr_script(bytes.fromhex(matches[0]["output"]))
        assert [out.nValue for out in tx.vout if out.scriptPubKey == script] == [amount], (self.address, tx.vout)


def assert_wallet_locked(port, tx_hex):
    assert_raises_message(
        RuntimeError, "Please enter the wallet passphrase",
        rpc_call, port, "signrawtransactionwithwallet", [tx_hex], wallet=WALLET_NAME,
    )


def open_review(gui, port, *, sweep=False):
    coin = rpc_call(port, "listunspent", wallet=WALLET_NAME)[0]
    probe_tx_hex = rpc_call(port, "createrawtransaction", [
        [{"txid": coin["txid"], "vout": coin["vout"]}],
        {ADDRESS_BCRT1_P2WSH_OP_TRUE: 1},
    ])
    gui.wait_for_property("sendReviewButton", "enabled", True, timeout_ms=20000)
    gui.click("sendReviewButton")
    if sweep:
        gui.wait_for_property("sendReviewSweepAlert", "opened", True)
        gui.click("sendReviewSweepConfirmButton")
    gui.wait_for_property("reviewPassphrasePopup", "opened", True)
    gui.set_text("reviewPassphraseField", WALLET_PASSWORD)
    gui.click("reviewPassphraseConfirmButton")
    gui.wait_for_property("transactionReviewPopup", "opened", True, timeout_ms=20000)
    gui.wait_for_property("sendTransactionReviewSendButton", "enabled", True)
    assert_wallet_locked(port, probe_tx_hex)


def displayed_btc_to_sats(text):
    match = re.fullmatch(r"(-?[0-9]+(?:\.[0-9]{1,8})?) BTC", text)
    assert match, f"Expected an amount in BTC, got {text!r}"
    return int(Decimal(match[1]) * COIN)


def reviewed_amount(gui, index, address):
    row = f"sendTransactionReviewRecipient{index}"
    assert "".join(gui.get_property(row, "description").split()) == address
    return displayed_btc_to_sats(gui.get_text(row + "Amount"))


def send_reviewed(gui, *, sweep=False):
    gui.click("sendTransactionReviewSendButton")
    if sweep:
        gui.wait_for_property("sendSweepAlert", "opened", True)
        gui.click("sendSweepConfirmButton")
    gui.wait_for_page("sendCompletePage", timeout_ms=20000)
    return gui.get_property("sendCompletePage", "txid")


def reload_activity(gui, port):
    rpc_call(port, "unloadwallet", [WALLET_NAME])
    gui.wait_for_property("walletBadge", "noWalletLoaded", True, timeout_ms=20000)
    rpc_call(port, "loadwallet", [WALLET_NAME])
    gui.wait_for_property("walletBadge", "text", WALLET_NAME, timeout_ms=20000)
    gui.wait_for_property("walletBadge", "loading", False, timeout_ms=20000)
    gui.click("activityTabButton")
    gui.wait_for_property("activitySearchField", "visible", True)


def open_payment(gui, address, expected_txid, *, original_txid=None):
    gui.set_text("activitySearchField", address)
    gui.wait_for_property("activityFilterProxyModel", "searchText", address)
    max_count = 2 if original_txid is not None else 1
    count = gui.wait_for_property("activityListView", "count", lambda count: 0 < count <= max_count, timeout_ms=20000)
    gui.invoke("activityListView", "forceLayout")
    txids = []
    for row in range(count):
        gui.set_property("activityListView", "currentIndex", row)
        txids.append(gui.get_property("activityListView", "currentItem.model.txid"))
    assert expected_txid in txids, f"Search for {address} returned {txids}, expected {expected_txid}"
    if count == 2:
        assert original_txid in txids, f"Search for {address} returned {txids}, expected {original_txid} alongside {expected_txid}"
    gui.click_list_item("activityListView", txids.index(expected_txid), "activityRowOpenButton")
    gui.wait_for_property("activityStack", "currentItem.objectName", "activityDetailsPage")
    gui.wait_for_property("activityStack", "busy", False)
    opened_txid = gui.get_property("activityStack", "currentItem.txid")
    assert opened_txid == expected_txid, f"Search for {address} opened {opened_txid}, expected {expected_txid}"


def test_multiple_recipients(gui, port, fallback):
    ordinary = ADDRESS_BCRT1_P2WSH_OP_TRUE
    first, second = SilentPaymentRecipient(), SilentPaymentRecipient()
    gui.click("sendTabButton")
    gui.wait_for_page("sendPage")
    gui.set_text("sendAddressInput", ordinary)
    gui.set_text("sendAmountInput", "1")
    gui.click("sendAddRecipientButton")
    gui.set_text("sendAddressInput", first.address)
    gui.set_text("sendAmountInput", "2")
    gui.click("sendAddRecipientButton")
    gui.click("sendOptionsButton")
    gui.wait_for_property("sendOptionsPopup", "opened", True)
    gui.click("sendOptionsOpenPaymentRequestButton")
    gui.wait_for_property("sendUriImportPopup", "opened", True)
    gui.set_text("sendUriImportInput", f"bitcoin:{fallback}?sp={second.address}&amount=3")
    gui.click("sendUriImportApplyButton")
    gui.wait_for_property("sendUriImportPopup", "visible", False)

    open_review(gui, port)
    for index, address in enumerate((ordinary, first.address, second.address)):
        amount = reviewed_amount(gui, index, address)
        assert amount == (index + 1) * COIN, (address, amount)
    txid = send_reviewed(gui)
    payment = rpc_call(port, "gettransaction", [txid], wallet=WALLET_NAME)
    tx = tx_from_hex(payment["hex"])
    assert len(tx.vout) == 4, tx.vout
    assert Decimal(str(payment["amount"])) == -6, payment["amount"]
    assert_receiver_output(port, txid, ordinary, COIN)
    first.assert_received(port, tx, 2 * COIN)
    second.assert_received(port, tx, 3 * COIN)

    reload_activity(gui, port)
    for recipient in (first, second):
        open_payment(gui, recipient.address, txid)
        gui.click("activityDetailsBackButton")
        gui.wait_for_property("activityStack", "currentItem.objectName", "activityPage")
        gui.wait_for_property("activityStack", "busy", False)


def test_use_maximum_and_bump(gui, port):
    reserved, *available = rpc_call(port, "listunspent", wallet=WALLET_NAME)
    outpoint = {"txid": reserved["txid"], "vout": reserved["vout"]}
    rpc_call(port, "lockunspent", [False, [outpoint], True], wallet=WALLET_NAME)
    input_total = sum(Decimal(str(coin["amount"])) * COIN for coin in available)
    recipient = SilentPaymentRecipient()
    gui.click("sendTabButton")
    gui.wait_for_page("sendPage")
    gui.set_text("sendAddressInput", recipient.address)
    gui.wait_for_property("sendUseMaximumButton", "enabled", True)
    gui.click("sendUseMaximumButton")
    open_review(gui, port, sweep=True)
    amount = reviewed_amount(gui, 0, recipient.address)
    fee = displayed_btc_to_sats(gui.get_property("sendTransactionReviewFee", "value"))
    assert amount + fee == input_total, (amount, fee, input_total)
    txid = send_reviewed(gui, sweep=True)
    payment = rpc_call(port, "gettransaction", [txid], wallet=WALLET_NAME)
    original = tx_from_hex(payment["hex"])
    assert len(original.vout) == 1, original.vout
    assert -Decimal(str(payment["fee"])) * COIN == fee
    recipient.assert_received(port, original, amount)

    reload_activity(gui, port)
    rpc_call(port, "lockunspent", [True, [outpoint]], wallet=WALLET_NAME)
    open_payment(gui, recipient.address, txid)
    gui.wait_for_property("activityDetailsPage", "canBump", True, timeout_ms=20000)
    gui.wait_for_property("speedUpBanner", "width", lambda width: width > 0)
    gui.wait_for_property("speedUpBannerPrimaryButton", "visible", True)
    gui.wait_for_property("speedUpBannerPrimaryButton", "enabled", True)
    gui.click("speedUpBannerPrimaryButton")
    gui.wait_for_property("speedUpPassphrasePopup", "opened", True)
    gui.set_text("speedUpPassphraseField", WALLET_PASSWORD)
    gui.click("speedUpPassphraseConfirmButton")
    gui.wait_for_property("speedUpPassphrasePopup", "visible", False)
    gui.wait_for_property("updateTransactionButton", "enabled", True)
    assert_wallet_locked(port, payment["hex"])
    assert rpc_call(port, "getrawmempool") == [txid]
    shown_fee = displayed_btc_to_sats(gui.get_text("speedUpNewFeeRowValue"))
    gui.click("updateTransactionButton")
    gui.wait_for_property("speedUpCompletePopup", "opened", True, timeout_ms=20000)
    replacement_txid = gui.get_property("speedUpCompletePopup", "txid")
    assert replacement_txid != txid
    assert rpc_call(port, "getrawmempool") == [replacement_txid]
    replacement = rpc_call(port, "gettransaction", [replacement_txid], wallet=WALLET_NAME)
    assert replacement["amount"] == payment["amount"], (payment["amount"], replacement["amount"])
    replacement_fee = -Decimal(str(replacement["fee"])) * COIN
    assert replacement_fee == shown_fee, f"Speed up showed {shown_fee} sats for a replacement fee of {replacement_fee} sats"
    assert replacement_fee > fee
    bumped = tx_from_hex(replacement["hex"])
    assert len(bumped.vin) > len(original.vin), (original.vin, bumped.vin)
    recipient.assert_received(port, bumped, amount)

    reload_activity(gui, port)
    open_payment(gui, recipient.address, replacement_txid, original_txid=txid)


def run_test():
    harness = WalletFlowHarness("qml_test_silentpayments", port_offset=150)
    try:
        with patch.dict(os.environ, {"LC_ALL": "C.UTF-8", "LANG": "en-US"}):
            harness.start_gui()
        gui = harness.driver
        port = harness.gui_rpc_port
        gui.wait_for_property("walletBadge", "loading", False, timeout_ms=20000)
        rpc_call(port, "createwallet", {"wallet_name": WALLET_NAME, "passphrase": WALLET_PASSWORD})
        gui.wait_for_property("walletBadge", "text", WALLET_NAME, timeout_ms=20000)
        mining_address = rpc_call(port, "getnewaddress", {"address_type": "bech32"}, wallet=WALLET_NAME)
        rpc_call(port, "generatetoaddress", [101, mining_address])
        wait_for_wallet_balance(port, WALLET_NAME, minimum_balance=50)
        test_multiple_recipients(gui, port, mining_address)
        print("Mixed silent payment and history search passed.")
        rpc_call(port, "generatetoaddress", [1, mining_address])
        test_use_maximum_and_bump(gui, port)
        print("Silent payment using maximum and fee bump with an additional input passed.")
    except Exception:
        report_gui_failure(harness.gui_process, "silent payments")
        raise
    finally:
        harness.stop()


if __name__ == "__main__":
    run_test()
