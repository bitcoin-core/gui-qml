#!/usr/bin/env python3
# Copyright (c) 2026 The Bitcoin Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Static guard enforcing sole-owner gateways for Core interfaces and QSettings."""

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
QML_DIR = ROOT / "qml"

# Sole owners allowed to hold or invoke interfaces::Node / interfaces::Chain.
NODE_ALLOWED = {
    "qml/bitcoin.cpp",
    "qml/bitcoinqmlapplication.h",
    "qml/core_settings.h",
    "qml/core_settings.cpp",
    "qml/models/core_settings_model.h",
    "qml/nodesession.h",
    "qml/nodesession.cpp",
    "qml/initexecutor.cpp",
    "qml/models/nodemodel.cpp",
    "qml/models/networktraffictower.cpp",
    "qml/models/peerlistmodel.cpp",
    "qml/models/banlistmodel.cpp",
    "qml/models/rpcconsolemodel.cpp",
    "qml/models/rpccommandexecutor.h",
    "qml/models/rpccommandexecutor.cpp",
    "qml/models/options_model.h",
    "qml/models/options_model.cpp",
    "qml/models/blockclockhistory.h",
    "qml/models/blockclockhistory.cpp",
    # Wallet files still being migrated in Phases 3-6:
    "qml/walletqmlcontroller.h",
    "qml/walletqmlcontroller.cpp",
    "qml/models/walletlistmodel.h",
    "qml/models/walletlistmodel.cpp",
    "qml/models/walletqmlmodel.h",
    "qml/models/walletqmlmodel.cpp",
    "qml/models/psbtqmlmodel.h",
    "qml/models/psbtqmlmodel.cpp",
    "qml/models/sendrecipient.h",
    "qml/models/sendrecipient.cpp",
}

# Sole owners allowed to include <QSettings> or construct QSettings directly.
QSETTINGS_ALLOWED = {
    "qml/bitcoin.cpp",
    "qml/datadir.cpp",
    "qml/globalsettings.h",
    "qml/globalsettings.cpp",
    "qml/guiargs.cpp",
    "qml/legacy_settings_migration.cpp",
    "qml/models/preferencesstore.h",
    "qml/models/preferencesstore.cpp",
    "qml/models/settings_keys.h",
    "qml/models/options_model.cpp",
    "qml/models/desktopwindowbehaviormodel.cpp",
}

# Sole owners allowed to hold or invoke interfaces::Wallet.
WALLET_ALLOWED = {
    "qml/walletsession.h",
    "qml/walletsession.cpp",
    "qml/walletqmlcontroller.h",
    "qml/walletqmlcontroller.cpp",
    "qml/models/addresslistmodel.h",
    "qml/models/addresslistmodel.cpp",
    "qml/models/coinslistmodel.cpp",
    "qml/models/transactionactivitymodel.h",
    "qml/models/transactionactivitymodel.cpp",
    # Wallet models still being migrated in Phases 5-6:
    "qml/models/walletqmlmodel.h",
    "qml/models/walletqmlmodel.cpp",
    "qml/models/walletunlock.h",
    "qml/models/walletunlock.cpp",
    "qml/models/bumptransactionmodel.h",
    "qml/models/bumptransactionmodel.cpp",
    "qml/models/signverifymessagemodel.h",
    "qml/models/signverifymessagemodel.cpp",
    "qml/models/psbtqmlmodel.h",
    "qml/models/psbtqmlmodel.cpp",
}

NODE_MEMBER_RE = re.compile(r"\binterfaces::(?:Node|Chain)\s*[&*]")
WALLET_MEMBER_RE = re.compile(r"\binterfaces::Wallet\s*[&*]")
QSETTINGS_RE = re.compile(r"#include\s*<QSettings>|\bQSettings\s*(?!&)")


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

    if errors:
        print("Core interface ownership check failed:", file=sys.stderr)
        for err in errors:
            print(f"  - {err}", file=sys.stderr)
        return 1
    print("Core interface ownership check passed.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
