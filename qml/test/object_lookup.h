// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_TEST_OBJECT_LOOKUP_H
#define BITCOIN_QML_TEST_OBJECT_LOOKUP_H

// Object lookup shared by the functional-test bridge and the integration
// fixture, so both resolve object names with the same rules.

#include <qml/test/click_helpers.h>

#include <QList>
#include <QObject>
#include <QQuickItem>
#include <QString>
#include <QStringList>

#include <optional>

namespace qmltest {
struct NamedObject {
    QObject* object{nullptr};
    //! Why no object was chosen; empty when the name does not exist.
    QString error;
};

//! Choose one of the objects sharing a name, or explain why the name is ambiguous.
//! Retained pages, per-wallet views and declared-but-closed popups reuse names, so
//! prefer exactly one visible match, then exactly one match inside a visible item.
//! Never pick an arbitrary duplicate: a test could otherwise read or drive a hidden
//! copy. Narrow the lookup scope when this reports an ambiguity.
inline NamedObject SelectNamedObject(const QList<QObject*>& matches, const QString& name, bool visible_only = false)
{
    const auto choose = [&](const QList<QObject*>& candidates, const char* kind) -> std::optional<NamedObject> {
        if (candidates.size() == 1) return NamedObject{candidates.first(), {}};
        if (candidates.size() > 1) {
            return NamedObject{nullptr, QStringLiteral("%1 %2 are named %3")
                                            .arg(candidates.size()).arg(QString::fromLatin1(kind), name)};
        }
        return std::nullopt;
    };
    QList<QObject*> visible_items;
    QList<QObject*> visible_objects;
    for (auto* object : matches) {
        if (auto* item = qobject_cast<QQuickItem*>(object)) {
            if (item->isVisible()) visible_items.append(object);
        } else if (object->property("visible").toBool()) {
            // Popups and windows are not items but report their visibility.
            visible_objects.append(object);
        }
    }
    if (auto chosen = choose(visible_items, "visible objects")) return *chosen;
    if (auto chosen = choose(visible_objects, "visible objects")) return *chosen;
    if (visible_only) return {};
    if (matches.size() == 1) return {matches.first(), {}};
    // Closed popups and nonvisual objects declared inside the shown page belong
    // to it; copies declared inside hidden retained pages do not.
    QList<QObject*> in_visible_item;
    for (auto* object : matches) {
        for (auto* parent = object->parent(); parent; parent = parent->parent()) {
            if (auto* item = qobject_cast<QQuickItem*>(parent)) {
                if (item->isVisible()) in_visible_item.append(object);
                break;
            }
        }
    }
    if (auto chosen = choose(in_visible_item, "hidden objects inside visible items")) return *chosen;
    if (matches.isEmpty()) return {};
    return {nullptr, QStringLiteral("%1 hidden objects are named %2").arg(matches.size()).arg(name)};
}

inline NamedObject FindNamedObject(const QList<QObject*>& roots, const QString& name, bool visible_only = false)
{
    QList<QObject*> matches;
    for (auto* root : roots) {
        VisitObjectTree(root, [&](QObject* object) {
            if (object->objectName() == name && !matches.contains(object)) matches.append(object);
        });
    }
    return SelectNamedObject(matches, name, visible_only);
}

//! Look a name up in the selected wallet's view first, then the whole application.
//! Each open wallet keeps its own pages, so closed popups share names across wallets.
inline NamedObject FindInApplication(const QList<QObject*>& roots, const QString& name, bool visible_only = false)
{
    const auto host = FindNamedObject(roots, QStringLiteral("walletViewsHost"));
    for (auto* parent = host.object; parent; parent = parent->parent()) {
        if (parent->metaObject()->indexOfProperty("activeView") < 0) continue;
        if (auto* view = parent->property("activeView").value<QObject*>()) {
            auto scoped = FindNamedObject({view}, name, visible_only);
            if (scoped.object || !scoped.error.isEmpty()) return scoped;
        }
        break;
    }
    return FindNamedObject(roots, name, visible_only);
}

//! Return "objectName.property" for every text-bearing property containing the
//! secret, including retained pages, popups and unnamed objects. Never return
//! the secret itself, so failure diagnostics do not reveal it.
inline QStringList SecretTextLocations(QObject* root, const QString& secret)
{
    QStringList locations;
    if (secret.isEmpty()) return locations;
    VisitObjectTree(root, [&](QObject* object) {
        for (const char* property : {"text", "errorText", "message"}) {
            if (object->property(property).toString().contains(secret)) {
                locations.append(QStringLiteral("%1.%2").arg(object->objectName(), QString::fromLatin1(property)));
            }
        }
    });
    return locations;
}
} // namespace qmltest

#endif // BITCOIN_QML_TEST_OBJECT_LOOKUP_H
