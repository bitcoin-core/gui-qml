// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_PAYMENTIMPORTTARGET_H
#define BITCOIN_QML_PAYMENTIMPORTTARGET_H

#include <qml/paymentimportbatch.h>
#include <qml/paymentimportflow.h>

#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <utility>

namespace paymentimport {
struct CommandKey {
    uint64_t owner{0}, child{0};
    auto operator<=>(const CommandKey&) const = default;
};
struct ApplyResult {
    Result result;
    std::optional<senddraft::Recipient> recipient_view;
    bool amount_changed{false}, private_note_changed{false};
};

class DraftTarget
{
public:
    std::optional<ApplyResult> query(CommandKey key) const {
        const auto found = m_results.find(key);
        return found == m_results.end() ? std::nullopt : std::optional{found->second};
    }

    std::optional<ApplyResult> apply(CommandKey key, Child child, PaymentBatch batch,
                                      const Target& current, senddraft::Draft& draft) {
        if (const auto previous = query(key)) return previous;
        if (!key.owner || key.child != child.id || !child.id || !child.source)
            return {};
        ApplyResult result{Result{child, Outcome::Rejected, 0, current.revision}, {}};
        if (child.kind != ChildKind::Apply || !current.available || !current.compatible ||
            child.target.opening != current.opening || child.target.draft != current.draft ||
            child.target.recipient != current.recipient || batch.recipient != current.recipient)
            return remember(key, std::move(result));
        if (child.target.revision != current.revision) {
            result.result.outcome = Outcome::Stale;
            return remember(key, std::move(result));
        }
        const auto found = draft.recipients().find(current.recipient);
        if (found == draft.recipients().end() || current.revision == std::numeric_limits<uint64_t>::max())
            return remember(key, std::move(result));

        // Validation can settle without changing intent. Use the current
        // tuple only after checking the entire draft's semantic revision.
        batch.expected_revision = found->second.revision;
        batch.expected_amount_intent = found->second.amount_intent_revision;
        batch.replace_existing = child.replace_existing;
        auto prepared = PreparePaymentBatch(found->second, batch);
        if (prepared.status != BatchStatus::Prepared || !prepared.recipient)
            return remember(key, std::move(result));
        if (prepared.amount_changed && prepared.recipient->amount_intent_revision == std::numeric_limits<uint64_t>::max())
            return remember(key, std::move(result));

        // Stage all changes and the result before touching the live draft.
        // Allocation or validation failure cannot install half a URI.
        auto replacement = draft;
        auto value = std::move(*prepared.recipient);
        if (prepared.amount_changed) ++value.amount_intent_revision;
        if (!replacement.update(value)) return remember(key, std::move(result));
        if (prepared.amount_changed && !replacement.choose(value.recipient_id, senddraft::AmountMode::Fixed,
                                                           value.amount_intent_revision, {}))
            return remember(key, std::move(result));
        result.recipient_view = replacement.recipients().at(value.recipient_id);
        result.amount_changed = prepared.amount_changed;
        result.private_note_changed = prepared.private_note_changed;
        result.result.outcome = Outcome::Applied;
        result.result.result = current.revision + 1;
        result.result.revision = current.revision + 1;
        auto applied = remember(key, std::move(result));
        draft = std::move(replacement);
        return applied;
    }

    bool acknowledge(CommandKey key, const Child& child) {
        const auto found = m_results.find(key);
        if (found == m_results.end() || found->second.result.child != child) return false;
        m_results.erase(found);
        return true;
    }
    size_t retained() const { return m_results.size(); }

private:
    ApplyResult remember(CommandKey key, ApplyResult result) {
        return m_results.emplace(key, std::move(result)).first->second;
    }
    std::map<CommandKey, ApplyResult> m_results;
};
} // namespace paymentimport
#endif // BITCOIN_QML_PAYMENTIMPORTTARGET_H
