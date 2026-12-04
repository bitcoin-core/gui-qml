// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <test/integration/runner/test_cases.h>
#include <test/integration/fixture/test_util.h>
#include <qml/models/rpcconsolemodel.h>

#include <QRegularExpression>

class ConsoleIntegrationTests : public QObject
{
    Q_OBJECT
    BitcoinQmlApplication& m_app;

    bool submitCommand(const QString& command)
    {
        if (!qmltest::SetText(m_app, "consoleInput", command)) return false;
        if (!QMetaObject::invokeMethod(qmltest::FindVisible(m_app, "consoleInput"), "forceActiveFocus")) return false;
        QTest::keyClick(m_app.window(), Qt::Key_Return, Qt::NoModifier, 1);
        return true;
    }

public:
    explicit ConsoleIntegrationTests(BitcoinQmlApplication& app) : m_app{app} {}

private Q_SLOTS:
    void init()
    {
        QVERIFY(qmltest::SelectSettings(m_app, "rpc-console"));
        QVERIFY(qmltest::WaitForVisible(m_app, "rpcConsole"));
        auto* input = qmltest::FindVisible(m_app, "consoleInput");
        QVERIFY(input);
        QTRY_VERIFY(input->property("activeFocus").toBool());
    }

    void executesCommandsAndRecoversFromErrors_data()
    {
        QTest::addColumn<QString>("command");
        QTest::addColumn<QString>("expected_reply");
        QTest::newRow("block-count") << "getblockcount" << "0";
        QTest::newRow("help") << "help getblockcount" << "Returns the height";
        QTest::newRow("unknown-command") << "thiscommanddoesnotexist" << "Method not found";
    }

    void executesCommandsAndRecoversFromErrors()
    {
        QFETCH(QString, command);
        QFETCH(QString, expected_reply);
        auto* model = qmltest::Model<RpcConsoleModel>(m_app, "rpcConsoleModel");
        QVERIFY(model);
        auto* console = qmltest::FindVisible(m_app, "rpcConsole");
        QVERIFY(console);

        QVERIFY(submitCommand(command));
        QTRY_VERIFY(!model->executing());
        QTRY_COMPARE(console->property("outputCount").toInt(), 2);
        auto* output = qmltest::WaitForVisible(m_app, "consoleOutputArea_content_1");
        QVERIFY(output);
        QTRY_VERIFY2(output->property("text").toString().contains(expected_reply), qPrintable(output->property("text").toString()));

        // Searching narrows the matches without removing console history.
        auto* prev_button = qmltest::FindVisible(m_app, "rpcConsoleSearchPreviousButton");
        auto* next_button = qmltest::FindVisible(m_app, "rpcConsoleSearchNextButton");
        QVERIFY(prev_button);
        QVERIFY(next_button);
        QVERIFY(qmltest::SetText(m_app, "rpcConsoleSearchField", command));
        QTRY_COMPARE(console->property("searchResultCount").toInt(), 1);
        QCOMPARE(console->property("outputCount").toInt(), 2);
        QTRY_VERIFY(prev_button->property("enabled").toBool());
        QTRY_VERIFY(next_button->property("enabled").toBool());
        auto* request_output = qmltest::WaitForVisible(m_app, "consoleOutputArea_content_0");
        QVERIFY(request_output);
        QTRY_COMPARE(request_output->property("selectedText").toString().toLower(), command.toLower());
        QVERIFY(qmltest::Click(m_app, "rpcConsoleSearchNextButton"));
        QTRY_COMPARE(console->property("currentSearchResultIndex").toInt(), 0);
        QVERIFY(qmltest::SetText(m_app, "rpcConsoleSearchField", ""));
        QTRY_COMPARE(console->property("searchResultCount").toInt(), 0);
        QTRY_VERIFY(!prev_button->property("enabled").toBool());
        QTRY_VERIFY(!next_button->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(console, "clearInputOrOutput"));
        QTRY_COMPARE(console->property("outputCount").toInt(), 0);
        auto* help_footer = qmltest::FindVisible(m_app, "rpcConsoleHelpFooter");
        QVERIFY(help_footer);
        QVERIFY(!help_footer->property("text").toString().isEmpty());

        // A successful command still works after clearing either kind of reply.
        QVERIFY(submitCommand("getblockcount"));
        QTRY_VERIFY(!model->executing());
        QTRY_COMPARE(console->property("outputCount").toInt(), 2);
    }

    void consoleLayoutAndOutputStayAlignedAcrossFontSizes()
    {
        auto* console = qmltest::FindVisible(m_app, "rpcConsole");
        QVERIFY(console);
        const auto geometry = [&](const char* name, const char* property) {
            auto* object = qmltest::FindVisible(m_app, name);
            return object ? object->property(property).toDouble() : -1.0;
        };

        // The input row fills the console width and keeps its prompt and input laid out without overlap.
        const double console_width = console->property("width").toDouble();
        QVERIFY(console_width > 0.0);
        QCOMPARE(geometry("consoleInputRow", "x"), 0.0);
        QCOMPARE(geometry("consoleInputRow", "width"), console_width);
        QVERIFY(geometry("consoleInputRow", "height") > 0.0);
        QCOMPARE(geometry("consoleInputDivider", "width"), console_width);
        QVERIFY(geometry("consoleInputDivider", "height") > 0.0);
        QVERIFY(geometry("consoleInputContent", "x") >= 0.0);
        QVERIFY(geometry("consoleInputContent", "y") >= 0.0);
        QVERIFY(geometry("consoleInputContent", "height") > 0.0);
        QVERIFY(geometry("consoleInputContent", "height") <= geometry("consoleInputRow", "height"));
        QVERIFY(geometry("consolePromptIcon", "width") > 0.0);
        QVERIFY(geometry("consolePromptIcon", "height") > 0.0);
        QVERIFY(geometry("consoleInput", "x") >= geometry("consolePromptIcon", "x") + geometry("consolePromptIcon", "width"));
        auto* prev_button = qmltest::FindVisible(m_app, "rpcConsoleSearchPreviousButton");
        auto* next_button = qmltest::FindVisible(m_app, "rpcConsoleSearchNextButton");
        auto* warning_banner = qmltest::FindVisible(m_app, "rpcConsoleWarningBanner");
        QVERIFY(prev_button);
        QVERIFY(next_button);
        QVERIFY(warning_banner);
        QVERIFY(!prev_button->property("enabled").toBool());
        QVERIFY(!next_button->property("enabled").toBool());
        QVERIFY(!warning_banner->property("text").toString().isEmpty());

        // Both the command and its result must stay aligned without overlapping at every font size.
        QVERIFY(submitCommand("getblockcount"));
        QTRY_COMPARE(console->property("outputCount").toInt(), 2);
        const int original_size = console->property("outputFontPixelSize").toInt();
        const int minimum = console->property("minimumOutputFontPixelSize").toInt();
        const int maximum = console->property("maximumOutputFontPixelSize").toInt();
        for (int size{original_size}; size > minimum; --size) QVERIFY(qmltest::Click(m_app, "consoleFontDecreaseButton"));
        for (int size{minimum}; size <= maximum; ++size) {
            QTRY_COMPARE(console->property("outputFontPixelSize").toInt(), size);
            for (int row{0}; row < 2; ++row) {
                const auto row_name = QString{"consoleOutputArea_row_%1"}.arg(row);
                const auto timestamp_name = QString{"consoleOutputArea_left_%1"}.arg(row);
                const auto content_name = QString{"consoleOutputArea_content_%1"}.arg(row);
                auto* row_item = qmltest::WaitForVisible(m_app, qPrintable(row_name));
                QVERIFY(row_item);
                QTRY_VERIFY(geometry(qPrintable(row_name), "width") > 0.0 &&
                            geometry(qPrintable(row_name), "width") <= console->property("width").toDouble());
                QTRY_VERIFY(geometry(qPrintable(timestamp_name), "width") >= geometry(qPrintable(timestamp_name), "contentWidth"));
                QTRY_VERIFY(geometry(qPrintable(content_name), "x") >
                            geometry(qPrintable(timestamp_name), "x") + geometry(qPrintable(timestamp_name), "width"));
                QCOMPARE(row_item->property("rowCategory").toInt(), row);
            }
            if (size < maximum) QVERIFY(qmltest::Click(m_app, "consoleFontIncreaseButton"));
        }
        auto* timestamp_item = qmltest::FindVisible(m_app, "consoleOutputArea_left_0");
        QVERIFY(timestamp_item);
        const auto timestamp = timestamp_item->property("text").toString();
        QVERIFY(QRegularExpression{QStringLiteral("^[0-9]{2}:[0-9]{2}:[0-9]{2}$")}.match(timestamp).hasMatch());
        QVERIFY(qmltest::ReturnToNode(m_app));
        QVERIFY(qmltest::WaitForVisible(m_app, "blockClock"));
    }

    void autocompleteUsesLiveRpcCommands()
    {
        auto* input = qmltest::FindVisible(m_app, "consoleInput");
        QVERIFY(input);
        QVERIFY(qmltest::SetText(m_app, "consoleInput", "getblockcou"));
        auto* popup = qmltest::WaitForVisible(m_app, "consoleAutocompletePopup");
        QVERIFY(popup);
        QVERIFY(qmltest::Click(m_app, "consoleAutocomplete_0"));
        QTRY_COMPARE(input->property("text").toString().trimmed(), QStringLiteral("getblockcount"));
        QVERIFY(qmltest::SetText(m_app, "consoleInput", "zzzznotacommand"));
        QTRY_VERIFY(!popup->property("visible").toBool());
        QVERIFY(qmltest::SetText(m_app, "consoleInput", "help get"));
        QVERIFY(qmltest::WaitForVisible(m_app, "consoleAutocompletePopup"));
    }
};

std::unique_ptr<QObject> CreateConsoleTests(BitcoinQmlApplication& app, WalletMode)
{
    return std::make_unique<ConsoleIntegrationTests>(app);
}

#include <test_console.moc>
