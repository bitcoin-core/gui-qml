// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_SORTEDLISTDIFF_H
#define BITCOIN_QML_MODELS_SORTEDLISTDIFF_H

#include <algorithm>
#include <cstddef>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace listdiff {

/** Apply a sorted-ascending snapshot to \p rows in place with batched
 * contiguous removals, batched contiguous insertions, and coalesced or
 * per-row dataChanged notifications. Returns false if \p hooks.alive() became
 * false mid-way. */
template <typename Row, typename KeyOf, typename Same, typename Hooks>
bool ApplySorted(std::vector<Row>& rows, std::vector<Row> next, KeyOf&& key_of, Same&& same, Hooks&& hooks)
{
    if (rows.empty() && next.empty()) return true;
    if (rows.empty() && !next.empty()) {
        hooks.beginInsert(0, static_cast<int>(next.size()) - 1);
        if (!hooks.exists()) return false;
        rows = std::move(next);
        if constexpr (requires(const Row& r) { hooks.onInserted(r); }) {
            for (const auto& row : rows) hooks.onInserted(row);
        }
        hooks.endInsert();
        return hooks.alive();
    }
    if (next.empty() && !rows.empty()) {
        if constexpr (requires(const Row& r) { hooks.onRemoved(r); }) {
            for (const auto& row : rows) hooks.onRemoved(row);
        }
        hooks.beginRemove(0, static_cast<int>(rows.size()) - 1);
        if (!hooks.exists()) return false;
        if constexpr (requires(const Row& r) { hooks.onRemoving(r); }) {
            for (const auto& row : rows) hooks.onRemoving(row);
        }
        rows.clear();
        hooks.endRemove();
        return hooks.alive();
    }

    // Pass 1: remove disappeared rows in batched contiguous ranges (back to front).
    std::vector<std::pair<int, int>> remove_ranges;
    {
        size_t i = 0, j = 0;
        while (i < rows.size()) {
            while (j < next.size() && key_of(next[j]) < key_of(rows[i])) ++j;
            if (j < next.size() && key_of(next[j]) == key_of(rows[i])) {
                ++i;
                ++j;
            } else {
                const int start = static_cast<int>(i);
                while (i < rows.size() && (j >= next.size() || key_of(rows[i]) < key_of(next[j]))) {
                    if constexpr (requires(const Row& r) { hooks.onRemoved(r); }) hooks.onRemoved(rows[i]);
                    ++i;
                }
                remove_ranges.emplace_back(start, static_cast<int>(i) - 1);
            }
        }
    }
    for (auto it = remove_ranges.rbegin(); it != remove_ranges.rend(); ++it) {
        hooks.beginRemove(it->first, it->second);
        if (!hooks.exists()) return false;
        if constexpr (requires(const Row& r) { hooks.onRemoving(r); }) {
            for (int r = it->first; r <= it->second; ++r) hooks.onRemoving(rows[static_cast<size_t>(r)]);
        }
        rows.erase(rows.begin() + it->first, rows.begin() + it->second + 1);
        hooks.endRemove();
        if (!hooks.alive()) return false;
    }

    // Pass 2: insert newly arrived rows in batched contiguous ranges and update changed rows.
    std::vector<std::pair<int, int>> changed_ranges;
    {
        size_t i = 0, j = 0;
        while (j < next.size()) {
            if (i == rows.size() || key_of(next[j]) < key_of(rows[i])) {
                const size_t j_start = j;
                while (j < next.size() && (i == rows.size() || key_of(next[j]) < key_of(rows[i]))) ++j;
                const int count = static_cast<int>(j - j_start);
                const int pos = static_cast<int>(i);
                hooks.beginInsert(pos, pos + count - 1);
                if (!hooks.exists()) return false;
                if constexpr (requires(const Row& r) { hooks.onInserted(r); }) {
                    for (size_t k = j_start; k < j; ++k) hooks.onInserted(next[k]);
                }
                rows.insert(rows.begin() + pos,
                            std::make_move_iterator(next.begin() + static_cast<ptrdiff_t>(j_start)),
                            std::make_move_iterator(next.begin() + static_cast<ptrdiff_t>(j)));
                hooks.endInsert();
                if (!hooks.alive()) return false;
                i += static_cast<size_t>(count);
            } else {
                if constexpr (requires(int r, Row& cur, Row&& inc) { hooks.updateRow(r, cur, std::move(inc)); }) {
                    if (!hooks.updateRow(static_cast<int>(i), rows[i], std::move(next[j]))) return false;
                } else if (!same(rows[i], next[j])) {
                    rows[i] = std::move(next[j]);
                    const int row = static_cast<int>(i);
                    if (!changed_ranges.empty() && changed_ranges.back().second + 1 == row) {
                        changed_ranges.back().second = row;
                    } else {
                        changed_ranges.emplace_back(row, row);
                    }
                    if constexpr (requires(const Row& r) { hooks.onUpdated(r); }) hooks.onUpdated(rows[i]);
                }
                ++i;
                ++j;
            }
        }
    }

    if constexpr (!requires(int r, Row& cur, Row&& inc) { hooks.updateRow(r, cur, std::move(inc)); }) {
        for (const auto& [first, last] : changed_ranges) {
            hooks.emitChanged(first, last);
            if (!hooks.alive()) return false;
        }
    }
    return true;
}

/** Apply an arbitrary-order unique-keyed snapshot to \p rows in O(N + M) time
 * without calling beginResetModel():
 *  - Disjoint non-empty switches insert before removing so views never drain to 0.
 *  - Surviving rows are reordered in one O(N) layoutChanged pass when order changes.
 *  - Removals and insertions are batched into contiguous ranges. */
template <typename Row, typename KeyOf, typename Same, typename Hooks>
bool ApplyKeyed(std::vector<Row>& rows, std::vector<Row> next, KeyOf&& key_of, Same&& same, Hooks&& hooks)
{
    if (rows.empty() && next.empty()) return true;
    if (rows.empty() && !next.empty()) {
        hooks.beginInsert(0, static_cast<int>(next.size()) - 1);
        if (!hooks.exists()) return false;
        rows = std::move(next);
        if constexpr (requires(const Row& r) { hooks.onInserted(r); }) {
            for (const auto& row : rows) hooks.onInserted(row);
        }
        if constexpr (requires { hooks.onMutated(); }) hooks.onMutated();
        hooks.endInsert();
        return hooks.alive();
    }
    if (next.empty() && !rows.empty()) {
        hooks.beginRemove(0, static_cast<int>(rows.size()) - 1);
        if (!hooks.exists()) return false;
        if constexpr (requires(const Row& r) { hooks.onRemoving(r); }) {
            for (const auto& row : rows) hooks.onRemoving(row);
        }
        rows.clear();
        if constexpr (requires { hooks.onMutated(); }) hooks.onMutated();
        hooks.endRemove();
        return hooks.alive();
    }

    using Key = std::decay_t<decltype(key_of(rows.front()))>;
    std::unordered_map<Key, int> next_pos;
    next_pos.reserve(next.size());
    for (int j = 0; j < static_cast<int>(next.size()); ++j) {
        next_pos.emplace(key_of(next[static_cast<size_t>(j)]), j);
    }

    const bool has_kept = std::any_of(rows.begin(), rows.end(), [&](const Row& r) {
        return next_pos.contains(key_of(r));
    });
    if (!has_kept) {
        const int next_count = static_cast<int>(next.size());
        const int old_count = static_cast<int>(rows.size());
        hooks.beginInsert(0, next_count - 1);
        if (!hooks.exists()) return false;
        if constexpr (requires(const Row& r) { hooks.onInserted(r); }) {
            for (const auto& row : next) hooks.onInserted(row);
        }
        rows.insert(rows.begin(), std::make_move_iterator(next.begin()), std::make_move_iterator(next.end()));
        if constexpr (requires { hooks.onMutated(); }) hooks.onMutated();
        hooks.endInsert();
        if (!hooks.alive()) return false;

        hooks.beginRemove(next_count, next_count + old_count - 1);
        if (!hooks.exists()) return false;
        if constexpr (requires(const Row& r) { hooks.onRemoving(r); }) {
            for (int r = next_count; r < next_count + old_count; ++r) hooks.onRemoving(rows[static_cast<size_t>(r)]);
        }
        rows.erase(rows.begin() + next_count, rows.end());
        if constexpr (requires { hooks.onMutated(); }) hooks.onMutated();
        hooks.endRemove();
        return hooks.alive();
    }

    // Pass 1: remove obsolete rows in batched contiguous ranges (back to front).
    std::vector<std::pair<int, int>> remove_ranges;
    for (int i = 0; i < static_cast<int>(rows.size());) {
        if (!next_pos.contains(key_of(rows[static_cast<size_t>(i)]))) {
            const int start = i;
            while (i < static_cast<int>(rows.size()) && !next_pos.contains(key_of(rows[static_cast<size_t>(i)]))) ++i;
            remove_ranges.emplace_back(start, i - 1);
        } else {
            ++i;
        }
    }
    for (auto it = remove_ranges.rbegin(); it != remove_ranges.rend(); ++it) {
        hooks.beginRemove(it->first, it->second);
        if (!hooks.exists()) return false;
        if constexpr (requires(const Row& r) { hooks.onRemoving(r); }) {
            for (int r = it->first; r <= it->second; ++r) hooks.onRemoving(rows[static_cast<size_t>(r)]);
        }
        rows.erase(rows.begin() + it->first, rows.begin() + it->second + 1);
        if constexpr (requires { hooks.onMutated(); }) hooks.onMutated();
        hooks.endRemove();
        if (!hooks.alive()) return false;
    }

    // Pass 2: reorder surviving rows in O(N + M) via layoutChanged if relative order changed.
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
        auto apply_reorder = [&] {
            std::vector<Row> reordered;
            reordered.reserve(new_to_old.size());
            for (const int old_idx : new_to_old) {
                reordered.push_back(std::move(rows[static_cast<size_t>(old_idx)]));
            }
            rows = std::move(reordered);
            if constexpr (requires { hooks.onMutated(); }) hooks.onMutated();
        };
        if (!hooks.reorder(apply_reorder, old_to_new)) return false;
    }

    // Pass 3: surviving rows match next's relative order; batch-insert new rows and update existing ones.
    std::vector<std::pair<int, int>> changed_ranges;
    size_t i = 0, j = 0;
    while (j < next.size()) {
        if (i == rows.size() || key_of(rows[i]) != key_of(next[j])) {
            const size_t j_start = j;
            while (j < next.size() && (i == rows.size() || key_of(rows[i]) != key_of(next[j]))) ++j;
            const int count = static_cast<int>(j - j_start);
            const int pos = static_cast<int>(i);
            hooks.beginInsert(pos, pos + count - 1);
            if (!hooks.exists()) return false;
            if constexpr (requires(const Row& r) { hooks.onInserted(r); }) {
                for (size_t k = j_start; k < j; ++k) hooks.onInserted(next[k]);
            }
            rows.insert(rows.begin() + pos,
                        std::make_move_iterator(next.begin() + static_cast<ptrdiff_t>(j_start)),
                        std::make_move_iterator(next.begin() + static_cast<ptrdiff_t>(j)));
            if constexpr (requires { hooks.onMutated(); }) hooks.onMutated();
            hooks.endInsert();
            if (!hooks.alive()) return false;
            i += static_cast<size_t>(count);
        } else {
            if constexpr (requires(int r, Row& cur, Row&& inc) { hooks.updateRow(r, cur, std::move(inc)); }) {
                if (!hooks.updateRow(static_cast<int>(i), rows[i], std::move(next[j]))) return false;
            } else if (!same(rows[i], next[j])) {
                rows[i] = std::move(next[j]);
                const int row = static_cast<int>(i);
                if (!changed_ranges.empty() && changed_ranges.back().second + 1 == row) {
                    changed_ranges.back().second = row;
                } else {
                    changed_ranges.emplace_back(row, row);
                }
            } else {
                rows[i] = std::move(next[j]);
            }
            ++i;
            ++j;
        }
    }

    if constexpr (!requires(int r, Row& cur, Row&& inc) { hooks.updateRow(r, cur, std::move(inc)); }) {
        for (const auto& [first, last] : changed_ranges) {
            hooks.emitChanged(first, last);
            if (!hooks.alive()) return false;
        }
    }
    return true;
}

} // namespace listdiff

#endif // BITCOIN_QML_MODELS_SORTEDLISTDIFF_H
