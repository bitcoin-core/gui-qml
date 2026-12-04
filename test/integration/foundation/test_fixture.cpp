// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <test/integration/runner/test_cases.h>
#include <test/integration/fixture/test_util.h>

#include <QQmlComponent>
#include <QSignalSpy>

class FixtureIntegrationTests : public QObject
{
    Q_OBJECT
    BitcoinQmlApplication& m_app;

public:
    explicit FixtureIntegrationTests(BitcoinQmlApplication& app) : m_app{app} {}

private Q_SLOTS:
    void canceledPressIsNotReportedAsAClick()
    {
        QQmlComponent component{&m_app.engine()};
        component.setData(R"(
            import QtQuick 2.15
            import QtQuick.Controls 2.15
            Button {
                width: 120; height: 40
                objectName: "cancelingButton"
                onPressed: enabled = false
            }
        )", QUrl{});
        std::unique_ptr<QObject> object{component.create()};
        QVERIFY2(object, qPrintable(component.errorString()));
        auto* button = qobject_cast<QQuickItem*>(object.get());
        QVERIFY(button);
        button->setParentItem(m_app.window()->contentItem());
        QSignalSpy pressed{button, SIGNAL(pressed())};
        QSignalSpy clicked{button, SIGNAL(clicked())};
        QVERIFY(!qmltest::Click(button));
        QCOMPARE(pressed.count(), 1);
        QCOMPARE(clicked.count(), 0);
    }

    void clickRescrollsAfterDeferredLayoutChanges()
    {
        QQmlComponent component{&m_app.engine()};
        component.setData(R"(
            import QtQuick 2.15
            import QtQuick.Controls 2.15
            Flickable {
                id: viewport
                width: 200; height: 150; clip: true
                contentWidth: width; contentHeight: 600
                property bool adjusted: false
                onContentYChanged: {
                    if (adjusted) return
                    adjusted = true
                    Qt.callLater(function() {
                        target.y += 150
                        contentHeight += 150
                        target.enabled = true
                    })
                }
                Button {
                    id: target
                    objectName: "deferredLayoutButton"
                    y: 500; width: 120; height: 40
                    enabled: false
                }
            }
        )", QUrl{});
        std::unique_ptr<QObject> object{component.create()};
        QVERIFY2(object, qPrintable(component.errorString()));
        auto* viewport = qobject_cast<QQuickItem*>(object.get());
        QVERIFY(viewport);
        viewport->setParentItem(m_app.window()->contentItem());
        auto* button = qmltest::Find(viewport, "deferredLayoutButton");
        QVERIFY(button);
        QSignalSpy clicked{button, SIGNAL(clicked())};
        QVERIFY(qmltest::Click(m_app, "deferredLayoutButton"));
        QCOMPARE(clicked.count(), 1);
    }

    void secretTextSweepIncludesVisualAndObjectChildren()
    {
        QObject owner;
        QQuickItem visual;
        visual.setParentItem(m_app.window()->contentItem());
        visual.setObjectName("visualSecretProbe");
        visual.setProperty("message", "prefix sensitive token suffix");
        QObject child{&owner};
        child.setObjectName("objectSecretProbe");
        child.setProperty("errorText", "sensitive token");
        visual.setParent(&owner);
        QCOMPARE(qmltest::SecretTextLocations(m_app.window(), "sensitive token"),
                 QStringList{"visualSecretProbe.message"});
        const auto owner_leaks = qmltest::SecretTextLocations(&owner, "sensitive token");
        QCOMPARE(owner_leaks.size(), 2);
        QVERIFY(owner_leaks.contains("visualSecretProbe.message"));
        QVERIFY(owner_leaks.contains("objectSecretProbe.errorText"));
        visual.setProperty("message", QString{});
        QVERIFY(qmltest::SecretTextLocations(m_app.window(), "sensitive token").isEmpty());
    }

    void duplicateNamesResolveOnlyWhenUnambiguous()
    {
        QQmlComponent component{&m_app.engine()};
        component.setData(R"(
            import QtQuick 2.15
            Item {
                property alias firstVisible: first.visible
                property alias secondVisible: second.visible
                Item { id: first; objectName: "duplicateProbe"; visible: false; width: 10; height: 10 }
                Item { id: second; objectName: "duplicateProbe"; visible: false; width: 10; height: 10 }
                Item {
                    id: shownPage
                    QtObject { objectName: "declaredProbe" }
                }
                Item {
                    id: retainedPage
                    visible: false
                    QtObject { objectName: "declaredProbe" }
                }
            }
        )", QUrl{});
        std::unique_ptr<QObject> object{component.create()};
        QVERIFY2(object, qPrintable(component.errorString()));
        auto* root = qobject_cast<QQuickItem*>(object.get());
        QVERIFY(root);
        root->setParentItem(m_app.window()->contentItem());

        // Two hidden copies are ambiguous: never pick one arbitrarily.
        auto found = qmltest::FindNamedObject({root}, "duplicateProbe");
        QVERIFY(!found.object);
        QVERIFY2(found.error.contains("2 hidden objects"), qPrintable(found.error));
        // Exactly one visible copy wins.
        root->setProperty("secondVisible", true);
        found = qmltest::FindNamedObject({root}, "duplicateProbe");
        QVERIFY(found.object);
        QVERIFY(found.object->property("visible").toBool());
        // Two visible copies are ambiguous too.
        root->setProperty("firstVisible", true);
        found = qmltest::FindNamedObject({root}, "duplicateProbe");
        QVERIFY(!found.object);
        QVERIFY2(found.error.contains("2 visible objects"), qPrintable(found.error));
        // Nonvisual objects resolve to the copy declared in the shown page.
        found = qmltest::FindNamedObject({root}, "declaredProbe");
        QVERIFY(found.object);
        QVERIFY(qobject_cast<QQuickItem*>(found.object->parent())->isVisible());
        QVERIFY(!qmltest::FindNamedObject({root}, "declaredProbe", /*visible_only=*/true).object);
        QVERIFY(qmltest::FindNamedObject({root}, "missingProbe").error.isEmpty());
    }

    void clickRequiresAHandlerAndConfirmsDelivery()
    {
        QQmlComponent component{&m_app.engine()};
        component.setData(R"(
            import QtQuick 2.15
            Item {
                width: 300; height: 60
                Rectangle { objectName: "decorationProbe"; width: 80; height: 40 }
                MouseArea { objectName: "mouseAreaProbe"; x: 100; width: 80; height: 40 }
            }
        )", QUrl{});
        std::unique_ptr<QObject> object{component.create()};
        QVERIFY2(object, qPrintable(component.errorString()));
        auto* root = qobject_cast<QQuickItem*>(object.get());
        QVERIFY(root);
        root->setParentItem(m_app.window()->contentItem());

        // Without a clicked/released/pressed signal, delivery cannot be proven.
        auto* decoration = qmltest::Find(root, "decorationProbe");
        QVERIFY(decoration);
        QVERIFY(!qmltest::Click(decoration));
        QVERIFY(qmltest::ClickWithoutHandler(decoration));

        // MouseArea reports delivery through clicked(QQuickMouseEvent*).
        auto* mouse_area = qobject_cast<QQuickItem*>(qmltest::Find(root, "mouseAreaProbe"));
        QVERIFY(mouse_area);
        QSignalSpy clicked{mouse_area, SIGNAL(clicked(QQuickMouseEvent*))};
        QVERIFY(qmltest::Click(mouse_area));
        QCOMPARE(clicked.count(), 1);
    }

    void clickWaitsForAControlToBecomeEnabled()
    {
        QQmlComponent component{&m_app.engine()};
        component.setData(R"(
            import QtQuick 2.15
            import QtQuick.Controls 2.15
            Item {
                width: 300; height: 60
                Button { objectName: "laterProbe"; width: 120; height: 40; enabled: false
                         Timer { interval: 200; running: true; onTriggered: parent.enabled = true } }
                Button { objectName: "neverProbe"; x: 150; width: 120; height: 40; enabled: false }
            }
        )", QUrl{});
        std::unique_ptr<QObject> object{component.create()};
        QVERIFY2(object, qPrintable(component.errorString()));
        auto* root = qobject_cast<QQuickItem*>(object.get());
        QVERIFY(root);
        root->setParentItem(m_app.window()->contentItem());

        auto* later = qobject_cast<QQuickItem*>(qmltest::Find(root, "laterProbe"));
        QVERIFY(later);
        QSignalSpy clicked{later, SIGNAL(clicked())};
        QVERIFY(qmltest::Click(later));
        QCOMPARE(clicked.count(), 1);
        QString error;
        QVERIFY(!qmltest::ClickQuickItem(qobject_cast<QQuickItem*>(qmltest::Find(root, "neverProbe")), &error, 500));
        QCOMPARE(error, QStringLiteral("Cannot click disabled object"));
    }
};

std::unique_ptr<QObject> CreateFixtureTests(BitcoinQmlApplication& app, WalletMode)
{
    return std::make_unique<FixtureIntegrationTests>(app);
}

#include <test_fixture.moc>
