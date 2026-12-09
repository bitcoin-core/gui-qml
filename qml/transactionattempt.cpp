// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/transactionattempt.h>
#include <qml/executor.h>
#include <qml/walletprepare.h>

#include <limits>
#include <utility>

namespace transactionattempt {

AttemptId Preparation::begin(SessionId session, ReviewId current_review, std::uint64_t requested_id)
{
    if (m_phase == Phase::Closed || m_id == std::numeric_limits<std::uint64_t>::max()) return {};
    if (requested_id == 0) requested_id = m_id + 1;
    if (requested_id <= m_id) return {};
    m_id = requested_id;
    m_attempt_id = {m_id, m_intent_revision, session, current_review};
    m_phase = Phase::Preparing;
    return m_attempt_id;
}

void Preparation::draftChanged()
{
    if (m_intent_revision == std::numeric_limits<std::uint64_t>::max()) return;
    draftChanged(m_intent_revision + 1);
}

void Preparation::draftChanged(std::uint64_t revision)
{
    if (revision <= m_intent_revision) return;
    m_intent_revision = revision;
    if (m_phase == Phase::Reviewing && m_candidate_revision != m_intent_revision) {
        m_phase = Phase::NeedsRevalidation;
    }
}

void Preparation::reviewReplaced(ReviewId current_review)
{
    if (m_phase == Phase::Reviewing && m_candidate && m_candidate_review != current_review) {
        m_phase = Phase::NeedsRevalidation;
    }
}

Transition Preparation::assessPending(const AttemptId& attempt_id, CurrentState current_state)
{
    if (m_phase != Phase::Preparing || attempt_id.id == 0 || attempt_id != m_attempt_id) return Transition::Ignored;
    if (!current_state.session_open) return Transition::Ignored;
    if (attempt_id.intent_revision != m_intent_revision || attempt_id.session != current_state.session ||
        attempt_id.prior_review != current_state.review) {
        m_phase = Phase::NeedsRevalidation;
        return Transition::Stale;
    }
    return Transition::Accepted;
}

Transition Preparation::assess(const AttemptId& attempt_id, CurrentState current_state)
{
    return assessPending(attempt_id, current_state);
}

Transition Preparation::install(const AttemptId& attempt_id, CurrentState current_state,
                                std::shared_ptr<const walletreview::Snapshot> candidate,
                                ReviewId installed_review)
{
    const auto result = assessPending(attempt_id, current_state);
    if (result != Transition::Accepted) return result;
    if (!candidate) {
        m_phase = Phase::Failed;
        return Transition::Ignored;
    }
    m_candidate = std::move(candidate);
    m_candidate_revision = attempt_id.intent_revision;
    m_candidate_review = installed_review;
    m_phase = Phase::Reviewing;
    return Transition::Accepted;
}

Transition Preparation::fail(const AttemptId& attempt_id, CurrentState current_state, Phase outcome)
{
    const auto result = assessPending(attempt_id, current_state);
    if (result != Transition::Accepted) return result;
    if (outcome != Phase::NeedsUnlock && outcome != Phase::Failed && outcome != Phase::Uncertain) return Transition::Ignored;
    m_phase = outcome;
    return Transition::Accepted;
}

Transition Preparation::reject(const AttemptId& attempt_id, Phase outcome)
{
    if (m_phase != Phase::Preparing || attempt_id.id == 0 || attempt_id != m_attempt_id) return Transition::Ignored;
    if (outcome == Phase::Preparing || outcome == Phase::Reviewing || outcome == Phase::Idle) return Transition::Ignored;
    m_phase = outcome;
    return Transition::Accepted;
}

Transition Preparation::discard(const AttemptId& attempt_id, Phase outcome)
{
    if (m_phase != Phase::Reviewing || attempt_id.id == 0 || attempt_id != m_attempt_id ||
        (outcome != Phase::Failed && outcome != Phase::Uncertain)) return Transition::Ignored;
    m_candidate.reset();
    m_candidate_revision = 0;
    m_candidate_review = 0;
    m_phase = outcome;
    return Transition::Accepted;
}

Transition Preparation::advance(const AttemptId& attempt_id, CurrentState current_state, Phase expected, Phase outcome)
{
    if (attempt_id.id == 0 || attempt_id != m_attempt_id || m_phase != expected
        || current_state.session != attempt_id.session || (expected != Phase::Submitting && !current_state.session_open)
        || current_state.review != m_candidate_review) return Transition::Ignored;
    const bool allowed =
        (expected == Phase::Reviewing && (outcome == Phase::Submitting || outcome == Phase::NeedsRevalidation || outcome == Phase::Failed || outcome == Phase::Uncertain))
        || (expected == Phase::NeedsUnlock && (outcome == Phase::Submitting || outcome == Phase::NeedsRevalidation || outcome == Phase::Failed))
        || (expected == Phase::Submitting && (outcome == Phase::Settled || outcome == Phase::NeedsUnlock || outcome == Phase::NeedsRevalidation || outcome == Phase::Failed || outcome == Phase::Uncertain));
    if (!allowed) return Transition::Ignored;
    m_phase = outcome;
    if (outcome == Phase::NeedsRevalidation || outcome == Phase::Failed) {
        m_candidate.reset();
        m_candidate_revision = 0;
        m_candidate_review = 0;
    }
    return Transition::Accepted;
}

void Preparation::close()
{
    m_candidate.reset();
    m_candidate_revision = 0;
    m_candidate_review = 0;
    m_attempt_id = {};
    m_phase = Phase::Closed;
}

bool Preparation::candidateCurrent(ReviewId review) const
{
    return m_phase != Phase::Closed && m_candidate &&
        m_candidate_revision == m_intent_revision && m_candidate_review == review;
}

Store::Store(std::shared_ptr<execution::SerialQueue> utility)
    : m_utility(std::move(utility))
{
}

Snapshot Store::project(State& state)
{
    Snapshot result;
    result.kind = state.kind;
    result.sequence = state.sequence;
    result.id = state.preparation.id();
    result.intent_revision = state.preparation.editVersion();
    result.attempt_id = state.preparation.attemptId();
    result.phase = state.preparation.phase();
    result.candidate = state.preparation.candidate();
    result.candidate_review = state.preparation.candidateReview();
    result.current_review = state.current_state.review;
    result.candidate_current = state.preparation.candidateCurrent(state.current_state.review);
    result.original_txid = state.original_txid;
    return result;
}

execution::SubmitResult Store::submit(Mutation mutation, Completion done) const
{
    if (!done) done = [](Result) {};
    auto work = [state = m_state, mutation = std::move(mutation)] {
        auto result = mutation(*state);
        ++state->sequence;
        result.snapshot = project(*state);
        return result;
    };
    if (!m_utility) return {{}, execution::Rejection::Closed};
    auto task = execution::MakeTask(std::move(work), std::move(done), {});
    const bool accepted = m_utility->post([task = std::move(task)] {
        task->execute();
        task->deliver();
    });
    return {{}, accepted ? execution::Rejection::None : execution::Rejection::Transport};
}

execution::SubmitResult Store::begin(StartInput input, Completion done)
{
    return submit(
        [input = std::move(input)](State& state) mutable {
            if (input.intent_revision < state.preparation.editVersion()) {
                return Result{Transition::Stale, {}, StartError::StaleIntent};
            }
            if (state.preparation.phase() == Phase::Closed || input.id == 0 || input.id <= state.preparation.id()) {
                return Result{Transition::Ignored, {}, StartError::Closed};
            }
            state.kind = input.kind;
            state.original_txid.clear();
            state.preparation.draftChanged(input.intent_revision);
            state.current_state = input.current_state;
            const auto attempt_id = state.preparation.begin(input.current_state.session, input.current_state.review, input.id);
            if (attempt_id.id == 0) return Result{Transition::Ignored, {}, StartError::Closed};
            StartError error{StartError::None};
            if (!input.current_state.session_open) error = StartError::Closed;
            else if (!input.draft_current || !input.draft || input.draft->state != senddraft::State::Ready ||
                     !input.draft->all_valid || input.draft->pending_count || input.draft->duplicate_destinations ||
                     !input.draft->amount_total_valid) error = StartError::InvalidDraft;
            else if (input.selection_needs_refresh) error = StartError::SelectionNeedsRefresh;
            else if (input.manual_selection && !input.has_selected_coins) error = StartError::ManualSelectionEmpty;
            else if (input.custom_fee_enabled && !input.custom_fee_rate_valid) error = StartError::CustomFeeInvalid;
            if (error != StartError::None) {
                const auto phase = error == StartError::Closed ? Phase::Closed : Phase::Failed;
                state.preparation.reject(attempt_id, phase);
            }
            return Result{Transition::Accepted, {}, error};
        }, std::move(done));
}

execution::SubmitResult Store::beginReplacement(ReplacementStart input, Completion done)
{
    return submit(
        [input = std::move(input)](State& state) mutable {
            if (input.intent_revision < state.preparation.editVersion()) {
                return Result{Transition::Stale, {}, StartError::StaleIntent};
            }
            if (state.preparation.phase() == Phase::Closed || input.id == 0 || input.id <= state.preparation.id()) {
                return Result{Transition::Ignored, {}, StartError::Closed};
            }
            state.kind = Kind::Replacement;
            state.original_txid = input.original_txid;
            state.preparation.draftChanged(input.intent_revision);
            state.current_state = input.current_state;
            const auto attempt_id = state.preparation.begin(input.current_state.session, input.current_state.review, input.id);
            if (attempt_id.id == 0) return Result{Transition::Ignored, {}, StartError::Closed};
            if (!input.current_state.session_open) {
                state.preparation.reject(attempt_id, Phase::Closed);
                return Result{Transition::Accepted, {}, StartError::Closed};
            }
            if (input.original_txid.size() != 64) {
                state.preparation.reject(attempt_id, Phase::Failed);
                return Result{Transition::Accepted, {}, StartError::InvalidDraft};
            }
            return Result{Transition::Accepted};
        }, std::move(done));
}

execution::SubmitResult Store::draftChanged(std::uint64_t revision, Completion done)
{
    return submit(
        [revision](State& state) {
            state.preparation.draftChanged(revision);
            return Result{Transition::Accepted};
        }, std::move(done));
}

execution::SubmitResult Store::reviewReplaced(ReviewId current_review, Completion done)
{
    return submit(
        [current_review](State& state) {
            if (current_review < state.current_state.review) return Result{Transition::Stale};
            state.current_state.review = current_review;
            state.preparation.reviewReplaced(current_review);
            return Result{Transition::Accepted};
        }, std::move(done));
}

execution::SubmitResult Store::assess(AttemptId attempt_id, CurrentState current_state, Completion done)
{
    return submit(
        [attempt_id = std::move(attempt_id), current_state = std::move(current_state)](State& state) mutable {
            if (state.preparation.attemptId() != attempt_id || state.preparation.phase() != Phase::Preparing)
                return Result{Transition::Ignored};
            state.current_state = current_state;
            return Result{state.preparation.assess(attempt_id, current_state)};
        }, std::move(done));
}

execution::SubmitResult Store::install(AttemptId attempt_id, CurrentState current_state,
                                    std::shared_ptr<const walletreview::Snapshot> candidate,
                                    ReviewId installed_review, Completion done)
{
    return submit(
        [attempt_id = std::move(attempt_id), current_state = std::move(current_state), candidate = std::move(candidate), installed_review](State& state) mutable {
            if (state.preparation.attemptId() != attempt_id || state.preparation.phase() != Phase::Preparing)
                return Result{Transition::Ignored};
            state.current_state = current_state;
            const auto transition = state.preparation.install(attempt_id, current_state, std::move(candidate), installed_review);
            if (transition == Transition::Accepted) state.current_state.review = installed_review;
            return Result{transition};
        }, std::move(done));
}

execution::SubmitResult Store::resolve(AttemptId attempt_id, CurrentState current_state, walletprepare::Error outcome,
                                    std::shared_ptr<const walletreview::Snapshot> candidate,
                                    ReviewId installed_review, Completion done)
{
    return submit(
        [attempt_id = std::move(attempt_id), current_state = std::move(current_state), outcome,
         candidate = std::move(candidate), installed_review](State& state) mutable {
            if (state.preparation.attemptId() != attempt_id || state.preparation.phase() != Phase::Preparing)
                return Result{Transition::Ignored};
            state.current_state = current_state;
            if (outcome == walletprepare::Error::None && candidate) {
                const auto transition = state.preparation.install(attempt_id, current_state, std::move(candidate), installed_review);
                if (transition == Transition::Accepted) state.current_state.review = installed_review;
                return Result{transition};
            }
            const auto phase = outcome == walletprepare::Error::NeedsUnlock ? Phase::NeedsUnlock
                : outcome == walletprepare::Error::RelockFailed || outcome == walletprepare::Error::SweepUnknown ? Phase::Uncertain
                : Phase::Failed;
            return Result{state.preparation.fail(attempt_id, current_state, phase)};
        }, std::move(done));
}

execution::SubmitResult Store::fail(AttemptId attempt_id, CurrentState current_state, Phase outcome, Completion done)
{
    return submit(
        [attempt_id = std::move(attempt_id), current_state = std::move(current_state), outcome](State& state) mutable {
            if (state.preparation.attemptId() != attempt_id || state.preparation.phase() != Phase::Preparing)
                return Result{Transition::Ignored};
            state.current_state = current_state;
            return Result{state.preparation.fail(attempt_id, current_state, outcome)};
        }, std::move(done));
}

execution::SubmitResult Store::reject(AttemptId attempt_id, Phase outcome, Completion done)
{
    return submit(
        [attempt_id = std::move(attempt_id), outcome](State& state) mutable {
            return Result{state.preparation.reject(attempt_id, outcome)};
        }, std::move(done));
}

execution::SubmitResult Store::discard(AttemptId attempt_id, Phase outcome, Completion done)
{
    return submit(
        [attempt_id = std::move(attempt_id), outcome](State& state) {
            return Result{state.preparation.discard(attempt_id, outcome)};
        }, std::move(done));
}

execution::SubmitResult Store::advance(AttemptId attempt_id, CurrentState current_state, Phase expected, Phase outcome, Completion done)
{
    return submit(
        [attempt_id = std::move(attempt_id), current_state = std::move(current_state), expected, outcome](State& state) mutable {
            if (state.preparation.attemptId() != attempt_id) return Result{Transition::Ignored};
            state.current_state = current_state;
            return Result{state.preparation.advance(attempt_id, current_state, expected, outcome)};
        }, std::move(done));
}

execution::SubmitResult Store::close(Completion done)
{
    return submit(
        [](State& state) { state.current_state.session_open = false; state.preparation.close(); return Result{Transition::Accepted}; }, std::move(done));
}

} // namespace transactionattempt
