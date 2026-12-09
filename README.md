# Bitcoin Core App

*(The QML GUI)*

**WARNING: THIS IS EXPERIMENTAL, DO NOT USE BUILDS FROM THIS REPO FOR REAL TRANSACTIONS!**

This directory contains the source code for an experimental Bitcoin Core graphical user interface (GUI) built using the [Qt Quick](https://doc.qt.io/qt-6/qtquick-index.html) framework.

Unsecure CI artifacts are available for local testing of the master branch, avoiding the need to build. These can be found under the [Actions](https://github.com/bitcoin-core/gui-qml/actions?query=branch%3Aqt6) tab. It is required to have and be logged into a github account in order to download these.

Note: For macOS, the CI artifact binary must be made executable and code-signed before it can
be ran. To make executable and apply a signature, run the following on the unzipped CI artifact:

```
chmod +x ./Downloads/bitcoin-core-app && codesign -s - ./Downloads/bitcoin-core-app
```

## Goals and Limitations

The current Bitcoin Core GUI has gathered enough technical debt and hacked on features; it is time to begin anew.
This project will start from a clean slate to produce a feature-rich GUI with intuitive user flows and first-class design.

The primary goals of the project can be summed up as follows:

- Implement UX/UI best-practices as documented in the [Bitcoin Design Guide](https://bitcoin.design/guide/)
- Engage with the Bitcoin Design community to implement well-designed features
- Work alongside the Bitcoin Design community to develop an aesthetic GUI
- Develop a mobile-optimized GUI

Avoid conflicts with the Bitcoin Core repository by importing it unmodified as a [git submodule](https://git-scm.com/book/en/v2/Git-Tools-Submodules).
As such, this project **can not** accept pull requests making any significant changes unrelated to the GUI.
Pull requests must be focused on developing the GUI itself, adding build support, or improving relevant documentation.


## Development Process

This repo is synced with the [Bitcoin Core repo](https://github.com/bitcoin/bitcoin) on a regular basis.

Contributions are welcome from all, developers and designers. If you are a new contributor, please read [CONTRIBUTING.md](https://github.com/bitcoin/bitcoin/blob/master/CONTRIBUTING.md).

### Minimum Required Qt Version

All development must adhere to the current upstream Qt Version to minimize our divergence from upstream and avoid costly changes. Review of open PR's must ensure that changes are compatible with this Qt version. Currently, the required version is [Qt 6.2](https://github.com/bitcoin/bitcoin/blob/master/doc/dependencies.md#build-1).

As the Qt Version changes upstream, refactoring is allowed to use the newly available features.

### Policies

This project has custom policies for development, see:
- [Icon Policy](./doc/icon-policy.md)
- [Translator Comments Policy](./doc/translator-comments.md)

## Compile and Run

The master branch is only guaranteed to work and build on Debian-based systems and macOS.
Support for more systems will be confirmed and documented as the project matures.

### Dependencies

Bitcoin Core App requires all the same dependencies as Bitcoin Core, see the
appropriate document for your platform:

- [build-osx.md](https://github.com/bitcoin/bitcoin/blob/master/doc/build-osx.md)

- [build-unix.md](https://github.com/bitcoin/bitcoin/blob/master/doc/build-unix.md)

In addition the following dependencies are required for the GUI and tests:

#### Debian-based systems:

```
sudo apt install \
  qt6-base-dev \
  qt6-base-dev-tools \
  qt6-tools-dev \
  qt6-l10n-tools \
  qt6-tools-dev-tools \
  qt6-declarative-dev \
  qt6-svg-dev \
  qml6-module-qt-labs-platform \
  qml6-module-qt-labs-settings \
  qml6-module-qtquick \
  qml6-module-qtquick-controls \
  qml6-module-qtquick-dialogs \
  qml6-module-qtquick-shapes qml6-module-qtquick-layouts \
  qml6-module-qtquick-templates \
  qml6-module-qtquick-window \
  qml6-module-qtqml-models qml6-module-qtqml \
  qml6-module-qtqml-workerscript \
  libgl-dev \
  libqrencode-dev
```

Additionally, to support Wayland protocol for modern desktop environments:

```
sudo apt install qt6-wayland
```

#### macOS:

```
brew install qt@6 qrencode qtdeclarative
# Help CMake find Qt6 on macOS (adjust if needed)
export CMAKE_PREFIX_PATH="$(brew --prefix qt@6)/lib/cmake"
```

### Build

1. Install the required dependencies for your platform and clone the repository
2. Fetch the Bitcoin Core submodule:
```
git submodule update --init
```
3. Configure
```
cmake -B build
```
4. Build
```
cmake --build build -j$(nproc)
```

### Run

Binaries are exported to the `build/` directory:
```
build/bin/bitcoin-core-app
```

### Run Tests

Enable tests with `-DBUILD_APP_TESTS=ON`. The test directories separate the kinds of coverage:

- `test/test_*.cpp`: unit tests for models, controllers, and helpers. They do not start a full node.
- `test/qml/`: QML component tests with mock models.
- `test/integration/`: C++ tests that run the production application and a real regtest node, with their own CMake file.
- `test/functional/`: Python tests that drive the application through the test bridge.

Build and run the unit and QML component tests:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_APP_TESTS=ON -DWITH_CCACHE=ON
cmake --build build --target bitcoinqml_unit_tests bitcoinqml_bootstrap_tests bitcoinqml_qmltests -j$(nproc)
ctest --test-dir build --output-on-failure -L 'unit|qml'
```

Each QML component test file is its own CTest entry, `bitcoinqml_qml_<name>`.
On Qt 6.3 and newer, these tests fail on unexpected warnings. Engine
warnings (`QQmlEngine::warnings`) fail the `bitcoinqml_qmltests` binary directly across
loading, test execution, and teardown, and CTest's `FAIL_REGULAR_EXPRESSION`
rejects any unexpected Qt/QML warning or critical message across all lifecycle
phases while respecting `ignoreWarning()`. Tests that legitimately trigger a
minimal-platform diagnostic (such as `raise()` on fatal-error windows) ignore
that exact message explicitly.

A host or Qt-version diagnostic that appears outside any test function cannot
be ignored with `ignoreWarning()`. Disable only its platform logging category
for these tests, for example `qt.qpa.fonts.warning=false` in the
`bitcoinqml_qml_*` `QT_LOGGING_RULES` environment in `test/CMakeLists.txt`,
and note which host needs it. Never disable the `qml`, `js` or `default`
categories: those are the warnings this check exists to catch.

Warning enforcement is disabled on Qt 6.2; the tests still build and run. The
`bitcoinqml_qmlwarning_tests` CTest entry verifies both version paths with
separate clean, ignored-warning, console, binding, startup, init/cleanup, and
teardown probes.

Build and run the application and node integration tests:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_APP_TESTS=ON -DWITH_CCACHE=ON
cmake --build build --target bitcoinqml_integration -j$(nproc)
ctest --test-dir build --output-on-failure -L integration
```

The integration target builds `bitcoinqml_integration_tests`, which CTest invokes
directly. Python functional tests remain separate from the integration suite.
The parent runs one Qt Test suite. Each test function, data row, and wallet mode
has its own result, named `module.wallet.function[:row]`, in the combined output
and reports. Qt Test also reports the parent's setup and cleanup results.
The subprocess fixture starts a fresh application and regtest node for each result,
including production startup and shutdown. Modules are grouped into the nine
[staging-plan stages](doc/integration-testing.md). Stages 1–3 run with wallets
disabled and enabled; stages 4–9 require wallets. Each stage has its own CTest
entry and feature-group label (for example, `wallet_sending`), so stages can run independently or in parallel.
Each process has its own temporary data directory and GUI settings, so changes to
wallets, the chain, settings, and UI state cannot affect the next test or data row.
The fixture uses Core's subprocess helper and returns the child's test and process
results to the parent. A startup error, assertion failure, QML warning, crash, or
shutdown failure fails that row in the combined report. The child writes its
Qt Test result to `qt-results.xml` and redirects stdout and stderr to separate
`stdout.txt` and `stderr.txt` files before creating the application. These streams
are unbuffered, so logs survive cancellation and cannot corrupt the XML result.
The parent includes diagnostics in the combined output after each child exits.
Successful profiles are removed; failed profiles, including these files, the
node's `debug.log`, and GUI settings, are retained and their paths are included
in the failure. Use `--profile-dir=PATH` to choose their parent directory (the
system temporary directory by default). The child uses its profile as its working
directory; use absolute paths for any external test resources.
Select stages, modules, and modes with:

```sh
ctest --test-dir build --output-on-failure -L '^wallet_sending$'
build/bin/bitcoinqml_integration_tests --list-modules
build/bin/bitcoinqml_integration_tests -functions
build/bin/bitcoinqml_integration_tests -datatags
cmake -E env QT_QPA_PLATFORM=minimal QT_QUICK_BACKEND=software QML_DISABLE_DISK_CACHE=1 build/bin/bitcoinqml_integration_tests --stage=2
cmake -E env QT_QPA_PLATFORM=minimal QT_QUICK_BACKEND=software QML_DISABLE_DISK_CACHE=1 build/bin/bitcoinqml_integration_tests --module=node --wallet=enabled
```

Omitting `--stage` selects all stages; omitting `--module` selects every module
in the selected stages. Omitting `--wallet` selects each module's supported modes.
Add `--test=networkActionsAndCoreNotificationsAgree` to the last command to select
that function, or use
`--test=networkActionsAndCoreNotificationsAgree:disable-network` to select one
data row. Qt Test arguments apply to the parent suite;
`run:node.enabled.networkActionsAndCoreNotificationsAgree:disable-network` selects
that exact row using Qt Test's usual filtering syntax. A module that does not
belong to the requested stage is rejected.

For example, `-o reports/results.xml,junitxml -o -,txt` writes one
`reports/results.xml` containing the selected tests and prints one text summary.
The module, wallet mode, test function, and data tag distinguish each result.
Use repeated `-o filename,format` options for multiple outputs. The older
single-output `-o filename -junitxml` syntax also works. Mixing the two forms or
writing multiple formats to the same filename is rejected before tests start.
Report directories are created automatically and reports live outside the temporary
profiles. Machine-readable stdout, such as `-o -,junitxml`, is also one document.
The runner forwards `-silent`, `-v1`, `-v2`, `-vs`, `-nocrashhandler`, and Qt Test's
`-eventdelay`, `-keydelay`, `-mousedelay`, and `-maxwarnings` options to children.
Child Qt messages are replayed with their source locations after the child exits;
they are not streamed live. Other Qt options affect the parent only.

CTest writes integration reports to `build/test-reports/` and keeps failed profiles
in `build/test-profiles/`. Both test workflows upload these directories and the
CTest logs even after failures, with a separate artifact for each matrix job.
The `ctest.xml` report records the overall CTest results; `integration-<group>.xml` (for example, `integration-wallet_sending.xml`) provides
the individual test results, including application startup and shutdown failures.
The process exit status remains authoritative if the parent itself is interrupted
before finishing its report.
Each child has a two-minute watchdog covering discovery or application startup,
test execution, and shutdown. On timeout it logs the test name and duration to
stderr and exits immediately, without running destructors or exit handlers. The
parent records a failure, retains the profile and diagnostics, and continues with
the remaining tests, even if the child's XML report is missing or incomplete.
Set `QML_TEST_TIMEOUT` to a positive number of milliseconds to override this limit.
Keep Qt Test's `QTEST_FUNCTION_TIMEOUT` (five minutes by default) higher than this
limit so the child can time out before the parent.
CTest additionally limits each stage to 25 minutes. An outer
timeout is still needed for hangs before the child can start its watchdog.

`TestApplication` extends the production `BitcoinQmlApplication` and provides
profile isolation, node and wallet initialization waits, test scheduling, and
shutdown cleanup for the test modules. Wallet-enabled runs start without loaded
wallets; wallet test modules can create the wallets they need.
Test cases live in separate modules and take a `BitcoinQmlApplication&`, giving
them access to the same node, models, and QML engine as the application.
`test/integration/runner/` contains the parent Qt Test suite, entry point, and module
declarations. `test/integration/fixture/` owns the subprocess, application fixture,
and shared test helpers. Test case modules live in feature directories such as `test/integration/wallet_sending/`.
Add a new module to `test/integration/CMakeLists.txt`, declare its factory in
`runner/test_cases.h`, and add its name, supported wallet modes, factory, and stage to
`IntegrationTestModules()` in `runner/test_cases.cpp`. Use the factory signature
`std::unique_ptr<QObject> CreateFeatureTests(BitcoinQmlApplication&, WalletMode)`.
Modules may also provide a callback returning extra Core startup arguments for
the selected test row, for example fee-policy settings. Keep this callback
independent of GUI and node state.
The constructor must only store references and other initial state. The parent
uses Qt metadata to discover test functions, then runs Qt's `-datatags` in a
separate discovery process using only `QCoreApplication`. Constructors and
`_data()` functions must work without a GUI or node and only describe test inputs.
Discovery failures appear as failed rows in the combined report, with the
discovery profile retained. Per-function data rows are supported; global data
(`initTestCase_data`) is rejected because Qt 6.2 cannot select those rows separately.

Test functions and their data rows have separate processes and profiles. Qt Test's
`initTestCase()`, `init()`, `cleanup()`, and `cleanupTestCase()` run in the child
around the selected row. Pass, skip, and failure results remain separate for each
row. Keep ordered checks that require shared application state in one test
function. The fixture always requests shutdown and verifies UI teardown when
the function ends.
Every warning emitted by a QML engine fails the child process, even when all Qt
Test assertions pass. Warning capture starts before loading QML and remains active
through engine teardown. Diagnostics include the QML URL, line, and message.
Functional stderr checks allow Qt 6.2's exact singleton-context diagnostic when
CTest supplies that Qt version. QML engine warnings, including binding and layout
errors, have no exceptions in the integration fixture.

To run everything, build the default target and run CTest without a label filter.

- If CMake reports "Target Qt6::Test not found", ensure Qt6 Test is available
  and discoverable by CMake:

  - Debian/Ubuntu: `qt6-base-dev` provides the Qt Test module (already listed above).
  - macOS: set `CMAKE_PREFIX_PATH` as shown so CMake can locate Qt 6 modules.
