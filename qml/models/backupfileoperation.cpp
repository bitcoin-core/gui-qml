// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/backupfileoperation.h>
#include <qml/executor.h>

#include <QPointer>

#include <atomic>
#include <exception>
#include <utility>

namespace backup {
struct OperationState {
    QString raw;
    Services services;
    Snapshot current;
    enum class WriteState { Open, Writing, Closed };
    std::atomic<WriteState> write_state{WriteState::Open};
    std::atomic_bool started{false};
    std::atomic_bool accepted{false};
    std::atomic_bool close_if_confirmation_requested{false};
    std::atomic_bool prompt_close_submitted{false};
    std::function<void(Snapshot)> publish;

    Decision advance(Event event, const Proposal& proposal = {}, WriteResult result = {})
    {
        auto decision = Advance(current, event, proposal, result);
        if (!decision.accepted) return decision;
        current = decision.snapshot;
        // GUI transport cannot own the outcome or interrupt an accepted write.
        try { publish(current); } catch (...) { }
        if (!Pending(current.phase) && services.outcome) services.outcome(current);
        return decision;
    }
    void consume(Event event, const Services::WriteFile& write)
    {
        try {
            if (current.phase != Phase::Writing && services.available && !services.available()) {
                auto expected = WriteState::Open;
                write_state.compare_exchange_strong(expected, WriteState::Closed);
            }
            if (write_state.load() == WriteState::Closed && Pending(current.phase)) {
                advance(Event::Close);
                return;
            }
            auto decision = advance(event);
            if (!decision.accepted) return;
            if (decision.effect == Effect::Inspect) {
                auto proposal = services.inspect(RawUtf8(), services.wallet_name());
                if (write_state.load() == WriteState::Closed || (services.available && !services.available())) {
                    write_state.store(WriteState::Closed);
                    advance(Event::Close);
                    return;
                }
                advance(Event::Inspected, proposal);
                if (current.phase == Phase::AwaitingConfirmation && close_if_confirmation_requested.load()) {
                    advance(Event::Close);
                    return;
                }
            }
            if (current.phase == Phase::Ready) {
                if (services.available && !services.available()) {
                    write_state.store(WriteState::Closed);
                    advance(Event::Close);
                    return;
                }
                auto expected = WriteState::Open;
                if (!write_state.compare_exchange_strong(expected, WriteState::Writing)) { advance(Event::Close); return; }
                decision = advance(Event::StartWrite);
                if (decision.effect == Effect::Write) {
                    const auto& writer = write ? write : services.write;
                    const auto result = writer(current.target, current.destination_approved);
                    advance(Event::Written, {}, result);
                }
            }
        } catch (...) {
            advance(Event::Fault, {}, {Error::Unknown});
        }
    }
    std::string RawUtf8() const
    {
        // Reject before allocating an unbounded encoded command.
        if (raw.size() > 32'768) return {};
        const auto bytes = raw.toUtf8();
        return {bytes.constData(), static_cast<size_t>(bytes.size())};
    }
};

namespace {
void RequestPromptClose(const std::shared_ptr<OperationState>& state)
{
    state->close_if_confirmation_requested.store(true);
    // A wallet export posts cleanup on the same serial queue as its file
    // work. Its open action keeps the queue available until it has an outcome.
    if (!state->accepted.load() || !state->services.submit ||
        state->prompt_close_submitted.exchange(true)) return;
    const auto close_prompt = [state] {
        if (state->current.phase == Phase::AwaitingConfirmation) state->advance(Event::Close);
    };
    try {
        const auto submitted = state->services.submit([close_prompt](const Services::WriteFile&) { close_prompt(); });
        if (submitted) return;
    } catch (...) { }
    state->prompt_close_submitted.store(false);
}
} // namespace
} // namespace backup

backup::Operation::Operation(QString raw, Services services, Publish publish)
    : m_state{std::make_shared<OperationState>()}
{
    if (!services.submit && services.utility && services.write) {
        services.submit = [utility = services.utility](Services::Work work) {
            const bool accepted = utility->post([work = std::move(work)] { work({}); });
            return execution::SubmitResult{{}, accepted ? execution::Rejection::None : execution::Rejection::Transport};
        };
    }
    m_state->raw = std::move(raw);
    m_state->services = std::move(services);
    m_state->publish = std::move(publish);
}

bool backup::Operation::start()
{
    auto state = m_state;
    if (!state) return false;
    bool expected{false};
    if (!state->started.compare_exchange_strong(expected, true)) return false;
    const auto& services = state->services;
    if (!services.post || !services.wallet_name || !services.inspect || !services.submit) {
        failBeforeStart(Error::Transport);
        return false;
    }
    return submit(Event::Start);
}

bool backup::Operation::submit(Event event)
{
    const auto state = m_state;
    if (!state || !state->services.submit) return false;
    const auto work = [state, event](const Services::WriteFile& write) { state->consume(event, write); };
    const auto write_state = state->services.submit(work);
    if (event == Event::Start) {
        state->accepted.store(bool(write_state));
        if (!write_state) failBeforeStart(Error::Transport);
        else if (state->close_if_confirmation_requested.load()) RequestPromptClose(state);
    }
    return bool(write_state);
}

bool backup::Operation::approve()
{
    const auto state = m_state;
    return state && state->started.load() && !state->close_if_confirmation_requested.load()
        && state->write_state.load() != OperationState::WriteState::Closed
        && submit(Event::Approve);
}

bool backup::Operation::refuse()
{
    const auto state = m_state;
    return state && state->started.load() && !state->close_if_confirmation_requested.load()
        && state->write_state.load() != OperationState::WriteState::Closed
        && submit(Event::Refuse);
}

void backup::Operation::dispose()
{
    const auto state = m_state;
    if (!state || !state->accepted.load()) return;
    auto expected = OperationState::WriteState::Open;
    if (!state->write_state.compare_exchange_strong(expected, OperationState::WriteState::Closed)) return;
    submit(Event::Close);
}

bool backup::Operation::closedBeforeWrite() const
{
    const auto state = m_state;
    return state && state->write_state.load() == OperationState::WriteState::Closed;
}

void backup::Operation::closeIfAwaitingConfirmation()
{
    const auto state = m_state;
    if (!state || !state->services.submit) return;
    RequestPromptClose(state);
}

void backup::Operation::failBeforeStart(Error error)
{
    const auto state = m_state;
    if (!state) return;
    auto decision = Advance(state->current, Event::Fault, {}, {error});
    if (!decision.accepted) return;
    state->current = decision.snapshot;
    try { state->publish(state->current); } catch (...) { }
    state->write_state.store(OperationState::WriteState::Closed);
    if (state->services.abandon) {
        try { state->services.abandon(); } catch (...) { }
    }
}

void backup::Operation::abandonBeforeStart()
{
    const auto state = m_state;
    if (!state) return;
    bool expected{false};
    if (!state->started.compare_exchange_strong(expected, true)) return;
    state->write_state.store(OperationState::WriteState::Closed);
    if (state->services.abandon) {
        try { state->services.abandon(); } catch (...) { }
    }
}

BackupFileOperation::BackupFileOperation(QString raw, backup::Services services, QObject* parent)
    : FileSaveOperation(parent)
{
    static_assert(static_cast<int>(Phase::Closed) == static_cast<int>(backup::Phase::Closed));
    const QPointer<BackupFileOperation> observer{this};
    const auto post = services.post;
    m_backend = std::make_shared<backup::Operation>(std::move(raw), std::move(services), [post, observer](backup::Snapshot snapshot) {
        if (post) post([observer, snapshot = std::move(snapshot)]() mutable {
            if (observer) observer->apply(std::move(snapshot));
        });
    });
}

BackupFileOperation::~BackupFileOperation()
{
    if (m_close_on_destroy) dispose();
}

bool BackupFileOperation::start()
{
    if (m_started) return false;
    m_started = true;
    const QPointer<BackupFileOperation> observer{this};
    const auto backend = m_backend;
    if (!backend->start()) {
        if (!observer) return false;
        m_snapshot.phase = backup::Phase::Failed;
        m_snapshot.error = backup::Error::Transport;
        ++m_snapshot.sequence;
        Q_EMIT changed();
        return false;
    }
    return true;
}

bool BackupFileOperation::confirm()
{
    const auto backend = m_backend;
    return backend && backend->approve();
}

bool BackupFileOperation::cancel()
{
    const auto backend = m_backend;
    return backend && backend->refuse();
}

void BackupFileOperation::dispose()
{
    if (!backup::Pending(m_snapshot.phase)) return;
    // Logical cleanup is visible to an already queued worker task. The
    // handle remains valid if this QObject UI is destroyed.
    if (m_backend) m_backend->dispose();
}

bool BackupFileOperation::closeBeforeWrite()
{
    const auto backend = m_backend;
    if (!backend || !m_started) return false;
    backend->dispose();
    return backend->closedBeforeWrite();
}

void BackupFileOperation::apply(backup::Snapshot snapshot)
{
    if (snapshot.sequence <= m_snapshot.sequence) return;
    m_snapshot = std::move(snapshot);
    Q_EMIT changed();
}

QString BackupFileOperation::finalPath() const
{
    const auto& path = m_snapshot.target.path;
    return QString::fromUtf8(path.data(), static_cast<qsizetype>(path.size()));
}

QString BackupFileOperation::error() const
{
    switch (m_snapshot.error) {
    case backup::Error::None: return {};
    case backup::Error::InvalidPath: return tr("Choose a valid local backup destination.");
    case backup::Error::Inspection: return tr("The backup destination could not be inspected.");
    case backup::Error::UnsupportedTarget: return tr("Choose a regular file as the backup destination.");
    case backup::Error::WalletFile: return tr("Choose a file that is not a wallet.");
    case backup::Error::Staging: return tr("A backup could not be created in that directory.");
    case backup::Error::CoreBackup: return tr("The wallet could not be backed up.");
    case backup::Error::Changed: return tr("The destination changed. Choose the backup location again.");
    case backup::Error::Install: return tr("The backup could not be installed. Check the destination before retrying.");
    case backup::Error::Unknown: return tr("The backup may not have been saved. Check the backup file before trying again.");
    case backup::Error::Transport: return tr("The backup could not start. Try again.");
    }
    return tr("The backup may not have been saved. Check the backup file before trying again.");
}
