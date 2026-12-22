// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/listdiff.h>
#include <test/qt_test_registry.h>

#include <QAbstractListModel>
#include <QPersistentModelIndex>
#include <QSignalSpy>
#include <QtTest/QtTest>

#include <string>
#include <vector>

namespace {

struct Row {
    int key;
    std::string value;
    bool operator==(const Row&) const = default;
};

class SampleListModel : public QAbstractListModel
{
    Q_OBJECT
    friend struct listdiff::ModelAccess;

public:
    int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
    }

    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) return {};
        if (role == Qt::DisplayRole) return QString::fromStdString(m_rows[static_cast<size_t>(index.row())].value);
        return {};
    }

    void sync(std::vector<Row> next)
    {
        listdiff::SyncRows(
            *this, m_rows, std::move(next),
            [](const Row& r) { return r.key; },
            [](const Row& a, const Row& b) { return a == b; });
    }

    const std::vector<Row>& rows() const { return m_rows; }

private:
    std::vector<Row> m_rows;
};

} // namespace

class ListDiffTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void batchedRemovesInsertsAndCoalescedDataChangedWithoutReset()
    {
        SampleListModel model;
        QSignalSpy reset_spy{&model, &QAbstractItemModel::modelReset};
        QSignalSpy insert_spy{&model, &QAbstractItemModel::rowsInserted};
        QSignalSpy remove_spy{&model, &QAbstractItemModel::rowsRemoved};
        QSignalSpy changed_spy{&model, &QAbstractItemModel::dataChanged};

        model.sync({{1, "a"}, {2, "b"}, {3, "c"}, {4, "d"}, {5, "e"}});
        QCOMPARE(model.rowCount(), 5);
        QCOMPARE(insert_spy.count(), 1);
        QCOMPARE(reset_spy.count(), 0);

        insert_spy.clear();
        remove_spy.clear();
        changed_spy.clear();

        // Remove 2 & 3 (one contiguous batch), update 4 & 5 (one coalesced
        // dataChanged range), insert 6 & 7 (one contiguous batch).
        model.sync({{1, "a"}, {4, "D"}, {5, "E"}, {6, "f"}, {7, "g"}});
        QCOMPARE(reset_spy.count(), 0);
        QCOMPARE(remove_spy.count(), 1);
        QCOMPARE(remove_spy.at(0).at(1).toInt(), 1);
        QCOMPARE(remove_spy.at(0).at(2).toInt(), 2);
        QCOMPARE(insert_spy.count(), 1);
        QCOMPARE(insert_spy.at(0).at(1).toInt(), 3);
        QCOMPARE(insert_spy.at(0).at(2).toInt(), 4);
        QCOMPARE(changed_spy.count(), 1);
        QCOMPARE(changed_spy.at(0).at(0).toModelIndex().row(), 1);
        QCOMPARE(changed_spy.at(0).at(1).toModelIndex().row(), 2);
        QCOMPARE(model.rows(), (std::vector<Row>{{1, "a"}, {4, "D"}, {5, "E"}, {6, "f"}, {7, "g"}}));
    }

    void reorderUpdatesPersistentIndexesWithoutReset()
    {
        SampleListModel model;
        QSignalSpy reset_spy{&model, &QAbstractItemModel::modelReset};
        QSignalSpy layout_spy{&model, &QAbstractItemModel::layoutChanged};

        model.sync({{1, "one"}, {2, "two"}, {3, "three"}});
        const QPersistentModelIndex idx_one = model.index(0, 0);
        const QPersistentModelIndex idx_three = model.index(2, 0);

        model.sync({{3, "three"}, {1, "one"}, {2, "two"}});
        QCOMPARE(reset_spy.count(), 0);
        QCOMPARE(layout_spy.count(), 1);
        QVERIFY(idx_one.isValid());
        QVERIFY(idx_three.isValid());
        QCOMPARE(idx_three.row(), 0);
        QCOMPARE(idx_one.row(), 1);
        QCOMPARE(idx_one.data().toString(), QStringLiteral("one"));
        QCOMPARE(idx_three.data().toString(), QStringLiteral("three"));
    }

    void emptyAndClearTransitions()
    {
        SampleListModel model;
        QSignalSpy reset_spy{&model, &QAbstractItemModel::modelReset};
        QSignalSpy remove_spy{&model, &QAbstractItemModel::rowsRemoved};

        model.sync({});
        QCOMPARE(model.rowCount(), 0);

        model.sync({{1, "a"}, {2, "b"}});
        QCOMPARE(model.rowCount(), 2);

        model.sync({});
        QCOMPARE(model.rowCount(), 0);
        QCOMPARE(remove_spy.count(), 1);
        QCOMPARE(reset_spy.count(), 0);
    }
};

BITCOINQML_REGISTER_QT_TEST(ListDiffTests)
#include <test_listdiff.moc>
