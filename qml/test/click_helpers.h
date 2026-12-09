// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_TEST_CLICK_HELPERS_H
#define BITCOIN_QML_TEST_CLICK_HELPERS_H

#include <QCoreApplication>
#include <QEvent>
#include <QMetaMethod>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QSignalSpy>
#include <QTest>
#include <QtQuickTest/quicktest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <type_traits>

namespace qmltest {

// QML delegates and popup contents can live in the visual tree without
// being QObject children of the window.
template <typename Visitor>
inline void VisitObjectTree(QObject* root, Visitor&& visitor)
{
    QList<QObject*> pending{root};
    QSet<QObject*> visited;
    while (!pending.isEmpty()) {
        auto* object = pending.takeLast();
        if (!object || visited.contains(object)) continue;
        visited.insert(object);
        if constexpr (std::is_same_v<std::invoke_result_t<Visitor&, QObject*>, bool>) {
            if (!visitor(object)) return;
        } else {
            visitor(object);
        }
        pending.append(object->children());
        if (auto* window = qobject_cast<QQuickWindow*>(object)) pending.append(window->contentItem());
        if (auto* item = qobject_cast<QQuickItem*>(object)) {
            for (auto* child : item->childItems()) pending.append(child);
        }
    }
}

inline bool TransitionsFinished(QObject* root)
{
    bool finished{true};
    VisitObjectTree(root, [&](QObject* object) -> bool {
        // Only a StackView's busy means a running transition; dialogs use busy
        // to refuse closing while they work.
        if (object->inherits("QQuickStackView") && object->property("busy").toBool()) {
            finished = false;
            return false;
        }
        if (object->inherits("QQuickPopup") && object->property("visible").toBool() && !object->property("opened").toBool()) {
            finished = false;
            return false;
        }
        return true;
    });
    return finished;
}

inline bool WaitForPolish(QQuickItem* item)
{
    if (!item || !item->window()) return false;
#if QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
    return QQuickTest::qWaitForPolish(item->window());
#else
    for (QPointer<QQuickItem> current{item}; current; current = current->parentItem()) {
        if (!QQuickTest::qWaitForItemPolished(current)) return false;
    }
    return true;
#endif
}

inline bool EnsureItemInView(QQuickItem* item)
{
    bool scrolled{false};
    for (auto* parent = item->parentItem(); parent; parent = parent->parentItem()) {
        if (!parent->inherits("QQuickFlickable")) continue;
        const auto rect = item->mapRectToItem(parent, item->boundingRect());
        // Leave a pixel of room: QPoint rounding must not put the gesture
        // on the exclusive bottom edge of a clipped viewport.
        const auto offset = rect.height() > parent->height() - 2
            ? rect.center().y() - parent->height() / 2
            : rect.top() < 1 ? rect.top() - 1 : std::max(0.0, rect.bottom() - parent->height() + 1);
        const double origin_y = parent->property("originY").toDouble();
        const double content_height = parent->property("contentHeight").toDouble();
        const double max_y = origin_y + std::max(0.0, content_height - parent->height());
        const double current_y = parent->property("contentY").toDouble();
        const double target_y = std::clamp(current_y + offset, origin_y, max_y);
        if (std::abs(target_y - current_y) > 0.5) {
            parent->setProperty("contentY", target_y);
            scrolled = true;
        }
    }
    return scrolled;
}

inline bool ItemClickableInWindow(QQuickItem* item)
{
    if (!item || !item->window() || !item->window()->contentItem() ||
        !item->isVisible() || !item->isEnabled() || item->width() <= 0 || item->height() <= 0) {
        return false;
    }
    const auto center = item->boundingRect().center();
    for (auto* parent = item->parentItem(); parent; parent = parent->parentItem()) {
        if (parent->clip() && !parent->contains(item->mapToItem(parent, center))) return false;
    }
    return item->window()->contentItem()->contains(item->mapToItem(item->window()->contentItem(), center));
}

inline bool IsDescendantOf(const QQuickItem* item, const QQuickItem* ancestor)
{
    for (const auto* current = item; current; current = current->parentItem()) {
        if (current == ancestor) return true;
    }
    return false;
}

inline bool ItemCoveredByOpenPopup(QQuickItem* item, const QPointF& scene_pos)
{
    if (!item || !item->window()) return false;
    bool covered{false};
    VisitObjectTree(item->window(), [&](QObject* object) -> bool {
        if (!object->inherits("QQuickPopup") || !object->property("visible").toBool()) return true;
        auto* content = object->property("contentItem").value<QQuickItem*>();
        auto* popup_item = content ? content->parentItem() : nullptr;
        if (popup_item && IsDescendantOf(item, popup_item)) return true;
        if (content && IsDescendantOf(item, content)) return true;
        if (object->property("modal").toBool()) {
            covered = true;
            return false;
        }
        if (popup_item && popup_item->isVisible() &&
            popup_item->contains(popup_item->mapFromScene(scene_pos))) {
            covered = true;
            return false;
        }
        return true;
    });
    return covered;
}

inline QMetaMethod FindClickedSignal(const QMetaObject* meta)
{
    if (!meta) return {};
    if (const int idx = meta->indexOfSignal("clicked()"); idx >= 0) {
        return meta->method(idx);
    }
    for (int i = meta->methodCount() - 1; i >= 0; --i) {
        const QMetaMethod method = meta->method(i);
        if (method.methodType() == QMetaMethod::Signal && method.name() == "clicked") {
            return method;
        }
    }
    return {};
}

class MouseDeliveryFilter : public QObject
{
public:
    bool press_seen{false};
    bool release_seen{false};

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::MouseButtonPress) press_seen = true;
        if (event->type() == QEvent::MouseButtonRelease) release_seen = true;
        return QObject::eventFilter(watched, event);
    }
};

// Wait for polish and transitions, scroll into view and verify unclipped,
// enabled bounds. Shared by both click helpers below.
inline bool WaitUntilClickable(QPointer<QQuickItem>& item, QString* error_out, int timeout_ms, bool fail_fast_if_disabled)
{
    const auto fail = [&](const QString& message) {
        if (error_out) *error_out = message;
        return false;
    };
    if (!item || !item->window()) {
        return fail(QStringLiteral("Cannot click detached object"));
    }
    if (!WaitForPolish(item) || !item) {
        return fail(QStringLiteral("Item did not finish layout polish"));
    }
    bool scrolled_any{false};
    bool disabled_in_view{false};
    const bool ready = QTest::qWaitFor([&] {
        if (!item || !item->window() || !TransitionsFinished(item->window())) return false;
        if (EnsureItemInView(item)) {
            scrolled_any = true;
            return false;
        }
        if (fail_fast_if_disabled && !item->isEnabled()) {
            disabled_in_view = true;
            return true;
        }
        return ItemClickableInWindow(item);
    }, timeout_ms);
    if (disabled_in_view && (!item || !item->isEnabled())) {
        return fail(QStringLiteral("Cannot click disabled object"));
    }
    if (!ready || !item) {
        if (item && !item->isEnabled()) {
            return fail(QStringLiteral("Cannot click disabled object"));
        }
        if (!item || !item->isVisible() || item->width() <= 0 || item->height() <= 0) {
            return fail(QStringLiteral("Cannot click hidden or zero-sized object (visible=%1 size=%2x%3)")
                            .arg(item && item->isVisible())
                            .arg(item ? item->width() : -1.0)
                            .arg(item ? item->height() : -1.0));
        }
        const QPointF scene = item->mapToScene(item->boundingRect().center());
        return fail(QStringLiteral("Cannot click object outside visible window bounds or during transition (scene=%1,%2 win=%3x%4 transitions=%5)")
                        .arg(scene.x())
                        .arg(scene.y())
                        .arg(item->window() ? item->window()->width() : -1)
                        .arg(item->window() ? item->window()->height() : -1)
                        .arg(item->window() && TransitionsFinished(item->window())));
    }
    if ((scrolled_any || !ItemClickableInWindow(item)) && (!WaitForPolish(item) || !item || !ItemClickableInWindow(item))) {
        return fail(QStringLiteral("Click target moved out of view after polish"));
    }
    return true;
}

//! A TapHandler attached directly to the item confirms delivery through tapped().
inline QObject* TapHandlerOf(QQuickItem* item)
{
    for (auto* child : item->children()) {
        if (child->inherits("QQuickTapHandler")) return child;
    }
    return nullptr;
}

// Unified strict mouse-click delivery shared by TestBridge and integration tests:
// wait until clickable, deliver a real QTest::mouseClick, and confirm delivery
// reached the target. A target with no clicked() signal, mouse acceptance or
// TapHandler cannot confirm delivery and is rejected; click its handler instead.
inline bool ClickQuickItem(QQuickItem* raw_item, QString* error_out = nullptr, int timeout_ms = 10'000,
                           bool fail_fast_if_disabled = false)
{
    const auto fail = [&](const QString& message) {
        if (error_out) *error_out = message;
        return false;
    };
    QPointer<QQuickItem> item = raw_item;
    if (!WaitUntilClickable(item, error_out, timeout_ms, fail_fast_if_disabled)) return false;
    const QPointF scene_center = item->mapToScene(item->boundingRect().center());
    const QPoint pos = scene_center.toPoint();
    const QMetaMethod clicked_signal = FindClickedSignal(item->metaObject());
    if (clicked_signal.isValid()) {
        QSignalSpy clicked{item, clicked_signal};
        const auto pressed = item->metaObject()->indexOfSignal("pressed()") < 0
            ? nullptr
            : std::make_unique<QSignalSpy>(item, SIGNAL(pressed()));
        QTest::mouseClick(item->window(), Qt::LeftButton, Qt::NoModifier, pos);
        if (clicked.isEmpty()) QCoreApplication::processEvents();
        if (clicked.isEmpty()) {
            return fail(QStringLiteral("Mouse click did not trigger clicked() (pressed=%1)")
                            .arg(pressed ? pressed->count() : -1));
        }
        return true;
    }

    if (ItemCoveredByOpenPopup(item, scene_center)) {
        return fail(QStringLiteral("Click target is covered by an open popup"));
    }
    if (auto* tap_handler = TapHandlerOf(item)) {
        QMetaMethod tapped_signal;
        for (int i = tap_handler->metaObject()->methodCount() - 1; i >= 0 && !tapped_signal.isValid(); --i) {
            const QMetaMethod method = tap_handler->metaObject()->method(i);
            if (method.methodType() == QMetaMethod::Signal && method.name() == "tapped") tapped_signal = method;
        }
        if (!tapped_signal.isValid()) return fail(QStringLiteral("TapHandler has no tapped signal"));
        QSignalSpy tapped{tap_handler, tapped_signal};
        QTest::mouseClick(item->window(), Qt::LeftButton, Qt::NoModifier, pos);
        if (tapped.isEmpty()) QCoreApplication::processEvents();
        if (tapped.isEmpty()) return fail(QStringLiteral("Mouse click did not trigger the TapHandler"));
        return true;
    }
    if ((item->acceptedMouseButtons() & Qt::LeftButton) == 0) {
        return fail(QStringLiteral("%1 (%2) has no clicked() signal, mouse handling or TapHandler to confirm delivery")
                        .arg(item->objectName(), QString::fromLatin1(item->metaObject()->className())));
    }
    MouseDeliveryFilter filter;
    item->installEventFilter(&filter);
    QTest::mouseClick(item->window(), Qt::LeftButton, Qt::NoModifier, pos);
    QCoreApplication::processEvents();
    if (item) item->removeEventFilter(&filter);
    if (!filter.press_seen || !filter.release_seen) {
        return fail(QStringLiteral("Mouse click did not reach target (press=%1 release=%2)")
                        .arg(filter.press_seen)
                        .arg(filter.release_seen));
    }
    return true;
}

//! Click an item that has no pointer handler, only to assert that the click
//! changes nothing. Delivery cannot be verified, so never use this to drive the UI.
inline bool ClickQuickItemWithoutHandler(QQuickItem* raw_item, QString* error_out = nullptr, int timeout_ms = 10'000)
{
    QPointer<QQuickItem> item = raw_item;
    if (!WaitUntilClickable(item, error_out, timeout_ms, /*fail_fast_if_disabled=*/false)) return false;
    QTest::mouseClick(item->window(), Qt::LeftButton, Qt::NoModifier, item->mapToScene(item->boundingRect().center()).toPoint());
    QCoreApplication::processEvents();
    return true;
}

} // namespace qmltest

#endif // BITCOIN_QML_TEST_CLICK_HELPERS_H
