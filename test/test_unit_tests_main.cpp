// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <QApplication>
#include <QEventLoop>
#include <QStyleFactory>
#include <QTemporaryDir>

#include <common/args.h>
#include <chainparams.h>
#include <test/qt_test_registry.h>
#include <util/translation.h>

#include <algorithm>
#include <string_view>
#include <vector>

const TranslateFn G_TRANSLATION_FUN{nullptr};

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    // The default macOS style draws through Cocoa views, which the minimal
    // platform the tests run on does not provide, so any shown widget crashes.
    QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QCoreApplication::setOrganizationName("BitcoinCoreGuiQmlTests");
    QCoreApplication::setApplicationName("bitcoinqml_unit_tests");
    SelectParams(ChainType::REGTEST);

    // Isolate gArgs datadir so unit tests never touch $HOME/.bitcoin.
    QTemporaryDir test_datadir;
    if (!test_datadir.isValid()) return 1;
    gArgs.ForceSetArg("-datadir", test_datadir.path().toStdString());
    gArgs.ClearPathCache();

    // QtTest's fatal signal handler chains across repeated QTest::qExec() calls
    // in the same process, causing an infinite SIGABRT loop on crash and
    // interfering with sanitizer aborts. Always disable it for multi-suite runs.
    std::vector<char*> test_argv(argv, argv + argc);
    char no_crash_handler[] = "-nocrashhandler";
    const bool has_no_crash_handler = std::any_of(test_argv.begin() + 1, test_argv.end(), [](const char* arg) {
        return arg != nullptr && std::string_view{arg} == "-nocrashhandler";
    });
    if (!has_no_crash_handler) {
        test_argv.push_back(no_crash_handler);
    }

    const auto classes = qEnvironmentVariable("BITCOIN_QML_TEST_CLASSES").split(',', Qt::SkipEmptyParts);
    int status = 0;
    bool ran{false};
    for (const auto& test : qttestregistry::SortedEntries()) {
        if (!classes.isEmpty() && !classes.contains(QString::fromUtf8(test.name))) continue;
        ran = true;
        status |= test.run(static_cast<int>(test_argv.size()), test_argv.data());
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    return ran ? status : 1;
}
