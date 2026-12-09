#!/usr/bin/env python3
# Copyright (c) 2026 The Bitcoin Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.

"""Verify ENABLE_WALLET=OFF source exclusions in CMakeLists.txt stay accurate."""

from pathlib import Path
import re
import unittest


REPO_ROOT = Path(__file__).resolve().parents[2]
CMAKELISTS = REPO_ROOT / "CMakeLists.txt"
QML_ROOT = REPO_ROOT / "qml"

NO_WALLET_BLOCK_RE = re.compile(r"if\(NOT ENABLE_WALLET\)(.*?)endif\(\)", re.S)
EXCLUDE_REGEX_RE = re.compile(r'EXCLUDE REGEX "([^"]+)"')
WALLET_INCLUDE_RE = re.compile(r'#\s*include\s*[<"](interfaces/wallet\.h|wallet/)')


def cmake_regex_to_python(pattern: str) -> re.Pattern:
    return re.compile(pattern.replace("\\\\", "\\"))


def load_exclusions():
    text = CMAKELISTS.read_text(encoding="utf-8")
    match = NO_WALLET_BLOCK_RE.search(text)
    if not match:
        raise AssertionError("Missing if(NOT ENABLE_WALLET) block in CMakeLists.txt")
    raw_patterns = EXCLUDE_REGEX_RE.findall(match.group(1))
    return [(raw, cmake_regex_to_python(raw)) for raw in raw_patterns]


def qml_cpp_and_headers():
    files = sorted(list(QML_ROOT.rglob("*.cpp")) + list(QML_ROOT.rglob("*.h")))
    return [p.relative_to(REPO_ROOT).as_posix() for p in files]


class CMakeWalletGuardTests(unittest.TestCase):
    def test_no_stale_wallet_exclusion_regexes(self):
        exclusions = load_exclusions()
        files = qml_cpp_and_headers()
        stale = [raw for raw, rx in exclusions if not any(rx.search(path) for path in files)]
        self.assertEqual(stale, [], f"Stale ENABLE_WALLET=OFF EXCLUDE REGEX entries: {stale}")

    def test_no_unguarded_wallet_includes_when_wallet_disabled(self):
        exclusions = load_exclusions()
        files = qml_cpp_and_headers()
        offenders = []
        for rel in files:
            if rel.endswith(("androidnotifier.cpp", "androidnotifier.h")) or "/test/" in rel:
                continue
            if any(rx.search(rel) for _, rx in exclusions):
                continue
            source = (REPO_ROOT / rel).read_text(encoding="utf-8", errors="ignore")
            if WALLET_INCLUDE_RE.search(source) and "ENABLE_WALLET" not in source:
                offenders.append(rel)
        self.assertEqual(
            offenders,
            [],
            f"Wallet headers/sources missing ENABLE_WALLET guard or CMakeLists.txt exclusion: {offenders}",
        )


if __name__ == "__main__":
    unittest.main()
