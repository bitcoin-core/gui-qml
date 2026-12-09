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
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>

#include <algorithm>
#include <chrono>
#include <future>
#include <string>
#include <utility>
#include <vector>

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

//! Read a property of a named object found as Find() does. A missing or
//! ambiguous name warns and yields an invalid QVariant, so the check fails with
//! a message instead of dereferencing a null object.
template <typename Root, typename Name>
QVariant PropertyOf(Root&& root, const Name& name, const char* property)
{
    QObject* object = Find(std::forward<Root>(root), name);
    if (!object) {
        qWarning() << "No object" << name << "to read" << property;
        return {};
    }
    return object->property(property);
}

//! As PropertyOf(), for an object found as FindVisible() does.
template <typename Root, typename Name>
QVariant VisiblePropertyOf(Root&& root, const Name& name, const char* property)
{
    QObject* object = FindVisible(std::forward<Root>(root), name);
    if (!object) {
        qWarning() << "No visible object" << name << "to read" << property;
        return {};
    }
    return object->property(property);
}

//! Set a property of a named object found as Find() does; false if it is missing.
template <typename Root, typename Name>
bool SetPropertyOf(Root&& root, const Name& name, const char* property, const QVariant& value)
{
    QObject* object = Find(std::forward<Root>(root), name);
    if (!object) {
        qWarning() << "No object" << name << "to set" << property;
        return false;
    }
    return object->setProperty(property, value);
}

// The item a press of `button` at a scene point would reach first: the
// topmost item in paint order that is visible, enabled, contains the point
// and accepts that button. Items that only paint (an idle Loader, a label)
// are skipped, as delivery skips them. Pointer handlers are not considered;
// targets here are MouseAreas and controls.
inline QQuickItem* PointerTargetAt(QQuickItem* root, QPointF scene, Qt::MouseButton button)
{
    // Iterative depth-first walk: children topmost first, then the item itself.
    struct Frame { QQuickItem* item; QList<QQuickItem*> children; qsizetype next; };
    std::vector<Frame> stack;
    const auto enter = [&](QQuickItem* item) {
        if (!item || !item->isVisible() || !item->isEnabled()) return;
        if (item->clip() && !item->contains(item->mapFromScene(scene))) return;
        auto children = item->childItems();
        std::stable_sort(children.begin(), children.end(), [](const QQuickItem* a, const QQuickItem* b) { return a->z() < b->z(); });
        const auto count = children.size();
        stack.push_back({item, std::move(children), count});
    };
    enter(root);
    while (!stack.empty()) {
        if (stack.back().next > 0) {
            auto& frame = stack.back();
            QQuickItem* child = frame.children[--frame.next];
            enter(child);
            continue;
        }
        QQuickItem* item = stack.back().item;
        stack.pop_back();
        if (item->contains(item->mapFromScene(scene)) && (item->acceptedMouseButtons() & button)) return item;
    }
    return nullptr;
}
inline QQuickItem* PointerTargetAt(QQuickWindow* window, QPointF scene, Qt::MouseButton button)
{
    return window ? PointerTargetAt(window->contentItem(), scene, button) : nullptr;
}

// Waits until a press of `button` at `scene` would reach `target` or one of
// its descendants rather than a popup, dimmer or page still in transition.
// This waits for state; it never resends input, so a delivered gesture cannot
// be hidden by a retry.
inline bool WaitUntilPointerTarget(QQuickItem* target, QPointF scene, Qt::MouseButton button, int timeout_ms = 10'000)
{
    const QPointer<QQuickItem> guard{target};
    return QTest::qWaitFor([&] {
        if (!guard || !guard->window()) return false;
        for (auto* item = PointerTargetAt(guard->window(), scene, button); item; item = item->parentItem())
            if (item == guard) return true;
        return false;
    }, timeout_ms);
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
    QPointer<QQuickItem> item{qobject_cast<QQuickItem*>(WaitForVisible(app, name))};
    if (!item || !item->window()) {
        qWarning() << "SetText target not ready:" << name << item;
        return false;
    }
    if (!QTest::qWaitFor([&] { return !item || item->isEnabled(); }) || !item) {
        qWarning() << "SetText target did not become enabled:" << name;
        return false;
    }
    item->forceActiveFocus();
    if (!item || !item->hasActiveFocus() || !QMetaObject::invokeMethod(item, "selectAll")) {
        qWarning() << "SetText focus or selectAll failed on:" << name;
        return false;
    }
    QTest::keyClick(item->window(), Qt::Key_Backspace, Qt::NoModifier, 1);
    if (!item) return false;
    QInputMethodEvent edit;
    edit.setCommitString(text);
    QCoreApplication::sendEvent(item.data(), &edit);
    if (!item || !edit.isAccepted()) {
        qWarning() << "SetText input event rejected on:" << name;
        return false;
    }
    if (item->metaObject()->indexOfProperty("text") >= 0) {
        const QString actual = item->property("text").toString();
        const bool formatted_match = !text.contains(QLatin1Char(' ')) &&
                                     QString{actual}.remove(QLatin1Char(' ')) == text;
        // A TextEdit's text property is its document's plain text, which
        // reports a non-breaking space as a space; the edit keeps the original.
        const bool plain_text_match = QString{text}.replace(QChar::Nbsp, QLatin1Char(' ')) == actual;
        if (actual != text && !formatted_match && !plain_text_match) {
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
    QPointer<QQuickItem> sidebar{qobject_cast<QQuickItem*>(FindVisible(app, "settingsSidebarList"))};
    QPointer<QQuickItem> button{qobject_cast<QQuickItem*>(Find(app, qPrintable(QStringLiteral("settingsSidebar_%1").arg(section))))};
    QPointer<QQuickWindow> window{app.window()};
    if (!sidebar || !button || !button->parentItem() || !window) {
        qWarning() << "SelectSettings missing sidebar or button for:" << section << sidebar << button;
        return false;
    }
    const auto position_mode = sidebar->metaObject()->enumerator(sidebar->metaObject()->indexOfEnumerator("PositionMode"));
    const int contain = position_mode.keyToValue("Contain");
    const auto index_value = button->parentItem()->property("index");
    const int index = index_value.toInt();
    if (contain < 0 || !index_value.isValid() || index < 0) {
        qWarning() << "SelectSettings has no sidebar index for:" << section;
        return false;
    }
    QPointF previous_center;
    bool positioned{false};
    const bool ready = QTest::qWaitFor([&] {
        if (!sidebar || !button || !window || !WaitForPolish(sidebar) || !sidebar || !button || !window) {
            positioned = false; return false;
        }
        if (!QMetaObject::invokeMethod(sidebar, "positionViewAtIndex", Q_ARG(int, index), Q_ARG(int, contain)) ||
            !WaitForPolish(button) || !sidebar || !button || !window) {
            positioned = false; return false;
        }
        if (!button->isVisible() || !button->isEnabled() || button->window() != window ||
            button->width() <= 0 || button->height() <= 0) {
            positioned = false; return false;
        }
        const auto center = button->boundingRect().center();
        const auto window_center = button->mapToScene(center);
        bool contained = window->isVisible() && QRectF(0, 0, window->width(), window->height()).contains(window_center) &&
            window->contentItem()->contains(button->mapToItem(window->contentItem(), center)) &&
            sidebar->contains(button->mapToItem(sidebar, center));
        for (auto* parent = button->parentItem(); parent && contained; parent = parent->parentItem())
            if (parent->clip() && !parent->contains(button->mapToItem(parent, center))) contained = false;
        // Parent layout/polish can move a previously contained delegate. Keep
        // positioning the original item until its physical center is stable
        // inside every clip and the actual window, then use the normal click.
        const bool stable = contained && positioned && previous_center == window_center;
        previous_center = window_center;
        positioned = contained;
        return stable;
    });
    if (!ready || !button) {
        qWarning() << "SelectSettings sidebar item did not settle in view:" << section;
        return false;
    }
    return Click(button.data());
}

inline bool ReturnToNode(BitcoinQmlApplication& app)
{
    if (app.window()->property("desktopWalletMode").toBool()) return Click(FindVisible(app, "blockClockTabButton"));
    return !FindVisible(app, "settingsView") || Click(FindVisible(app, "settingsDoneButton"));
}
} // namespace qmltest

#endif // BITCOIN_QML_TEST_INTEGRATION_FIXTURE_TEST_UTIL_H
