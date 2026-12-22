// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <QtTest/QtTest>

#include <QSet>
#include <QSignalSpy>

#include <qml/models/banlistmodel.h>
#include <test/mocks/mocknode.h>
#include <test/mocks/testsession.h>
#include <test/qt_test_registry.h>
#include <util/translation.h>

#include <netbase.h>

#include <map>
#include <stdexcept>
#include <utility>

namespace {
constexpr int ASYNC_TIMEOUT_MS{2'000};

CSubNet ParseSubnet(const std::string& subnet)
{
    CSubNet parsed = LookupSubNet(subnet);
    if (!parsed.IsValid()) {
        throw std::runtime_error("failed to parse subnet test fixture");
    }
    return parsed;
}

CBanEntry MakeBanEntry(int64_t ban_until)
{
    CBanEntry entry;
    entry.nBanUntil = ban_until;
    return entry;
}
} // namespace

class BanListModelTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void refreshPopulatesRolesAndRows();
    void unbanAtTargetsSelectedSubnet();
    void unbanAtReportsFalseWhenNodeRejectsSubnet();
    void unbanAtIgnoresInvalidRows();
};

void BanListModelTests::refreshPopulatesRolesAndRows()
{
    banmap_t banned;
    const CSubNet subnet_a = ParseSubnet("10.0.0.0/8");
    const CSubNet subnet_b = ParseSubnet("127.0.0.1/32");
    banned.emplace(subnet_a, MakeBanEntry(1'900'000'000));
    banned.emplace(subnet_b, MakeBanEntry(2'000'000'000));

    MockNode node;
    node.get_banned_fn = [&](banmap_t& result) {
        result = banned;
        return true;
    };

    TestNodeSession ts{node};
    BanListModel model{ts.session, nullptr};
    QSignalSpy count_spy(&model, &BanListModel::countChanged);

    model.refresh();
    QTRY_COMPARE_WITH_TIMEOUT(model.count(), 2, ASYNC_TIMEOUT_MS);

    QCOMPARE(node.calls.getBanned.load(), 1);
    QCOMPARE(model.rowCount(), 2);
    QCOMPARE(model.rowCount(model.index(0, 0)), 0);
    QCOMPARE(count_spy.count(), 1);

    const auto roles = model.roleNames();
    QCOMPARE(roles.value(static_cast<int>(BanListModel::BanRoles::AddressRole)), QByteArray{"address"});
    QCOMPARE(roles.value(static_cast<int>(BanListModel::BanRoles::BanUntilRole)), QByteArray{"banUntil"});

    QSet<QString> addresses;
    for (int row = 0; row < model.rowCount(); ++row) {
        const QModelIndex index = model.index(row, 0);
        QVERIFY(index.isValid());

        const QString address = model.data(index, static_cast<int>(BanListModel::BanRoles::AddressRole)).toString();
        QVERIFY(!address.isEmpty());
        addresses.insert(address);

        const QString ban_until = model.data(index, static_cast<int>(BanListModel::BanRoles::BanUntilRole)).toString();
        QVERIFY(!ban_until.isEmpty());
    }

    QVERIFY(addresses.contains(QString::fromStdString(subnet_a.ToString())));
    QVERIFY(addresses.contains(QString::fromStdString(subnet_b.ToString())));
}

void BanListModelTests::unbanAtTargetsSelectedSubnet()
{
    banmap_t banned;
    const CSubNet subnet = ParseSubnet("10.0.0.0/8");
    banned.emplace(subnet, MakeBanEntry(1'900'000'000));

    MockNode node;
    node.get_banned_fn = [&](banmap_t& result) {
        result = banned;
        return true;
    };

    TestNodeSession ts{node};
    BanListModel model{ts.session, nullptr};
    model.refresh();
    QTRY_COMPARE_WITH_TIMEOUT(model.count(), 1, ASYNC_TIMEOUT_MS);

    std::atomic<bool> received_expected_subnet{false};
    node.unban_fn = [&](const CSubNet& value) {
        received_expected_subnet = value.ToString() == subnet.ToString();
        return true;
    };
    QSignalSpy unban_spy(&model, &BanListModel::unbanFinished);
    QVERIFY(model.unbanAt(0));
    QTRY_COMPARE_WITH_TIMEOUT(unban_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QCOMPARE(unban_spy.at(0).at(0).toBool(), true);
    QCOMPARE(node.calls.unban.load(), 1);
    QVERIFY(received_expected_subnet.load());
}

void BanListModelTests::unbanAtReportsFalseWhenNodeRejectsSubnet()
{
    banmap_t banned;
    banned.emplace(ParseSubnet("10.0.0.0/8"), MakeBanEntry(1'900'000'000));

    MockNode node;
    node.get_banned_fn = [&](banmap_t& result) {
        result = banned;
        return true;
    };

    TestNodeSession ts{node};
    BanListModel model{ts.session, nullptr};
    model.refresh();
    QTRY_COMPARE_WITH_TIMEOUT(model.count(), 1, ASYNC_TIMEOUT_MS);

    node.unban_fn = [](const CSubNet&) { return false; };
    QSignalSpy unban_spy(&model, &BanListModel::unbanFinished);
    QVERIFY(model.unbanAt(0));
    QTRY_COMPARE_WITH_TIMEOUT(unban_spy.count(), 1, ASYNC_TIMEOUT_MS);
    QCOMPARE(unban_spy.at(0).at(0).toBool(), false);
    QCOMPARE(node.calls.unban.load(), 1);
}

void BanListModelTests::unbanAtIgnoresInvalidRows()
{
    banmap_t banned;
    banned.emplace(ParseSubnet("10.0.0.0/8"), MakeBanEntry(1'900'000'000));

    MockNode node;
    node.get_banned_fn = [&](banmap_t& result) {
        result = banned;
        return true;
    };

    TestNodeSession ts{node};
    BanListModel model{ts.session, nullptr};
    model.refresh();
    QTRY_COMPARE_WITH_TIMEOUT(model.count(), 1, ASYNC_TIMEOUT_MS);

    QVERIFY(!model.unbanAt(-1));
    QVERIFY(!model.unbanAt(1));
    QCOMPARE(node.calls.unban.load(), 0);
}

BITCOINQML_REGISTER_QT_TEST(BanListModelTests)

#include "test_banlistmodel.moc"
