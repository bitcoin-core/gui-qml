#!/usr/bin/env python3
# Copyright (c) 2026 The Bitcoin Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.

"""Guard production QML views against raw unstyled Qt controls and legacy TextButton."""

from pathlib import Path
import re
import unittest


REPO_ROOT = Path(__file__).resolve().parents[2]
QML_ROOT = REPO_ROOT / "qml"
VIEW_DIRS = (QML_ROOT / "pages", QML_ROOT / "components")

RAW_BUTTON_RE = re.compile(r"^\s*Button\s*\{")
RAW_DIALOG_RE = re.compile(r"^\s*Dialog\s*\{")
RAW_PANE_RE = re.compile(r"^\s*Pane\s*\{")
RAW_POPUP_RE = re.compile(r"^\s*Popup\s*\{")
RAW_BUSY_INDICATOR_RE = re.compile(r"^\s*BusyIndicator\s*\{")
TEXT_BUTTON_RE = re.compile(r"\bTextButton\b")
BACKGROUND_RE = re.compile(r"^\s*background\s*:")
VISIBLE_FALSE_RE = re.compile(r"^\s*visible\s*:\s*false\b")

# Custom-styled controls that intentionally subclass Button with explicit Theme styling.
CUSTOM_STYLED_BUTTON_FILES = {
    "qml/pages/wallet/WalletBadge.qml",
}

# Hidden automation hooks that are never rendered visually.
HIDDEN_AUTOMATION_BUTTON_FILES = {
    "qml/pages/wallet/SendCreate.qml",
}


def iter_qml_files(roots):
    for root in roots:
        for path in sorted(root.rglob("*.qml")):
            yield path


def strip_line_comment(line: str) -> str:
    return line.split("//", 1)[0]


def block_slice(lines, start_index: int):
    depth = 0
    started = False
    collected = []
    for line in lines[start_index:]:
        code = strip_line_comment(line)
        collected.append(code)
        depth += code.count("{") - code.count("}")
        if code.count("{") > 0:
            started = True
        if started and depth <= 0:
            break
    return collected


class QmlDesignSystemGuardTests(unittest.TestCase):
    def test_text_button_is_removed(self):
        self.assertFalse((QML_ROOT / "controls" / "TextButton.qml").exists())
        offenders = []
        for path in sorted(QML_ROOT.rglob("*")):
            if path.suffix not in {".qml", ".qrc"}:
                continue
            text = path.read_text(encoding="utf-8")
            for lineno, line in enumerate(text.splitlines(), start=1):
                if TEXT_BUTTON_RE.search(strip_line_comment(line)):
                    offenders.append(f"{path.relative_to(REPO_ROOT)}:{lineno}")
        self.assertEqual(offenders, [], f"Removed TextButton referenced in: {offenders}")

    def test_no_raw_qt_dialogs_in_views(self):
        offenders = []
        for path in iter_qml_files(VIEW_DIRS):
            for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
                if RAW_DIALOG_RE.match(strip_line_comment(line)):
                    offenders.append(f"{path.relative_to(REPO_ROOT)}:{lineno}")
        self.assertEqual(offenders, [], f"Raw Dialog found (use AlertPopup or DialogPopup): {offenders}")

    def test_no_raw_qt_busy_indicators_in_views(self):
        offenders = []
        for path in iter_qml_files(VIEW_DIRS):
            rel = path.relative_to(REPO_ROOT).as_posix()
            for idx, line in enumerate(path.read_text(encoding="utf-8").splitlines()):
                if RAW_BUSY_INDICATOR_RE.match(strip_line_comment(line)):
                    offenders.append(f"{rel}:{idx + 1}")
        self.assertEqual(offenders, [], f"Raw BusyIndicator found (use SpinningIndicator): {offenders}")

    def test_no_visible_raw_qt_buttons_in_views(self):
        offenders = []
        for path in iter_qml_files(VIEW_DIRS):
            rel = path.relative_to(REPO_ROOT).as_posix()
            lines = path.read_text(encoding="utf-8").splitlines()
            for idx, line in enumerate(lines):
                if not RAW_BUTTON_RE.match(strip_line_comment(line)):
                    continue
                if rel in CUSTOM_STYLED_BUTTON_FILES:
                    block = block_slice(lines, idx)
                    if any(BACKGROUND_RE.match(b) for b in block):
                        continue
                if rel in HIDDEN_AUTOMATION_BUTTON_FILES:
                    block = block_slice(lines, idx)
                    if any(VISIBLE_FALSE_RE.match(b) for b in block):
                        continue
                offenders.append(f"{rel}:{idx + 1}")
        self.assertEqual(
            offenders,
            [],
            f"Raw Button found in views (use PrimaryButton, NeutralButton, LinkButton, or IconButton): {offenders}",
        )

    def test_panes_and_popups_in_views_declare_explicit_background(self):
        offenders = []
        for path in iter_qml_files(VIEW_DIRS):
            rel = path.relative_to(REPO_ROOT).as_posix()
            lines = path.read_text(encoding="utf-8").splitlines()
            for idx, line in enumerate(lines):
                code = strip_line_comment(line)
                if not (RAW_PANE_RE.match(code) or RAW_POPUP_RE.match(code)):
                    continue
                block = block_slice(lines, idx)
                if not any(BACKGROUND_RE.match(b) for b in block):
                    offenders.append(f"{rel}:{idx + 1}")
        self.assertEqual(
            offenders,
            [],
            f"Unstyled Pane/Popup without explicit background found in views: {offenders}",
        )


if __name__ == "__main__":
    unittest.main()
