#!/usr/bin/env python3
# Copyright (c) 2026 The Bitcoin Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Static guard enforcing sole-owner gateways for Core interfaces and QSettings."""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
QML_DIR = ROOT / "qml"

# Files allowed to reference interfaces::Node / interfaces::Chain in session callbacks or startup helpers.
NODE_ALLOWED = {
    "qml/bitcoin.cpp",
    "qml/bitcoinqmlapplication.h",
    "qml/core_settings.h",
    "qml/core_settings.cpp",
    "qml/initexecutor.cpp",
    "qml/models/banlistmodel.cpp",
    "qml/models/blockclockhistory.h",
    "qml/models/blockclockhistory.cpp",
    "qml/models/core_settings_model.h",
    "qml/models/networktraffictower.cpp",
    "qml/models/nodemodel.cpp",
    "qml/models/options_model.h",
    "qml/models/options_model.cpp",
    "qml/models/peerlistmodel.cpp",
    "qml/models/psbtqmlmodel.cpp",
    "qml/models/rpccommandexecutor.h",
    "qml/models/rpccommandexecutor.cpp",
    "qml/models/rpcconsolemodel.cpp",
    "qml/models/walletlistmodel.cpp",
    "qml/models/walletqmlmodel.cpp",
    "qml/nodesession.h",
    "qml/nodesession.cpp",
    "qml/walletqmlcontroller.cpp",
}

# Files allowed to include <QSettings> or construct QSettings directly (startup / migration / PreferencesStore).
QSETTINGS_ALLOWED = {
    "qml/bitcoin.cpp",
    "qml/datadir.cpp",
    "qml/globalsettings.h",
    "qml/guiargs.cpp",
    "qml/legacy_settings_migration.cpp",
    "qml/models/preferencesstore.h",
    "qml/models/preferencesstore.cpp",
    "qml/models/settings_keys.h",
}

# Files allowed to reference interfaces::Wallet in session callbacks or core-strand helpers.
WALLET_ALLOWED = {
    "qml/walletsession.h",
    "qml/walletsession.cpp",
    "qml/walletqmlcontroller.h",
    "qml/walletqmlcontroller.cpp",
    "qml/models/addresslistmodel.h",
    "qml/models/addresslistmodel.cpp",
    "qml/models/bumptransactionmodel.cpp",
    "qml/models/coinslistmodel.cpp",
    "qml/models/psbtqmlmodel.cpp",
    "qml/models/signverifymessagemodel.cpp",
    "qml/models/transactionactivitymodel.h",
    "qml/models/transactionactivitymodel.cpp",
    "qml/models/walletbackupmodel.cpp",
    "qml/models/walletqmlmodel.h",
    "qml/models/walletqmlmodel.cpp",
    "qml/models/walletsecuritymodel.cpp",
    "qml/models/walletunlock.h",
    "qml/models/walletunlock.cpp",
}

# Only sole-owner gateways, the startup application bootstrap, and the stack-scoped
# core-strand relock guard may hold interfaces::Node / Chain / Wallet / WalletLoader members.
RAW_INTERFACE_MEMBER_ALLOWED = {
    "qml/bitcoinqmlapplication.h",
    "qml/nodesession.h",
    "qml/walletsession.h",
    "qml/models/walletunlock.h",
}

NODE_MEMBER_RE = re.compile(r"\binterfaces::(?:Node|Chain)\s*[&*]")
WALLET_MEMBER_RE = re.compile(r"\binterfaces::Wallet\s*[&*]")
QSETTINGS_RE = re.compile(r"#include\s*<QSettings>|(?<!class\s)\bQSettings\s*(?!&|::)")
RAW_INTERFACE_MEMBER_RE = re.compile(
    r"^\s*(?:std::unique_ptr<\s*interfaces::(?:Wallet|Node|Chain|WalletLoader)\s*>|"
    r"interfaces::(?:Wallet|Node|Chain|WalletLoader)\s*[*&])\s+m_",
    re.MULTILINE,
)
FORBIDDEN_ACCESSORS_RE = re.compile(r"\b(?:transitionalWallet|unsafeNodeForStrand|unsafeWalletForCoreStrand)\b")


def main() -> int:
    errors: list[str] = []
    for path in sorted(QML_DIR.rglob("*")):
        if path.suffix not in {".h", ".cpp"}:
            continue
        rel = path.relative_to(ROOT).as_posix()
        text = path.read_text(encoding="utf-8", errors="ignore")
        if rel not in NODE_ALLOWED and NODE_MEMBER_RE.search(text):
            errors.append(f"{rel}: direct interfaces::Node/Chain reference outside allowed gateways")
        if rel not in WALLET_ALLOWED and WALLET_MEMBER_RE.search(text):
            errors.append(f"{rel}: direct interfaces::Wallet reference outside WalletSession")
        if rel not in QSETTINGS_ALLOWED and QSETTINGS_RE.search(text):
            errors.append(f"{rel}: direct QSettings usage outside PreferencesStore")
        if rel not in RAW_INTERFACE_MEMBER_ALLOWED and RAW_INTERFACE_MEMBER_RE.search(text):
            errors.append(f"{rel}: raw Core interface member field outside sole-owner gateways")
        if FORBIDDEN_ACCESSORS_RE.search(text):
            errors.append(f"{rel}: forbidden transitional/unsafe raw interface accessor")

    test_dir = ROOT / "test"
    if test_dir.exists():
        for path in sorted(test_dir.rglob("*")):
            if path.suffix not in {".h", ".cpp", ".qml"}:
                continue
            text = path.read_text(encoding="utf-8", errors="ignore")
            if FORBIDDEN_ACCESSORS_RE.search(text):
                rel = path.relative_to(ROOT).as_posix()
                errors.append(f"{rel}: forbidden transitional/unsafe raw interface accessor")

    if errors:
        print("Core interface ownership check failed:", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1
    print("Core interface ownership check passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
