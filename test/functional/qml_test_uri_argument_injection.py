#!/usr/bin/env python3
# Copyright (c) 2026 The Bitcoin Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Functional test for the URI argument injection mitigation.

Desktop URI handlers pass the URI to the application as a command line
argument, so a crafted bitcoin: URI can append further arguments, and Qt parses
the command line before Bitcoin Core does. See
https://achow101.com/2021/02/0.18-uri-vuln.

Each case appends a Qt option to an otherwise valid command line and asserts
that the application rejects it, which it can only do if Qt left the option
alone. -platformpluginpath, the option used by the original attack, is not
usable as a probe because an unreachable plugin path stalls startup whether or
not Qt read it.

Two rejection paths are covered. Without a URI in front, the option reaches
ArgsManager and is reported as an invalid parameter. Behind a URI it never
gets that far: ArgsManager stops option parsing at the first loose token and
moves the remainder into m_command, so the option is reported by the loose
token check instead. Both paths must hold, because a desktop URI handler puts
the crafted URI ahead of everything an attacker appends to it.

This test requires the binary to be built with -DENABLE_TEST_AUTOMATION=ON.
"""

import os
import signal
import subprocess
import sys
import tempfile
import time

from qml_test_harness import (
    TEST_MOTION_ARGS,
    QmlTestHarness,
    find_gui_binary,
    qml_qpa_platform,
    qsettings_sandbox_args,
    setup_datadir,
)

# Minimum time to wait for the parser error of a run that must be rejected.
MIN_STARTUP_BUDGET = 15.0

# Multiple of a healthy startup used as the budget for runs that must be rejected.
STARTUP_BUDGET_FACTOR = 3.0

# A syntactically valid URI, used only as the token that precedes an injected
# option. It is never applied: startup stops at the command line check.
PROBE_URI = "bitcoin:bcrt1qw508d6qejxtdg4y5r3zarvary0c5xw7kygt080?amount=0.1"


def launch(injected_args):
    """Launch the app with injected_args appended to a valid command line.

    Output goes to a file rather than a pipe so that it can be read while the
    process is still running.
    """
    tmpdir = tempfile.mkdtemp(prefix="qml_test_uri_argument_injection_")
    datadir = setup_datadir(tmpdir)
    socket_path = os.path.join(tmpdir, "test_bridge.sock")
    home_dir = os.path.join(tmpdir, "home")
    os.makedirs(home_dir, exist_ok=True)

    env = dict(os.environ)
    env["QT_QPA_PLATFORM"] = qml_qpa_platform()
    env["HOME"] = home_dir
    settings_args = qsettings_sandbox_args(env, os.path.join(tmpdir, "config"))

    args = [
        find_gui_binary(),
        f"-datadir={datadir}",
        f"-test-automation={socket_path}",
        *TEST_MOTION_ARGS,
        *settings_args,
        "-qml_onboarded=1",
        "-nolisten",
        *injected_args,
    ]
    print(f"Starting GUI: {' '.join(args)}")
    output_path = os.path.join(tmpdir, "output.txt")
    with open(output_path, "wb") as output_file:
        process = subprocess.Popen(args, env=env, stdout=output_file, stderr=subprocess.STDOUT)
    return process, socket_path, output_path


def read_output(output_path):
    """Return what the process has written so far."""
    with open(output_path, "rb") as output_file:
        return output_file.read().decode("utf-8", errors="replace")


def wait_for_output(output_path, process, needle, budget):
    """Return the output once needle appears, the process exits or time runs out."""
    deadline = time.monotonic() + budget
    while True:
        output = read_output(output_path)
        if needle in output or process.poll() is not None:
            return read_output(output_path)
        if time.monotonic() >= deadline:
            return output
        time.sleep(0.1)


def terminate(process):
    if process.poll() is not None:
        return
    process.send_signal(signal.SIGTERM)
    try:
        process.wait(timeout=10)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()


def measure_healthy_startup():
    """Start the app unmodified and return how long the bridge took to appear."""
    harness = QmlTestHarness()
    started = time.monotonic()
    try:
        harness.start()
        elapsed = time.monotonic() - started
        assert harness.driver.get_property("appWindow", "objectName") == "appWindow"
        return elapsed
    finally:
        harness.stop()


def check_command_line_rejected(injected_args, expected_error, budget):
    """The application must refuse to start and report expected_error."""
    process, socket_path, output_path = launch(injected_args)
    try:
        output = wait_for_output(output_path, process, expected_error, budget)
        assert expected_error in output, (
            f"The expected rejection was not reported: {expected_error}\n{output}"
        )
        assert not os.path.exists(socket_path), (
            f"The application started with {injected_args} on the command line\n{output}"
        )
        return output
    finally:
        terminate(process)


def check_argument_reaches_core(injected_args, budget):
    """A Qt option on the command line must be rejected by Bitcoin Core.

    Qt applies the options it recognizes as it parses the command line, so the
    parser error proves the option was left for Bitcoin Core instead.
    """
    option = injected_args[0]
    check_command_line_rejected(
        injected_args,
        f"Cannot parse command line arguments: Invalid parameter {option}",
        budget,
    )


def check_option_behind_uri_rejected(option_args, budget):
    """A Qt option smuggled behind a bitcoin: URI must be rejected too.

    This is the shape the vulnerability actually takes: the desktop handler
    passes the URI, and the crafted quotes append the option after it.
    """
    option = option_args[0]
    check_command_line_rejected(
        [PROBE_URI, *option_args],
        f"Options ('{option}') cannot follow a BIP-21 payment URI",
        budget,
    )


def run_tests():
    try:
        print("\nTest 1: unmodified startup brings up the test bridge")
        elapsed = measure_healthy_startup()
        budget = max(MIN_STARTUP_BUDGET, elapsed * STARTUP_BUDGET_FACTOR)
        print(f"  Bridge came up in {elapsed:.1f}s, budget for rejected runs is {budget:.1f}s")
        print("  PASSED")

        print("\nTest 2: injected -qwindowtitle does not reach Qt")
        check_argument_reaches_core(["-qwindowtitle", "injected"], budget)
        print("  PASSED")

        print("\nTest 3: injected -platform does not reach Qt")
        check_argument_reaches_core(["-platform", "nosuchplatform"], budget)
        print("  PASSED")

        print("\nTest 4: -qwindowtitle behind a bitcoin: URI is rejected")
        check_option_behind_uri_rejected(["-qwindowtitle", "injected"], budget)
        print("  PASSED")

        print("\nTest 5: -platform behind a bitcoin: URI is rejected")
        check_option_behind_uri_rejected(["-platform", "nosuchplatform"], budget)
        print("  PASSED")

        print("\nTest 6: an unexpected loose token is rejected")
        check_command_line_rejected(
            ["notaurinoroption"],
            "Command line contains unexpected token 'notaurinoroption'",
            budget,
        )
        print("  PASSED")

        print("\nTest 7: the value of an option behind a bitcoin: URI is not reported")
        output = check_command_line_rejected(
            [PROBE_URI, "-rpcpassword=probesecret"],
            "Options ('-rpcpassword') cannot follow a BIP-21 payment URI",
            budget,
        )
        assert "probesecret" not in output, f"The option value was reported\n{output}"
        print("  PASSED")

        print("\n" + "=" * 50)
        print("All tests PASSED")
        print("=" * 50)

    except Exception as e:
        print(f"\nFAILED: {e}", file=sys.stderr)
        import traceback
        traceback.print_exc()
        sys.exit(1)


if __name__ == '__main__':
    run_tests()
