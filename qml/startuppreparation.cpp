// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/startuppreparation.h>
#include <qml/executor.h>

#include <atomic>
#include <cassert>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace startup::preparation {
namespace {
execution::SubmitResult Rejected(execution::Rejection reason) { return {{}, reason}; }
bool Cancelled(const std::exception_ptr& error) { return execution::NotStartedCause(error) == execution::NotStarted::Cause::Cancelled; }
QString Error(std::exception_ptr error, const QString& fallback)
{
    try { if (error) std::rethrow_exception(error); }
    catch (const std::exception& exception) {
        const char* message = exception.what();
        if (!message) return fallback;
        qsizetype length{0};
        while (length < 16384 && message[length] != '\0') ++length;
        return QString::fromUtf8(message, length);
    }
    catch (...) {}
    return fallback;
}
}
struct Service::UpdateRecord {
    mutable std::mutex mutex;
    std::shared_ptr<const Result> result;
    std::atomic<Phase> phase{Phase::Idle};
};
struct Service::State {
    struct Queues : std::enable_shared_from_this<Queues> {
        explicit Queues(execution::Executor& executor)
            : core(executor.makeQueue(execution::Queue::Core)),
              utility(std::make_shared<execution::SerialQueue>(executor.makeQueue(execution::Queue::Utility))) {}

        ~Queues()
        {
            core.close();
            core.whenDrained([utility = utility] { utility->close(); });
        }

        bool post(Done command)
        {
            return utility->post(serialize(std::move(command)));
        }

        void deliver(Done command)
        {
            const auto delivery = serialize(std::move(command));
            if (!utility->post(delivery)) delivery();
        }

        template <typename T>
        std::shared_ptr<T> retain(std::unique_ptr<T> value)
        {
            return {value.release(), [queues = shared_from_this()](T* value) mutable {
                auto owner = std::exchange(queues, {});
                owner->deliver([value] { delete value; });
            }};
        }

        execution::SerialQueue core;
        const std::shared_ptr<execution::SerialQueue> utility;

    private:
        Done serialize(Done command)
        {
            return [self = shared_from_this(), command = std::move(command)] {
                std::lock_guard lock{self->mutex};
                command();
            };
        }

        std::recursive_mutex mutex;
    };
    struct Reply {
        explicit Reply(std::shared_ptr<State> state) : m_state(std::move(state)) {}
        std::shared_ptr<State> take()
        {
            std::lock_guard lock{mutex};
            return std::exchange(m_state, {});
        }

    private:
        std::mutex mutex;
        std::shared_ptr<State> m_state;
    };
    struct Prepared { bool started{false}; std::optional<startup::PreparationOutcome> outcome; };
    const std::shared_ptr<Queues> queues;
    const Callbacks callbacks;
    const std::shared_ptr<UpdateRecord> update_record;
    const std::shared_ptr<Result> first, stopped;
    std::weak_ptr<State> owner;
    std::atomic_bool started{false}, closing{false}, native_entered{false};
    struct Input { Context context; CompleteResult completed; };
    std::mutex input_mutex;
    std::optional<Input> input;
    bool start_pending{false}, start_accepted{false};
    Result value;
    CompleteResult completed;
    bool decided{false}, published{false}, stopping_published{false}, disposing{false}, endpoint_closed{false}, preparing{false};

    State(Callbacks callbacks, std::shared_ptr<UpdateRecord> update_record, std::shared_ptr<Result> first,
          std::shared_ptr<Result> stopped, std::shared_ptr<Queues> queues)
        : queues(std::move(queues)), callbacks(std::move(callbacks)), update_record(std::move(update_record)),
          first(std::move(first)), stopped(std::move(stopped)) {}

    void deliver(Done command) { queues->deliver(std::move(command)); }

    execution::SubmitResult post(Done command)
    {
        return {{}, queues->post(std::move(command)) ? execution::Rejection::None : execution::Rejection::Transport};
    }

    template <typename Work, typename Complete>
    bool submitCore(Work work, Complete complete, std::function<void(std::exception_ptr)> failed)
    {
        auto task = execution::MakeTask(std::move(work), std::move(complete), std::move(failed));
        return queues->core.post([queues = queues, task = std::move(task)]() mutable {
            task->execute();
            queues->deliver([task = std::move(task)] { task->deliver(); });
        });
    }

    void stage(Phase phase) { update_record->phase = phase; }
    bool physicallyClosed()
    {
        try { return endpoint_closed || callbacks.transport_closed(); } catch (...) { return false; }
    }
    void publishTerminal()
    {
        if (!decided) return;
        value.closing = closing;
        value.endpoint_closed = endpoint_closed;
        if (published && (!value.closing || stopping_published || !endpoint_closed)) return;
        const auto slot = published ? stopped : first;
        *slot = value;
        {
            std::lock_guard lock{update_record->mutex};
            update_record->result = slot;
        }
        const bool notify = !published;
        published = true;
        stopping_published = value.closing;
        stage(Phase::Completed);
        if (notify) {
            auto callback = std::exchange(completed, {});
            try { if (callback) callback(slot); } catch (...) {} // The exact result remains queryable.
        }
    }
    void disposed()
    {
        disposing = false;
        if (!physicallyClosed()) { stage(Phase::CloseBlocked); return; }
        endpoint_closed = true;
        if (decided) publishTerminal();
    }
    void dispose()
    {
        if (preparing) return;
        if (physicallyClosed()) {
            endpoint_closed = true;
            if (decided) publishTerminal();
            return;
        }
        if (disposing) return;
        disposing = true;
        stage(Phase::Closing);
        const auto reply = std::make_shared<Reply>(owner.lock());
        try {
            const auto submitted = callbacks.close_transport([reply] {
                if (const auto self = reply->take()) self->deliver([self] { self->disposed(); });
            });
            if (submitted) return;
        } catch (...) {}
        if (!reply->take()) return;
        // The transport can finish stopping between the first check and
        // registering the callback. Its physical cleanup is sufficient.
        if (physicallyClosed()) {
            disposed();
            return;
        }
        disposing = false;
        stage(Phase::CloseBlocked);
    }
    void settle(Status status, QString error = {})
    {
        if (decided) return;
        decided = true;
        value.status = status;
        value.error = error.left(16384);
        if (status == Status::Ready && !closing) publishTerminal();
        else dispose();
    }
    void cancel(QString error)
    {
        if (decided) return;
        value.cancelled = true;
        settle(Status::Failed, std::move(error));
    }
    void failedBeforeNative(std::exception_ptr error, const QString& fallback)
    {
        if (decided) return;
        value.cancelled = closing && !native_entered && Cancelled(error)
            && (!value.saved_profile || (value.saved_profile->completed && !value.saved_profile->uncertain));
        settle(Status::Failed, Error(error, fallback));
    }
    void prepared(Prepared prepared_state)
    {
        preparing = false;
        if (decided) return;
        value.native_started = prepared_state.started;
        value.native = prepared_state.outcome;
        value.cancelled = !prepared_state.started; // Only the closing boundary returns an unstarted result.
        if (prepared_state.outcome == startup::PreparationOutcome::Ready) settle(Status::Ready);
        else settle(Status::Failed, prepared_state.started ? QStringLiteral("Node preparation failed.")
            : QStringLiteral("Startup was closed before node preparation started."));
    }
    void prepare()
    {
        if (closing) { cancel(QStringLiteral("Startup was closed before node preparation started.")); return; }
        preparing = true;
        stage(Phase::Preparing);
        const auto self = owner.lock();
        const auto work = [self, profile = *value.profile] {
            Prepared prepared_state;
            if (self->closing) return prepared_state;
            prepared_state.started = true;
            self->native_entered = true;
            prepared_state.outcome = self->callbacks.prepare_native(profile);
            return prepared_state;
        };
        const auto failed = [self](std::exception_ptr error) {
            self->preparing = false;
            if (self->decided) return;
            self->value.native_started = self->native_entered;
            self->value.cancelled = self->closing && !self->value.native_started && Cancelled(error);
            self->settle(self->value.native_started ? Status::Uncertain : Status::Failed,
                Error(error, QStringLiteral("The node preparation result is not available.")));
        };
        if (!submitCore(work, [self](Prepared result) { self->prepared(std::move(result)); }, failed)) {
            failed(std::make_exception_ptr(execution::NotStarted{execution::NotStarted::Cause::Transport}));
        }
    }
    void transported(transport::StartResult prepared_state)
    {
        if (value.transport || decided) return;
        value.transport = std::move(prepared_state);
        switch (value.transport->status) {
        case transport::StartStatus::Primary: prepare(); break;
        case transport::StartStatus::Forwarded: settle(Status::Forwarded, value.transport->error); break;
        case transport::StartStatus::Rejected: settle(Status::Failed, value.transport->error); break;
        case transport::StartStatus::Unknown: settle(Status::Uncertain, value.transport->error); break;
        }
    }
    void read(Profile profile)
    {
        if (decided) return;
        value.profile = std::move(profile);
        if (value.profile->directory.isEmpty() || value.profile->directory.size() > 32768
            || value.profile->network.isEmpty() || value.profile->network.size() > 64) {
            settle(Status::Failed, QStringLiteral("The resolved startup profile is invalid or too large.")); return;
        }
        if (closing) { cancel(QStringLiteral("Startup was closed before the request was sent.")); return; }
        stage(Phase::StartingTransport);
        const auto reply = std::make_shared<Reply>(owner.lock());
        try {
            const auto submitted = callbacks.start_transport(*value.profile, [reply](transport::StartResult result) {
                if (const auto self = reply->take()) {
                    self->deliver([self, result = std::move(result)]() mutable { self->transported(std::move(result)); });
                }
            });
            if (submitted || !reply->take()) return;
            settle(Status::Failed, QStringLiteral("The request could not be sent to the running app."));
        } catch (...) {
            if (!reply->take()) return;
            settle(Status::Uncertain, Error(std::current_exception(), QStringLiteral("It is not known whether the request reached the running app.")));
        }
    }
    void consumeInput()
    {
        {
            std::lock_guard lock{input_mutex};
            if (input) {
                value.saved_profile = std::move(input->context.saved_profile);
                completed = std::move(input->completed);
                input.reset();
            }
        }
    }
    void begin()
    {
        consumeInput();
        // A later quit cannot hide an earlier partial or uncertain saved write.
        if (value.saved_profile && (!value.saved_profile->completed || value.saved_profile->uncertain)) {
            settle(value.saved_profile->uncertain ? Status::Uncertain : Status::Failed,
                QStringLiteral("Finish the earlier setup step before starting.")); return;
        }
        if (closing) { cancel(QStringLiteral("Startup was closed before profile inspection.")); return; }
        stage(Phase::Reading);
        const auto self = owner.lock();
        const auto failed = [self](std::exception_ptr error) {
            self->failedBeforeNative(error, QStringLiteral("The startup profile could not be read."));
        };
        if (!submitCore([self] {
                if (self->closing) throw execution::NotStarted{execution::NotStarted::Cause::Cancelled};
                return self->callbacks.read_profile();
            },
                [self](Profile profile) { self->read(std::move(profile)); }, failed)) {
            failed(std::make_exception_ptr(execution::NotStarted{execution::NotStarted::Cause::Transport}));
        }
    }
    void stop()
    {
        {
            std::lock_guard lock{input_mutex};
            if (input && (start_pending || start_accepted)) return;
        }
        if (!started) { cancel(QStringLiteral("Startup was closed.")); return; }
        // Keep the primary namespace until an accepted Native write/base call
        // has returned its factual outcome. Earlier phases can stop immediately.
        if (preparing) return;
        dispose();
    }
};

namespace {
void CheckCallbacks(const Callbacks& callbacks)
{
    if (!callbacks.read_profile || !callbacks.start_transport || !callbacks.prepare_native
        || !callbacks.close_transport || !callbacks.transport_closed) throw std::invalid_argument{"Missing startup preparation port"};
}
} // namespace

Service::Service(execution::Executor& executor, Callbacks callbacks)
    : m_update(std::make_shared<UpdateRecord>())
{
    CheckCallbacks(callbacks);
    const auto queues = std::make_shared<State::Queues>(executor);
    auto first = queues->retain(std::make_unique<Result>());
    auto stopped = queues->retain(std::make_unique<Result>());
    m_owner = queues->retain(std::make_unique<State>(std::move(callbacks), m_update,
                                                     std::move(first), std::move(stopped), queues));
    m_owner->owner = m_owner;
}

Service::~Service() = default; // Observer loss does not cancel accepted work or a transferred endpoint.
execution::SubmitResult Service::start(Context context, CompleteResult completed)
{
    const auto state = m_owner;
    if (!state) return Rejected(execution::Rejection::Closed);
    {
        std::lock_guard lock{state->input_mutex};
        if (state->closing) return Rejected(execution::Rejection::Closed);
        if (state->started.exchange(true)) return Rejected(execution::Rejection::Invalid);
        // Rejected scheduling still leaves this input in Native-retained
        // State. Caller-side rejection never destroys its recovery backing.
        state->input.emplace(State::Input{std::move(context), std::move(completed)});
        state->start_pending = true;
    }
    const auto started = state->post([state] { state->begin(); });
    bool close_requested{false};
    {
        std::lock_guard lock{state->input_mutex};
        state->start_pending = false;
        state->start_accepted = bool(started);
        close_requested = state->closing;
    }
    if (close_requested && !postClose(false)) m_update->phase = Phase::CloseBlocked;
    return started;
}
execution::SubmitResult Service::postClose(bool retry)
{
    const auto state = m_owner;
    if (!state) return Rejected(execution::Rejection::Closed);
    return state->post([state, retry] { if (retry) state->dispose(); else state->stop(); });
}
void Service::close()
{
    if (!m_owner) return;
    {
        std::lock_guard lock{m_owner->input_mutex};
        if (m_owner->closing.exchange(true)) return;
        if (m_owner->start_pending) return; // start() posts the deferred close after start.
    }
    if (!postClose(false)) m_update->phase = Phase::CloseBlocked;
}
execution::SubmitResult Service::retryCleanup()
{
    if (!m_owner || phase() != Phase::CloseBlocked) return Rejected(execution::Rejection::Invalid);
    return postClose(true);
}
void Service::whenDrained(Done done)
{
    assert(m_owner && m_owner->queues);
    m_owner->queues->utility->whenDrained(std::move(done));
}
std::shared_ptr<const Result> Service::result() const
{
    std::lock_guard lock{m_update->mutex}; return m_update->result;
}
Phase Service::phase() const { return m_update->phase; }
} // namespace startup::preparation
