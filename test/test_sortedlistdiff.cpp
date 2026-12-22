// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/sortedlistdiff.h>
#include <test/qt_test_registry.h>

#include <QAbstractListModel>
#include <QPersistentModelIndex>
#include <QSignalSpy>
#include <QString>
#include <QtTest/QtTest>

#include <utility>
#include <vector>

namespace {

struct Row {
    int key{0};
    QString value;
    bool operator==(const Row&) const = default;
};

class DiffListModel final : public QAbstractListModel
{
    Q_OBJECT
public:
    explicit DiffListModel(QObject* parent = nullptr) : QAbstractListModel(parent) {}

    int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
    }

    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) return {};
        const auto& row = m_rows[static_cast<size_t>(index.row())];
        if (role == Qt::UserRole) return row.key;
        if (role == Qt::DisplayRole) return row.value;
        return {};
    }

    const std::vector<Row>& rows() const { return m_rows; }

    struct Hooks {
        DiffListModel* self;
        bool exists() const { return true; }
        bool alive() const { return true; }
        void beginInsert(int first, int last) { self->beginInsertRows({}, first, last); }
        void endInsert() { self->endInsertRows(); }
        void beginRemove(int first, int last) { self->beginRemoveRows({}, first, last); }
        void endRemove() { self->endRemoveRows(); }
        void emitChanged(int first, int last)
        {
            Q_EMIT self->dataChanged(self->index(first, 0), self->index(last, 0));
        }
        template <typename Apply>
        bool reorder(Apply&& apply, const std::vector<int>& old_to_new)
        {
            Q_EMIT self->layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
            const auto persistent = self->persistentIndexList();
            QModelIndexList updated;
            updated.reserve(persistent.size());
            for (const auto& idx : persistent) {
                const int old_row = idx.row();
                const int new_row = (old_row >= 0 && static_cast<size_t>(old_row) < old_to_new.size())
                    ? old_to_new[static_cast<size_t>(old_row)]
                    : -1;
                updated.push_back(new_row >= 0 ? self->index(new_row, idx.column()) : QModelIndex{});
            }
            apply();
            self->changePersistentIndexList(persistent, updated);
            Q_EMIT self->layoutChanged({}, QAbstractItemModel::VerticalSortHint);
            return true;
        }
    };

    bool applySorted(std::vector<Row> next)
    {
        return listdiff::ApplySorted(
            m_rows, std::move(next),
            [](const Row& r) { return r.key; },
            [](const Row& a, const Row& b) { return a == b; },
            Hooks{this});
    }

    bool applyKeyed(std::vector<Row> next)
    {
        return listdiff::ApplyKeyed(
            m_rows, std::move(next),
            [](const Row& r) { return r.key; },
            [](const Row& a, const Row& b) { return a == b; },
            Hooks{this});
    }

private:
    std::vector<Row> m_rows;
};

} // namespace

class SortedListDiffTests : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void applySortedUpdatesInPlaceWithoutReset()
    {
        DiffListModel model;
        QSignalSpy resets{&model, &QAbstractItemModel::modelReset};
        QSignalSpy inserts{&model, &QAbstractItemModel::rowsInserted};
        QSignalSpy removes{&model, &QAbstractItemModel::rowsRemoved};
        QSignalSpy changes{&model, &QAbstractItemModel::dataChanged};

        QVERIFY(model.applySorted({{1, "a"}, {3, "c"}, {5, "e"}}));
        QCOMPARE(model.rowCount(), 3);
        QCOMPARE(inserts.count(), 1);
        QCOMPARE(resets.count(), 0);

        const QPersistentModelIndex surviving{model.index(1, 0)};
        QCOMPARE(surviving.data(Qt::UserRole).toInt(), 3);

        // Remove key 1, update key 3, insert keys 2 and 4.
        QVERIFY(model.applySorted({{2, "b"}, {3, "c-updated"}, {4, "d"}, {5, "e"}}));
        QCOMPARE(model.rowCount(), 4);
        QCOMPARE(resets.count(), 0);
        QCOMPARE(removes.count(), 1);
        QVERIFY(inserts.count() >= 2);
        QCOMPARE(changes.count(), 1);
        QVERIFY(surviving.isValid());
        QCOMPARE(surviving.row(), 1);
        QCOMPARE(surviving.data(Qt::DisplayRole).toString(), QStringLiteral("c-updated"));

        // Clear to empty and repopulate.
        QVERIFY(model.applySorted({}));
        QCOMPARE(model.rowCount(), 0);
        QVERIFY(!surviving.isValid());
        QVERIFY(model.applySorted({{10, "x"}}));
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(resets.count(), 0);
    }

    void applyKeyedReordersPreservingPersistentIndexesWithoutReset()
    {
        DiffListModel model;
        QSignalSpy resets{&model, &QAbstractItemModel::modelReset};
        QSignalSpy layouts{&model, &QAbstractItemModel::layoutChanged};
        QSignalSpy changes{&model, &QAbstractItemModel::dataChanged};

        QVERIFY(model.applyKeyed({{1, "one"}, {2, "two"}, {3, "three"}, {4, "four"}}));
        const QPersistentModelIndex idx_two{model.index(1, 0)};
        const QPersistentModelIndex idx_four{model.index(3, 0)};

        // Drop 1, reorder 4 before 2, update 2, insert 5 at front.
        QVERIFY(model.applyKeyed({{5, "five"}, {4, "four"}, {3, "three"}, {2, "two-new"}}));
        QCOMPARE(model.rowCount(), 4);
        QCOMPARE(resets.count(), 0);
        QCOMPARE(layouts.count(), 1);
        QCOMPARE(changes.count(), 1);

        QVERIFY(idx_four.isValid());
        QCOMPARE(idx_four.row(), 1);
        QCOMPARE(idx_four.data(Qt::UserRole).toInt(), 4);
        QVERIFY(idx_two.isValid());
        QCOMPARE(idx_two.row(), 3);
        QCOMPARE(idx_two.data(Qt::DisplayRole).toString(), QStringLiteral("two-new"));

        // Disjoint replacement inserts before removing and never resets.
        QVERIFY(model.applyKeyed({{20, "twenty"}, {30, "thirty"}}));
        QCOMPARE(model.rowCount(), 2);
        QVERIFY(!idx_two.isValid());
        QVERIFY(!idx_four.isValid());
        QCOMPARE(resets.count(), 0);

        // Clear to empty and verify idempotent empty->empty.
        QVERIFY(model.applyKeyed({}));
        QCOMPARE(model.rowCount(), 0);
        QVERIFY(model.applyKeyed({}));
        QCOMPARE(resets.count(), 0);
    }
};

BITCOINQML_REGISTER_QT_TEST(SortedListDiffTests)
#include <test_sortedlistdiff.moc>
