// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_TEST_INTEGRATION_FIXTURE_TEST_UTIL_H
#define BITCOIN_QML_TEST_INTEGRATION_FIXTURE_TEST_UTIL_H

#include <interfaces/node.h>
#include <qml/bitcoinqmlapplication.h>
#include <qml/models/nodemodel.h>
#include <qml/test/click_helpers.h>
#include <qml/test/object_lookup.h>
#include <univalue.h>

#include <QInputMethodEvent>
#include <QMetaEnum>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>

#include <chrono>
#include <future>
#include <string>
#include <utility>

namespace qmltest {
template <typename Method, typename... Args>
auto Call(BitcoinQmlApplication& app, Method method, Args&&... args)
{
    auto result = std::async(std::launch::async, method, &app.node(), std::forward<Args>(args)...);
    while (result.wait_for(std::chrono::milliseconds{0}) != std::future_status::ready) QTest::qWait(1);
    return result.get();
}

inline bool RpcCommandRunning(BitcoinQmlApplication& app, const std::string& command)
{
    const auto info = Call(app, &interfaces::Node::executeRpc, "getrpcinfo", UniValue{UniValue::VARR}, "");
    for (const auto& active : info.find_value("active_commands").getValues()) {
        if (active.find_value("method").get_str() == command) return true;
    }
    return false;
}

template <typename T> T* Model(BitcoinQmlApplication& app, const char* name)
{
    return qobject_cast<T*>(app.engine().rootContext()->contextProperty(QString::fromLatin1(name)).value<QObject*>());
}

// Lookup is shared with the functional-test bridge in qml/test/object_lookup.h.
// These wrappers warn so QVERIFY failures keep their diagnostics.

//! Find an object by name below root. Duplicates resolve to the only visible
//! copy, or the only copy inside a visible item; otherwise this returns nullptr
//! and warns. Use FindVisible() when the caller requires a visible control.
inline QObject* Find(QObject* root, const QString& name)
{
    const auto found = FindNamedObject({root}, name);
    if (!found.error.isEmpty()) qWarning() << "Ambiguous object name" << name << "-" << found.error;
    return found.object;
}

inline QObject* FindVisible(QObject* root, const QString& name)
{
    const auto found = FindNamedObject({root}, name, /*visible_only=*/true);
    if (!found.error.isEmpty()) qWarning() << "Ambiguous object name" << name << "-" << found.error;
    return found.object;
}

//! Find an object in the selected wallet's view first, then the whole window.
inline QObject* Find(BitcoinQmlApplication& app, const char* name)
{
    const auto found = FindInApplication({app.window()}, QString::fromLatin1(name));
    if (!found.error.isEmpty()) qWarning() << "Ambiguous object name" << name << "-" << found.error;
    return found.object;
}

inline QObject* FindVisible(BitcoinQmlApplication& app, const char* name)
{
    const auto found = FindInApplication({app.window()}, QString::fromLatin1(name), /*visible_only=*/true);
    if (!found.error.isEmpty()) qWarning() << "Ambiguous object name" << name << "-" << found.error;
    return found.object;
}

// Wait for transitions, scroll into view, and polish, then deliver a single
// click without silently retrying swallowed gestures.
inline bool Click(QObject* object)
{
    auto* item = qobject_cast<QQuickItem*>(object);
    if (!item) {
        qWarning() << "Click target is missing or not a QQuickItem:" << object;
        return false;
    }
    const QString target = item->objectName();
    QString error;
    if (!ClickQuickItem(item, &error)) {
        qWarning() << "Click failed for" << target << ":" << error;
        return false;
    }
    return true;
}

//! Click an item without a pointer handler, only to assert that nothing changes.
inline bool ClickWithoutHandler(QObject* object)
{
    QString error;
    if (!ClickQuickItemWithoutHandler(qobject_cast<QQuickItem*>(object), &error)) {
        qWarning() << "Click failed for" << (object ? object->objectName() : QStringLiteral("<null>")) << ":" << error;
        return false;
    }
    return true;
}

inline bool OpenSettings(BitcoinQmlApplication& app)
{
    return Click(FindVisible(app, app.window()->property("desktopWalletMode").toBool()
                                      ? "desktopWalletSettingsTabButton" : "nodeSettingsButton"));
}

inline QObject* WaitForVisible(BitcoinQmlApplication& app, const char* name)
{
    QObject* object{nullptr};
    const bool ready = QTest::qWaitFor([&] {
        object = FindVisible(app, name);
        return object && TransitionsFinished(app.window());
    }, 10'000);
    if (!ready) qWarning() << "Control did not become ready:" << name << object << "visible:" << (object != nullptr) << "transitions finished:" << TransitionsFinished(app.window());
    return ready ? object : nullptr;
}

inline bool Click(BitcoinQmlApplication& app, const char* name)
{
    auto* object = WaitForVisible(app, name);
    return object && Click(object);
}

inline bool SetText(BitcoinQmlApplication& app, const char* name, const QString& text)
{
    auto* item = qobject_cast<QQuickItem*>(WaitForVisible(app, name));
    if (!item || !item->window()) {
        qWarning() << "SetText target not ready:" << name << item;
        return false;
    }
    item->forceActiveFocus();
    if (!QMetaObject::invokeMethod(item, "selectAll")) {
        qWarning() << "SetText selectAll failed on:" << name;
        return false;
    }
    QTest::keyClick(item->window(), Qt::Key_Backspace, Qt::NoModifier, 1);
    QInputMethodEvent edit;
    edit.setCommitString(text);
    QCoreApplication::sendEvent(item, &edit);
    if (!edit.isAccepted()) {
        qWarning() << "SetText input event rejected on:" << name;
        return false;
    }
    if (item->metaObject()->indexOfProperty("text") >= 0) {
        const QString actual = item->property("text").toString();
        const bool formatted_match = !text.contains(QLatin1Char(' ')) &&
                                     QString{actual}.remove(QLatin1Char(' ')) == text;
        if (actual != text && !formatted_match) {
            const bool secret = item->property("echoMode").toInt() != 0;
            qWarning() << "SetText mismatch on:" << name
                       << "expected:" << (secret ? QStringLiteral("<redacted>") : text)
                       << "actual:" << (secret ? QStringLiteral("<redacted>") : actual);
            return false;
        }
    }
    return true;
}

inline bool SelectSettings(BitcoinQmlApplication& app, const char* section)
{
    if (!FindVisible(app, "settingsView") && !OpenSettings(app)) {
        qWarning() << "SelectSettings failed to open settings view for:" << section;
        return false;
    }
    if (!WaitForVisible(app, "settingsView")) return false;
    auto* sidebar = qobject_cast<QQuickItem*>(FindVisible(app, "settingsSidebarList"));
    auto* button = qobject_cast<QQuickItem*>(Find(app, qPrintable(QStringLiteral("settingsSidebar_%1").arg(section))));
    if (!sidebar || !button || !button->parentItem()) {
        qWarning() << "SelectSettings missing sidebar or button for:" << section << sidebar << button;
        return false;
    }
    const auto position_mode = sidebar->metaObject()->enumerator(sidebar->metaObject()->indexOfEnumerator("PositionMode"));
    const int contain = position_mode.keyToValue("Contain");
    const int index = button->parentItem()->property("index").toInt();
    if (contain < 0 || !QMetaObject::invokeMethod(sidebar, "positionViewAtIndex", Q_ARG(int, index), Q_ARG(int, contain))) {
        qWarning() << "SelectSettings positionViewAtIndex failed for:" << section << "index:" << index;
        return false;
    }
    if (!QTest::qWaitFor([&] { return sidebar->contains(button->mapToItem(sidebar, button->boundingRect().center())); })) {
        qWarning() << "SelectSettings sidebar item did not scroll into view:" << section;
        return false;
    }
    return Click(button);
}

inline bool ReturnToNode(BitcoinQmlApplication& app)
{
    if (app.window()->property("desktopWalletMode").toBool()) return Click(FindVisible(app, "blockClockTabButton"));
    return !FindVisible(app, "settingsView") || Click(FindVisible(app, "settingsDoneButton"));
}
} // namespace qmltest

#endif // BITCOIN_QML_TEST_INTEGRATION_FIXTURE_TEST_UTIL_H
