// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/networkcommand.h>
#include <qml/executor.h>
#include <qml/retainedsnapshot.h>

#include <algorithm>
#include <atomic>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace networkcommand {
void Command::setAvailable(bool available, uint64_t revision)
{
    if (m_closed || revision <= m_availability) return;
    m_availability = revision;
    m_available = available;
    m_observed.reset();
    if (!available && m_queued) {
        m_queued.reset(); m_outcome = Outcome::Rejected; m_error = Error::Unavailable;
    }
}
bool Command::observe(Status observed_status)
{
    if (!m_available || (m_observed && observed_status.generation <= m_observed->generation)) return false;
    m_observed = observed_status;
    if (!m_running && m_outcome == Outcome::Succeeded && m_effect.id == m_request_id
        && observed_status.generation > m_effect.after) m_outcome = Outcome::Superseded;
    if (m_outcome == Outcome::Idle && m_error == Error::Unavailable) m_error = Error::None;
    return true;
}
void Command::queryUnavailable()
{
    if (!m_closed && m_error == Error::None) m_error = Error::Unavailable;
}
std::optional<Request> Command::start(Request intent)
{
    // Even an apparent no-op needs a current Native boundary/status check. A
    // delayed external notification must not turn old cache into success.
    intent.read_only = m_observed->active == intent.active;
    m_running = intent;
    m_outcome = Outcome::Pending;
    return intent;
}
std::optional<Request> Command::request(Request intent)
{
    if (!intent.id || intent.id <= m_request_id) return {};
    m_request_id = intent.id;
    m_error = Error::None;
    if (m_closed) { m_outcome = Outcome::Closed; m_error = Error::Closed; return {}; }
    if (!m_available || !m_observed || intent.availability != m_availability) {
        m_outcome = Outcome::Rejected; m_error = Error::Unavailable; return {};
    }
    if (m_running) { m_queued = intent; m_outcome = Outcome::Pending; return {}; }
    if (intent.base != m_observed->generation) { m_outcome = Outcome::Superseded; return {}; }
    return start(intent);
}
std::optional<Request> Command::finish(Effect effect)
{
    if (!m_running || effect.id != m_running->id) return {};
    const auto running = *m_running;
    m_running.reset();
    m_effect = effect;
    if (effect.observed_status) {
        const bool fresh_read = effect.status == EffectStatus::Applied && effect.own_cutoff
            && effect.current == effect.after && effect.observed_status->generation == effect.after;
        if ((!m_observed || effect.observed_status->generation > m_observed->generation)
            || (fresh_read && effect.observed_status->generation == m_observed->generation)) {
            m_observed = effect.observed_status;
        } else if (!m_closed) observe(*effect.observed_status);
    }
    if (m_closed) { m_queued.reset(); m_outcome = Outcome::Closed; m_error = Error::Closed; return {}; }
    if (effect.status == EffectStatus::Uncertain) {
        const bool owns_latest = m_queued.has_value() || running.id == m_request_id;
        m_queued.reset();
        if (owns_latest) { m_outcome = Outcome::Uncertain; m_error = Error::Unknown; }
        return {};
    }
    if (m_queued) {
        auto next = *m_queued;
        m_queued.reset();
        if (!m_available || !m_observed || next.availability != m_availability) {
            m_outcome = Outcome::Rejected; m_error = Error::Unavailable; return {};
        }
        const bool only_own_advance = effect.status == EffectStatus::Applied && effect.own_cutoff
            && effect.current == effect.after && m_observed->generation == effect.after && next.base == effect.before;
        if (m_observed->generation > next.base && !only_own_advance) { m_outcome = Outcome::Superseded; return {}; }
        next.base = m_observed->generation;
        m_error = Error::None;
        return start(next);
    }
    if (running.id != m_request_id) return {}; // Retain a newer rejection.
    if (effect.status == EffectStatus::NotStarted) { m_outcome = Outcome::Rejected; m_error = Error::Rejected; }
    else if (effect.status == EffectStatus::Superseded || !m_observed
             || effect.current != effect.after || m_observed->generation != effect.after) m_outcome = Outcome::Superseded;
    else if (effect.succeeded) { m_outcome = Outcome::Succeeded; m_error = Error::None; }
    else { m_outcome = Outcome::Rejected; m_error = Error::Mismatch; }
    return {};
}
void Command::close()
{
    m_closed = true; m_available = false; m_queued.reset();
    m_outcome = Outcome::Closed; m_error = Error::Closed;
}
Snapshot Command::snapshot() const
{
    Snapshot result;
    result.active = m_observed && m_observed->active;
    result.known = m_observed.has_value();
    result.generation = m_observed ? m_observed->generation : 0;
    result.ready = m_available && result.known && !m_closed;
    result.pending = m_running.has_value();
    result.closed = m_closed;
    result.request_id = m_request_id;
    result.availability = m_availability;
    result.outcome = m_outcome; result.error = m_error; result.effect = m_effect;
    return result;
}

struct Service::PendingUpdate {
    mutable std::mutex mutex;
    Snapshot value;
};

struct Service::State {
    struct Completion { std::function<void()> done; ~Completion() { if (done) done(); } };
    Completion completion;
    struct Availability { bool available; uint64_t revision; };
    struct Demand {
        std::optional<Request> effect;
        bool read{false};
    };
    const Queues queues;
    const Callbacks callbacks;
    const std::shared_ptr<PendingUpdate> pending_update;
    const std::function<void()> changed;
    std::weak_ptr<State> owner;
    std::atomic_bool stopping{false}, available{false};
    std::atomic<uint64_t> availability{0};
    std::mutex inbox_mutex;
    std::optional<Request> next;
    std::optional<Status> observed_status;
    std::optional<Availability> availability_input;
    bool scheduled{false};
    std::recursive_mutex state_mutex;
    Command command;
    uint64_t acknowledged{0};
    bool reading{false}, read_again{false};

    State(Callbacks callbacks, std::shared_ptr<PendingUpdate> pending_update,
          std::function<void()> changed, std::function<void()> drained, Queues queues)
        : completion{std::move(drained)}, queues(std::move(queues)), callbacks(std::move(callbacks)),
          pending_update(std::move(pending_update)), changed(std::move(changed)) {}

    void publish()
    {
        auto value = command.snapshot(); value.acknowledged = acknowledged;
        {
            std::lock_guard lock{pending_update->mutex};
            pending_update->value = value;
        }
        try { if (changed) changed(); } catch (...) {} // The actual result remains owned.
    }
    bool wake()
    {
        { std::lock_guard lock{inbox_mutex}; if (scheduled) return true; scheduled = true; }
        const auto self = owner.lock();
        const auto turn = [self] { self->consume(); };
        const bool posted = queues.utility->post(turn);
        if (posted) return true;
        std::lock_guard lock{inbox_mutex}; scheduled = false;
        return false;
    }
    Demand takeInputs()
    {
        Demand demand;
        std::optional<Request> input;
        std::optional<Status> observed;
        std::optional<Availability> status;
        {
            std::lock_guard lock{inbox_mutex};
            input = std::exchange(next, {}); observed = std::exchange(observed_status, {});
            status = std::exchange(availability_input, {}); scheduled = false;
        }
        if (stopping) {
            command.close();
            if (input) acknowledged = std::max(acknowledged, input->id);
            return demand;
        }
        if (status) command.setAvailable(status->available, status->revision);
        if (observed) command.observe(*observed);
        if (input) {
            acknowledged = std::max(acknowledged, input->id);
            demand.effect = command.request(*input);
        }
        demand.read = status && status->available && !command.snapshot().known;
        return demand;
    }
    void consume()
    {
        std::lock_guard lock{state_mutex};
        advance(takeInputs());
    }
    void advance(Demand demand)
    {
        if (stopping) command.close();
        while (demand.effect) {
            std::optional<Effect> rejected;
            if (stopping) {
                command.close();
                Effect not_started; not_started.id = demand.effect->id; not_started.status = EffectStatus::NotStarted;
                rejected = not_started;
            } else {
                rejected = dispatch(*demand.effect);
            }
            if (!rejected) break;
            demand.effect = command.finish(*rejected);
        }
        if (demand.read) read();
        if (stopping) command.close();
        publish();
    }
    template <typename Work, typename Done, typename Failed>
    bool submitNative(Work work, Done done, Failed failed)
    {
        auto task = execution::MakeTask(std::move(work), std::move(done), std::move(failed));
        return queues.core->post([utility = queues.utility, task = std::move(task)] {
            task->execute();
            const auto deliver = [task] { task->deliver(); };
            if (!utility->post(deliver)) deliver();
        });
    }

    std::optional<Effect> dispatch(Request intent)
    {
        const auto self = owner.lock();
        const auto work = [self, intent] {
            Effect result; result.id = intent.id;
            try {
                if (self->stopping || !self->available || self->availability != intent.availability) return result;
                result.before = self->callbacks.generation();
                if (result.before != intent.base) {
                    result.status = EffectStatus::Superseded;
                    result.observed_status = self->callbacks.observe();
                    result.after = result.current = self->callbacks.generation();
                    return result;
                }
                // This boundary is not an atomic Core/RPC compare-and-set. A
                // concurrent RPC may still run between this check and set.
                if (self->stopping || !self->available || self->availability != intent.availability) return result;
                if (intent.read_only) {
                    result.observed_status = self->callbacks.observe();
                    result.after = result.observed_status->generation;
                    result.current = self->callbacks.generation();
                    if (result.after != result.before || result.current != result.before) {
                        result.status = EffectStatus::Superseded;
                        return result;
                    }
                    if (result.observed_status->active == intent.active) {
                        result.succeeded = true;
                        result.own_cutoff = true;
                        result.status = EffectStatus::Applied;
                        return result;
                    }
                }
                if (self->stopping || !self->available || self->availability != intent.availability) return result;
                result.attempted = true;
                self->callbacks.set_active(intent.active);
                result.after = self->callbacks.generation();
                result.observed_status = self->callbacks.observe();
                result.current = self->callbacks.generation();
                result.succeeded = result.observed_status->active == intent.active;
                result.own_cutoff = result.observed_status->generation == result.after
                    && (result.after == result.before || (result.before != std::numeric_limits<uint64_t>::max()
                        && result.after == result.before + 1 && result.succeeded));
                result.status = EffectStatus::Applied;
            } catch (...) { result.status = result.attempted ? EffectStatus::Uncertain : EffectStatus::NotStarted; }
            return result;
        };
        const auto done = [self](Effect result) {
            std::lock_guard lock{self->state_mutex};
            // Recheck latest incoming before accounting, without starting
            // effects from inside the outcome state machine.
            auto demand = self->takeInputs();
            const auto next_effect = self->command.finish(result);
            if (next_effect) demand.effect = next_effect;
            if (result.status == EffectStatus::Uncertain && !self->stopping) demand.read = true;
            self->advance(std::move(demand));
        };
        const auto failed = [done, id=intent.id](std::exception_ptr error) {
            Effect result; result.id = id; result.status = EffectStatus::Uncertain; result.attempted = true;
            try { if (error) std::rethrow_exception(error); }
            catch (const execution::NotStarted&) { result.status = EffectStatus::NotStarted; result.attempted = false; }
            catch (...) {}
            done(result);
        };
        if (submitNative(work, done, failed)) return {};
        Effect rejected; rejected.id = intent.id; rejected.status = EffectStatus::NotStarted;
        return rejected;
    }
    void read()
    {
        if (stopping || !available) return;
        if (reading) { read_again = true; return; }
        reading = true;
        const auto revision = availability.load();
        const auto self = owner.lock();
        struct Read { std::optional<Status> value; };
        const auto finish = [self, revision](Read result) {
            std::lock_guard lock{self->state_mutex};
            self->reading = false;
            if (!self->stopping && self->availability == revision && result.value) self->command.observe(*result.value);
            else if (!self->stopping && self->availability == revision) self->command.queryUnavailable();
            const bool again = std::exchange(self->read_again, false);
            self->publish();
            if (again && !self->stopping) self->read();
        };
        if (!submitNative([self, revision] {
            Read result;
            if (self->stopping || !self->available || self->availability != revision) return result;
            try { result.value = self->callbacks.observe(); } catch (...) {}
            return result;
        }, finish, [finish](std::exception_ptr) { finish({}); })) {
            // A read that never started has no outcome callback to follow.
            // Account its failure here; only an accepted asynchronous read's
            // completion may dispatch the one coalesced follow-up.
            reading = false;
            if (!stopping && availability == revision) command.queryUnavailable();
            publish();
        }
    }
};

Service::Service(Queues queues, Callbacks callbacks, std::function<void()> changed, std::function<void()> drained)
    : m_update(std::make_shared<PendingUpdate>())
{
    if (!queues.core || !queues.utility || !queues.dispose)
        throw std::invalid_argument{"Missing network command queue"};
    if (!callbacks.observe || !callbacks.set_active || !callbacks.generation)
        throw std::invalid_argument{"Missing network command port"};
    const auto dispose = queues.dispose;
    m_owner = execution::RetainSnapshot<State>(dispose, [&] {
        return std::make_unique<State>(std::move(callbacks), m_update,
            std::move(changed), std::move(drained), std::move(queues));
    });
    m_state = m_owner;
    m_owner->owner = m_owner;
}
Service::~Service() { close(); }
bool Service::request(Request intent)
{
    const auto state = m_state.lock();
    if (!state || state->stopping) return false;
    {
        std::lock_guard lock{state->inbox_mutex};
        if (!state->next || intent.id > state->next->id) state->next = intent;
    }
    if (state->wake()) return true;
    std::lock_guard lock{state->inbox_mutex};
    if (state->next && state->next->id == intent.id) state->next.reset();
    return false;
}
bool Service::observe(Status observed_status)
{
    const auto state = m_state.lock(); if (!state || state->stopping) return false;
    { std::lock_guard lock{state->inbox_mutex};
      if (!state->observed_status || observed_status.generation > state->observed_status->generation) state->observed_status = observed_status; }
    return state->wake();
}
bool Service::setAvailable(bool available, uint64_t revision)
{
    const auto state = m_state.lock(); if (!state || state->stopping) return false;
    if (revision <= state->availability.load()) return false;
    state->available = available; state->availability = revision;
    { std::lock_guard lock{state->inbox_mutex}; state->availability_input = State::Availability{available, revision}; }
    return state->wake();
}
Snapshot Service::snapshot() const
{
    std::lock_guard lock{m_update->mutex};
    return m_update->value;
}
void Service::dispose()
{
    // Accepted tasks keep their owner and outcome when the observer goes away.
    m_state.reset();
    m_owner.reset();
}
void Service::close()
{
    if (const auto state = m_state.lock()) {
        state->stopping = true;
        state->wake();
    }
    m_state.reset(); m_owner.reset();
}
} // namespace networkcommand
