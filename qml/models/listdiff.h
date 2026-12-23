// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_LISTDIFF_H
#define BITCOIN_QML_MODELS_LISTDIFF_H

#include <QAbstractItemModel>
#include <QModelIndex>

#include <cstddef>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace listdiff {

/**
 * Updates a QAbstractListModel's backing std::vector<Row> in place to match
 * `next` (identified by unique key `key_of(row)`) without calling
 * beginResetModel(). Emits batched beginRemoveRows / layoutChanged (with
 * changePersistentIndexList) / beginInsertRows / dataChanged so QML ListViews
 * preserve delegates, scroll position, and inline editor focus.
 *
 * Models declare `friend struct listdiff::ModelAccess;` to grant access to
 * QAbstractItemModel's protected notification helpers.
 */
struct ModelAccess {
    template <typename Model, typename Row, typename KeyOf, typename Same>
    static void sync(Model& model, std::vector<Row>& rows, std::vector<Row> next,
                     KeyOf&& key_of, Same&& same)
    {
        if (rows.empty() && next.empty()) return;
        if (rows.empty()) {
            model.beginInsertRows({}, 0, static_cast<int>(next.size()) - 1);
            rows = std::move(next);
            model.endInsertRows();
            return;
        }
        if (next.empty()) {
            model.beginRemoveRows({}, 0, static_cast<int>(rows.size()) - 1);
            rows.clear();
            model.endRemoveRows();
            return;
        }

        using Key = std::decay_t<decltype(key_of(rows.front()))>;
        std::unordered_map<Key, int> next_pos;
        next_pos.reserve(next.size());
        for (int j = 0; j < static_cast<int>(next.size()); ++j) {
            next_pos.emplace(key_of(next[static_cast<size_t>(j)]), j);
        }

        // Pass 1: remove disappeared rows in batched contiguous ranges (back to front).
        std::vector<std::pair<int, int>> remove_ranges;
        for (int i = 0; i < static_cast<int>(rows.size());) {
            if (!next_pos.contains(key_of(rows[static_cast<size_t>(i)]))) {
                const int start = i;
                while (i < static_cast<int>(rows.size())
                       && !next_pos.contains(key_of(rows[static_cast<size_t>(i)]))) {
                    ++i;
                }
                remove_ranges.emplace_back(start, i - 1);
            } else {
                ++i;
            }
        }
        for (auto it = remove_ranges.rbegin(); it != remove_ranges.rend(); ++it) {
            model.beginRemoveRows({}, it->first, it->second);
            rows.erase(rows.begin() + it->first, rows.begin() + it->second + 1);
            model.endRemoveRows();
        }

        // Pass 2: reorder surviving rows via layoutChanged if their relative order changed.
        bool ordered = true;
        int prev_pos = -1;
        for (const auto& row : rows) {
            const int pos = next_pos.at(key_of(row));
            if (pos < prev_pos) ordered = false;
            prev_pos = pos;
        }
        if (!ordered) {
            std::vector<int> next_to_old(next.size(), -1);
            for (size_t i = 0; i < rows.size(); ++i) {
                next_to_old[static_cast<size_t>(next_pos.at(key_of(rows[i])))] = static_cast<int>(i);
            }
            std::vector<int> new_to_old;
            new_to_old.reserve(rows.size());
            std::vector<int> old_to_new(rows.size(), 0);
            for (const int old_idx : next_to_old) {
                if (old_idx < 0) continue;
                old_to_new[static_cast<size_t>(old_idx)] = static_cast<int>(new_to_old.size());
                new_to_old.push_back(old_idx);
            }

            Q_EMIT model.layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
            const auto persistent = model.persistentIndexList();
            QModelIndexList updated;
            updated.reserve(persistent.size());
            for (const auto& idx : persistent) {
                const int old_row = idx.row();
                const int new_row = (old_row >= 0 && static_cast<size_t>(old_row) < old_to_new.size())
                    ? old_to_new[static_cast<size_t>(old_row)]
                    : -1;
                updated.push_back(new_row >= 0 ? model.index(new_row, idx.column()) : QModelIndex{});
            }
            std::vector<Row> reordered;
            reordered.reserve(new_to_old.size());
            for (const int old_idx : new_to_old) {
                reordered.push_back(std::move(rows[static_cast<size_t>(old_idx)]));
            }
            rows = std::move(reordered);
            model.changePersistentIndexList(persistent, updated);
            Q_EMIT model.layoutChanged({}, QAbstractItemModel::VerticalSortHint);
        }

        // Pass 3: surviving rows match next's relative order; batch-insert new rows
        // and collect contiguous dataChanged ranges for modified rows.
        std::vector<std::pair<int, int>> changed_ranges;
        size_t i = 0, j = 0;
        while (j < next.size()) {
            if (i == rows.size() || key_of(rows[i]) != key_of(next[j])) {
                const size_t j_start = j;
                while (j < next.size() && (i == rows.size() || key_of(rows[i]) != key_of(next[j]))) ++j;
                const int count = static_cast<int>(j - j_start);
                const int pos = static_cast<int>(i);
                model.beginInsertRows({}, pos, pos + count - 1);
                rows.insert(rows.begin() + pos,
                            std::make_move_iterator(next.begin() + static_cast<ptrdiff_t>(j_start)),
                            std::make_move_iterator(next.begin() + static_cast<ptrdiff_t>(j)));
                model.endInsertRows();
                i += static_cast<size_t>(count);
            } else {
                const bool changed = !same(rows[i], next[j]);
                rows[i] = std::move(next[j]);
                if (changed) {
                    const int row = static_cast<int>(i);
                    if (!changed_ranges.empty() && changed_ranges.back().second + 1 == row) {
                        changed_ranges.back().second = row;
                    } else {
                        changed_ranges.emplace_back(row, row);
                    }
                }
                ++i;
                ++j;
            }
        }

        for (const auto& [first, last] : changed_ranges) {
            Q_EMIT model.dataChanged(model.index(first, 0), model.index(last, 0));
        }
    }
};

template <typename Model, typename Row, typename KeyOf, typename Same>
void SyncRows(Model& model, std::vector<Row>& rows, std::vector<Row> next,
              KeyOf&& key_of, Same&& same)
{
    ModelAccess::sync(model, rows, std::move(next),
                      std::forward<KeyOf>(key_of), std::forward<Same>(same));
}

} // namespace listdiff

#endif // BITCOIN_QML_MODELS_LISTDIFF_H
