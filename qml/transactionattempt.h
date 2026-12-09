// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_TRANSACTIONATTEMPT_H
#define BITCOIN_QML_TRANSACTIONATTEMPT_H

#include <qml/walletopeningstate.h>
#include <qml/walletreview.h>
#include <qml/senddraft.h>
#include <qml/execution.h>

#include <cstdint>
#include <functional>
#include <memory>

namespace execution { class SerialQueue; }
namespace walletprepare { enum class Error; }

namespace transactionattempt {

using SessionId = walletopening::Opening;
using ReviewId = std::uint64_t;

enum class Phase {
    Idle,
    Preparing,
    NeedsUnlock,
    Reviewing,
    NeedsRevalidation,
    Submitting,
    Settled,
    Failed,
    Closed,
    Uncertain,
};

enum class Kind { Payment, Replacement };

struct AttemptId {
    std::uint64_t id{0};
    std::uint64_t intent_revision{0};
    SessionId session{};
    ReviewId prior_review{0};
    friend bool operator==(const AttemptId&, const AttemptId&) = default;
};

struct CurrentState {
    SessionId session{};
    ReviewId review{0};
    bool session_open{false};
};

enum class Transition { Accepted, Stale, Ignored };

// Immutable value returned by the serialized attempt owner for GUI
// snapshot. The owner mutates its Preparation only on its worker queue.
struct Snapshot {
    Kind kind{Kind::Payment};
    std::uint64_t sequence{0};
    std::uint64_t id{0};
    std::uint64_t intent_revision{0};
    AttemptId attempt_id{};
    Phase phase{Phase::Idle};
    std::shared_ptr<const walletreview::Snapshot> candidate;
    ReviewId candidate_review{0};
    ReviewId current_review{0};
    bool candidate_current{false};
    QString original_txid;
};

enum class StartError {
    None,
    Closed,
    InvalidDraft,
    SelectionNeedsRefresh,
    ManualSelectionEmpty,
    CustomFeeInvalid,
    StaleIntent,
};

struct StartInput {
    std::uint64_t id{0};
    std::uint64_t intent_revision{0};
    CurrentState current_state{};
    std::shared_ptr<const senddraft::Snapshot> draft;
    bool draft_current{false};
    bool selection_needs_refresh{false};
    bool manual_selection{false};
    bool has_selected_coins{false};
    bool custom_fee_enabled{false};
    bool custom_fee_rate_valid{false};
    Kind kind{Kind::Payment};
};

struct ReplacementStart {
    std::uint64_t id{0};
    std::uint64_t intent_revision{0};
    CurrentState current_state{};
    QString original_txid;
};

struct Result {
    Transition transition{Transition::Ignored};
    Snapshot snapshot{};
    StartError start_error{StartError::None};
};

// Owns the deterministic Prepare -> Review -> NeedsRevalidation state and the
// immutable candidate value. Callers acquire wallet/session details and perform
// effects outside this state machine, then pass those details back with the result.
class Preparation
{
public:
    AttemptId begin(SessionId session, ReviewId current_review, std::uint64_t requested_id = 0);
    void draftChanged();
    void draftChanged(std::uint64_t revision);
    void reviewReplaced(ReviewId current_review);
    Transition assess(const AttemptId& attempt_id, CurrentState current_state);
    Transition install(const AttemptId& attempt_id, CurrentState current_state,
                       std::shared_ptr<const walletreview::Snapshot> candidate,
                       ReviewId installed_review);
    Transition fail(const AttemptId& attempt_id, CurrentState current_state, Phase outcome);
    Transition reject(const AttemptId& attempt_id, Phase outcome);
    Transition discard(const AttemptId& attempt_id, Phase outcome);
    Transition advance(const AttemptId& attempt_id, CurrentState current_state, Phase expected, Phase outcome);
    void close();

    Phase phase() const { return m_phase; }
    std::uint64_t id() const { return m_id; }
    std::uint64_t editVersion() const { return m_intent_revision; }
    const AttemptId& attemptId() const { return m_attempt_id; }
    const std::shared_ptr<const walletreview::Snapshot>& candidate() const { return m_candidate; }
    ReviewId candidateReview() const { return m_candidate_review; }
    bool candidateCurrent(ReviewId review) const;

private:
    Transition assessPending(const AttemptId& attempt_id, CurrentState current_state);

    Phase m_phase{Phase::Idle};
    std::uint64_t m_id{0};
    std::uint64_t m_intent_revision{0};
    AttemptId m_attempt_id{};
    std::uint64_t m_candidate_revision{0};
    ReviewId m_candidate_review{0};
    std::shared_ptr<const walletreview::Snapshot> m_candidate;
};

/** Serializes preparation-state decisions on the opening's Utility queue.
 * This value owner has no QObject, GUI callback, wallet handle, or Core effect.
 * Callers pass captured details and receive immutable snapshot snapshots.
 */
class Store final
{
public:
    using Completion = std::function<void(Result)>;

    explicit Store(std::shared_ptr<execution::SerialQueue> utility);
    execution::SubmitResult begin(StartInput input, Completion done);
    execution::SubmitResult beginReplacement(ReplacementStart input, Completion done);
    execution::SubmitResult draftChanged(std::uint64_t revision, Completion done);
    execution::SubmitResult reviewReplaced(ReviewId current_review, Completion done);
    execution::SubmitResult assess(AttemptId attempt_id, CurrentState current_state, Completion done);
    execution::SubmitResult install(AttemptId attempt_id, CurrentState current_state,
                                 std::shared_ptr<const walletreview::Snapshot> candidate,
                                 ReviewId installed_review, Completion done);
    execution::SubmitResult resolve(AttemptId attempt_id, CurrentState current_state, walletprepare::Error outcome,
                                 std::shared_ptr<const walletreview::Snapshot> candidate,
                                 ReviewId installed_review, Completion done);
    execution::SubmitResult fail(AttemptId attempt_id, CurrentState current_state, Phase outcome, Completion done);
    execution::SubmitResult reject(AttemptId attempt_id, Phase outcome, Completion done);
    execution::SubmitResult discard(AttemptId attempt_id, Phase outcome, Completion done);
    execution::SubmitResult advance(AttemptId attempt_id, CurrentState current_state, Phase expected, Phase outcome, Completion done);
    execution::SubmitResult close(Completion done = {});

private:
    struct State {
        Preparation preparation;
        CurrentState current_state;
        Kind kind{Kind::Payment};
        QString original_txid;
        std::uint64_t sequence{0};
    };
    using Mutation = std::function<Result(State&)>;
    static Snapshot project(State& state);
    execution::SubmitResult submit(Mutation mutation, Completion done) const;

    const std::shared_ptr<execution::SerialQueue> m_utility;
    const std::shared_ptr<State> m_state{std::make_shared<State>()};
};

} // namespace transactionattempt

#endif // BITCOIN_QML_TRANSACTIONATTEMPT_H
