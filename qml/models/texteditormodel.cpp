// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/models/texteditormodel.h>
#include <qml/guithread.h>
#include <QPointer>
#include <QUuid>
#include <limits>
#include <atomic>
#include <mutex>

void TextEditInput::edit(const QString& value)
{
    if (!m_available) { Q_EMIT rejected(); return; }
    if (value.size() > 32768) {
        const QPointer<TextEditInput> guard{this};
        Q_EMIT rejected(); if (guard) Q_EMIT changed(); return;
    }
    if (value == m_text) { Q_EMIT edited(value); return; }
    m_text = value;
    const QPointer<TextEditInput> guard{this};
    Q_EMIT changed();
    if (guard) Q_EMIT edited(value);
}
void TextEditInput::project(const QString& value)
{
    if (m_text == value) return;
    m_text = value; Q_EMIT changed();
}

struct TextEditorModel::Snapshot {
    Editor editor;
    TextEditError error;
    TextEditSaveResult result;
    uint64_t input{0}, seen_request{0};
    bool valid{false};
    uint64_t rejection{0};
    TextEditError rejected_error;
    // Typed while the current value was still loading; not yet in the draft.
    bool pending_input{false};
};
struct TextEditorModel::SharedState {
    std::mutex mutex;
    std::shared_ptr<const Snapshot> latest;
    std::atomic_bool disposed{false}, drained{false}, notice_pending{false};
};
struct TextEditorModel::State : std::enable_shared_from_this<State> {
    State(QString editor_id, QString entity, Callbacks callbacks, std::shared_ptr<SharedState> shared_state, std::function<void()> notify)
        : editor({editor_id.toStdString(), entity.toStdString()}), callbacks(std::move(callbacks)),
          notify(std::move(notify)), shared_state(std::move(shared_state)) {}
    Editor editor;
    const Callbacks callbacks;
    const std::function<void()> notify;
    TextEditError error;
    TextEditSaveResult result;
    uint64_t observation_revision{0}, input{0}, read_id{0}, seen_request{0};
    bool reading{false}, error_from_save{false}, validation_valid{false};
    uint64_t rejection{0};
    TextEditError rejected_error;
    struct PendingSave { QString value; uint64_t input; Writer writer; uint64_t request; };
    std::optional<std::pair<QString, uint64_t>> pending_input;
    // Close was asked while input typed during Loading waited for the value;
    // it is asked again once that input is in the draft, so Close can ask.
    bool close_after_load{false}, read_failed{false};
    std::optional<PendingSave> pending_save;
    const std::shared_ptr<SharedState> shared_state;
    ~State() { shared_state->drained.store(true); try { notify(); } catch (...) {} }

    bool post(std::function<void(State&)> command)
    {
        auto work = [self = shared_from_this(), command = std::move(command)] {
            if (self->shared_state->disposed.load()) self->dispose();
            else command(*self);
        };
        const auto task = execution::MakeTask(std::move(work), [] {}, {});
        return callbacks.postWork([task] {
            task->execute();
            task->deliver();
        });
    }
    bool evaluate() const
    {
        try { return editor.draft()[0].size() <= 32768 && (!callbacks.validate || callbacks.validate(editor.draft()[0])); }
        catch (...) { return false; }
    }
    void publish()
    {
        auto value = std::make_shared<const Snapshot>(Snapshot{editor, error, result, input, seen_request, !reading && validation_valid, rejection, rejected_error, bool(pending_input)});
        { std::lock_guard lock{shared_state->mutex}; shared_state->latest = std::move(value); }
        notify();
    }
    void edit(QString value, uint64_t sequence)
    {
        if (sequence <= input) return;
        if (editor.phase() == persistentedit::Phase::Loading) { pending_input = {std::move(value), sequence}; publish(); return; }
        if (editor.edit(0, std::move(value))) { input = sequence; error = {}; error_from_save = false; validation_valid = evaluate();
            if (!validation_valid) error = {TextEditError::Invalid, tr("The text is too long or is not valid.")}; }
        publish();
    }
    void read()
    {
        if (reading || editor.phase() == persistentedit::Phase::Saving || editor.phase() == persistentedit::Phase::Closed || editor.phase() == persistentedit::Phase::Closing || read_id == UINT64_MAX) return;
        const auto self = shared_from_this();
        reading = true;
        const auto prompt_id = ++read_id;
        const auto done = [self, prompt_id](Read value) {
            if (self->shared_state->disposed.load()) { self->dispose(); return; }
            if (prompt_id != self->read_id) return;
            self->reading = false;
            if (value.error.code == TextEditError::None && value.value.size() <= 32768 && self->observation_revision != UINT64_MAX) {
                if (self->editor.phase() == persistentedit::Phase::Loading || value.value != self->editor.base()[0])
                    self->editor.observe({std::move(value.value)}, ++self->observation_revision);
                self->validation_valid = self->evaluate();
                if (!self->error_from_save && self->editor.phase() != persistentedit::Phase::Uncertain)
                    self->error = self->validation_valid ? TextEditError{} : TextEditError{TextEditError::Invalid, tr("The text is too long or is not valid.")};
                const auto queued = std::exchange(self->pending_input, {});
                if (auto save = std::exchange(self->pending_save, {})) {
                    self->edit(save->value, save->input); self->save(std::move(save->writer), save->request);
                }
                if (queued) self->edit(queued->first, queued->second);
                self->read_failed = false;
                if (std::exchange(self->close_after_load, false)) self->editor.requestClose();
            } else {
                // A second Close closes: there is no value to save the input against.
                self->read_failed = true; self->close_after_load = false;
                if (self->pending_save) self->seen_request = std::max(self->seen_request, self->pending_save->request);
                self->pending_save.reset();
                if (!self->error_from_save) self->error = value.error.code == TextEditError::None
                    ? TextEditError{TextEditError::Invalid, tr("The saved text is too long to edit here.")} : value.error;
            }
            self->publish();
        };
        bool started{false};
        try { started = callbacks.read && bool(callbacks.read(done)); } catch (...) {}
        if (!started && reading) {
            reading = false;
            if (!error_from_save) error = {TextEditError::Refused, tr("The current value could not be read. Try again.")};
            publish();
        }
    }
    void reject(TextEditError value)
    {
        if (rejection != UINT64_MAX) ++rejection;
        rejected_error = std::move(value);
    }
    void setResult(const Editor::Attempt& attempt, persistentedit::Outcome outcome, bool persisted, const QString& value, const TextEditError& failure)
    {
        result.editorId = QString::fromStdString(attempt.identity.editor);
        result.operationId = result.editorId + "/" + QString::number(attempt.attempt_id);
        result.present = true; result.persisted = persisted; result.outcomeKnown = outcome != persistentedit::Outcome::Unknown;
        result.outcome = static_cast<TextEditSaveResult::Outcome>(outcome);
        result.value = persisted ? value : QString{}; result.error = failure;
    }
    void save(Writer writer, uint64_t request)
    {
        if (editor.phase() == persistentedit::Phase::Loading && pending_input) {
            pending_save = PendingSave{pending_input->first, pending_input->second, std::move(writer), request}; return;
        }
        seen_request = std::max(seen_request, request);
        const auto attempt = editor.check();
        if (!attempt) {
            if (editor.conflicts().any()) { error = {TextEditError::Changed, tr("Resolve the changed value before saving.")}; reject(error); }
            else if (editor.busy() || editor.phase() == persistentedit::Phase::Uncertain)
                reject({TextEditError::Refused, tr("The save is still in progress. It will not be repeated.")});
            publish(); return;
        }
        publish(); // Checking is observable while validation runs on Domain.
        const bool checked = evaluate(); validation_valid = checked;
        if (!editor.validated(attempt->attempt_id, checked)) {
            error = {TextEditError::Invalid, tr("The text is too long or is not valid.")};
            setResult(*attempt, persistentedit::Outcome::Rejected, false, {}, error); reject(error); publish(); return;
        }
        const auto accepted = *editor.active();
        // Do not let an status check begun before start masquerade as a
        // post-write current value when its GUI/Domain transfer arrives late.
        if (read_id != UINT64_MAX) ++read_id;
        reading = false;
        publish();
        const auto self = shared_from_this();
        const auto done = [self, accepted](Write value) {
            self->finish(accepted, value, false);
        };
        try {
            if (writer && writer(accepted, done)) return;
            Write rejected; rejected.outcome = persistentedit::Outcome::Rejected;
            rejected.error = {TextEditError::Refused, tr("Saving could not start. Try again.")};
            finish(accepted, rejected, false);
        } catch (...) {
            Write uncertain; uncertain.outcome = persistentedit::Outcome::Unknown;
            uncertain.error = {TextEditError::Unknown, tr("The save may not have finished. It will not be repeated.")};
            finish(accepted, uncertain, false);
        }
    }
    void finish(const Editor::Attempt& attempt, const Write& value, bool recheckState)
    {
        if (shared_state->disposed.load() && editor.phase() != persistentedit::Phase::Closed && editor.phase() != persistentedit::Phase::Closing) dispose();
        Editor::SaveResult save_result{attempt, value.outcome, {}, {value.value}, {}};
        save_result.persisted[0] = value.persisted;
        if (!recheckState && value.current && value.current->error.code == TextEditError::None && observation_revision != UINT64_MAX)
            save_result.observed = Editor::ReadState{{value.current->value}, ++observation_revision, attempt.attempt_id};
        if (!(recheckState ? editor.rechecked(save_result) : editor.finished(save_result))) return;
        validation_valid = evaluate();
        error = value.error; error_from_save = error.code != TextEditError::None;
        setResult(attempt, value.outcome, value.persisted, value.value, value.error);
        read();
        publish();
    }
    void dispose()
    {
        if (pending_save) seen_request = std::max(seen_request, pending_save->request);
        pending_save.reset(); pending_input.reset();
        error = {TextEditError::Closed, tr("This editor is closed.")};
        editor.dispose(); publish();
    }
    void recheck()
    {
        if (editor.phase() != persistentedit::Phase::Uncertain || !editor.active()) return;
        const auto attempt = *editor.active();
        const auto self = shared_from_this();
        bool started{false};
        try { started = callbacks.query && bool(callbacks.query(attempt, [self, attempt](const Write& value) {
            self->finish(attempt, value, true);
        })); } catch (...) {}
        if (!started && editor.phase() == persistentedit::Phase::Uncertain) {
            error = {TextEditError::Unknown, tr("The save may not have finished. It will not be repeated.")}; publish();
        }
    }
};

TextEditorModel::TextEditorModel(QString entity, Callbacks callbacks, QObject* parent)
    : QObject(parent), m_editor_id(QUuid::createUuid().toString(QUuid::WithoutBraces)), m_target_id(std::move(entity))
{
    Q_ASSERT(callbacks.postWork && callbacks.value_cleanup);
    auto post = guithread::ReliablePost(std::move(callbacks.post));
    const QPointer<TextEditorModel> observer{this};
    m_shared = std::make_shared<SharedState>();
    const auto value_cleanup = callbacks.value_cleanup;
    const bool can_post = bool(callbacks.postWork);
    auto make_state =
        [editor_id = m_editor_id, target_id = m_target_id, callbacks = std::move(callbacks), shared_state = m_shared, observer, post = std::move(post)]() mutable {
            return std::make_unique<std::shared_ptr<State>>(std::make_shared<State>(editor_id, target_id, std::move(callbacks), shared_state, [shared_state, observer, post] {
                if (shared_state->notice_pending.exchange(true)) return;
                try { post([shared_state, observer] {
                    shared_state->notice_pending.store(false);
                    if (observer) observer->publish();
                }); } catch (...) { shared_state->notice_pending.store(false); throw; }
            }));
        };
    if (value_cleanup && can_post) m_state_owner = execution::RetainValues<std::shared_ptr<State>>(value_cleanup, std::move(make_state));
    if (m_state_owner) {
        m_state = std::shared_ptr<State>{m_state_owner, m_state_owner->get()};
        m_shared = (*m_state_owner)->shared_state;
    }
    else { m_stopped = true; m_immediate_error = {TextEditError::Refused, tr("The editor could not be opened. Try again.")}; }
    connect(&m_text, &TextEditInput::edited, this, [this](const QString& value) {
        if (m_stopped || m_input_sequence == UINT64_MAX) return;
        m_input_invalid = false;
        const auto sequence = ++m_input_sequence;
        const QPointer<TextEditorModel> guard{this};
        // The first edit flips hasLocalInput; views must stop showing the
        // pre-load fallback before any later publish can re-evaluate them.
        if (sequence == 1) { Q_EMIT changed(); if (!guard) return; }
        submit([value, sequence](State& state) { state.edit(value, sequence); }, QStringLiteral("edit"));
    });
    connect(&m_text, &TextEditInput::rejected, this, [this] {
        m_input_invalid = true;
        m_immediate_error = {available() ? TextEditError::Invalid : TextEditError::Closed,
            available() ? tr("This text is too long.") : tr("This editor is closed.")};
        const auto rejected = m_immediate_error;
        const QPointer<TextEditorModel> guard{this};
        Q_EMIT changed();
        if (guard) Q_EMIT commandRejected(QStringLiteral("edit"), rejected);
    });
    if (m_stopped) m_text.setAvailable(false);
    else refresh();
}
TextEditorModel::~TextEditorModel()
{
    if (!std::exchange(m_stopped, true)) {
        if (m_shared) m_shared->disposed.store(true);
        if (const auto state = m_state.lock()) state->post([](State& owner) { owner.dispose(); });
    }
    m_state_owner.reset();
}

bool TextEditorModel::submit(std::function<void(State&)> command, const QString& name)
{
    const QPointer<TextEditorModel> guard{this};
    bool started{false};
    {
        const auto state = m_state.lock();
        started = available() && state && state->post(std::move(command));
    }
    if (!guard) return false;
    if (started) { m_immediate_error = {}; return true; }
    m_immediate_error = {m_stopped ? TextEditError::Closed : TextEditError::Refused, tr("This change could not be applied. Try again.")};
    const auto rejected = m_immediate_error;
    Q_EMIT changed();
    if (guard) Q_EMIT commandRejected(name, rejected);
    return false;
}
void TextEditorModel::publish()
{
    if (!m_shared) return;
    std::shared_ptr<const Snapshot> value;
    { std::lock_guard lock{m_shared->mutex}; value = m_shared->latest; }
    if (!value) return;
    m_snapshot = std::move(value);
    if (m_pending_save_sequence && m_snapshot->seen_request >= m_pending_save_sequence) m_pending_save_sequence = 0;
    if (m_snapshot->editor.hasClosePrompt()) {
        const auto prompt_id = closePromptId();
        if (!m_prompt || m_prompt->id() != prompt_id) {
            if (m_prompt) m_prompt->deleteLater();
            m_prompt = new TextEditClosePrompt(prompt_id, this);
            connect(m_prompt, &TextEditClosePrompt::answered, this, [this](const QString& prompt_id, TextEditClosePrompt::Choice choice) {
                answerClose(prompt_id, static_cast<CloseChoice>(choice));
            });
        }
    } else if (m_prompt) { m_prompt->deleteLater(); m_prompt = nullptr; }
    const QPointer<TextEditorModel> guard{this};
    m_text.setAvailable(available());
    if (!guard) return;
    if (m_snapshot->input >= m_input_sequence) m_text.project(m_snapshot->editor.draft()[0]);
    if (!guard) return;
    Q_EMIT changed();
    if (!guard) return;
    if (m_snapshot->rejection > m_seen_rejection) {
        m_seen_rejection = m_snapshot->rejection;
        const auto rejected = m_snapshot->rejected_error;
        Q_EMIT commandRejected(m_editor_id + "/command-" + QString::number(m_seen_rejection), rejected);
        if (!guard) return;
    }
    if (!m_closed_notified && phase() == Closed) { m_closed_notified = true; Q_EMIT closed(m_editor_id); }
}
TextEditorModel::Phase TextEditorModel::phase() const {
    if (m_stopped && m_shared && m_shared->drained.load()) return Closed;
    if (m_pending_save_sequence && m_snapshot && m_snapshot->editor.phase() == persistentedit::Phase::Editing) return Checking;
    return m_snapshot ? static_cast<Phase>(m_snapshot->editor.phase()) : m_stopped ? Closed : Loading;
}
bool TextEditorModel::dirty() const { return m_snapshot && (m_snapshot->editor.dirty() || m_snapshot->pending_input); }
bool TextEditorModel::valid() const { return !m_input_invalid && m_snapshot && m_snapshot->valid; }
bool TextEditorModel::busy() const {
    return !(m_shared && m_shared->drained.load()) && (m_pending_save_sequence || (m_snapshot && m_snapshot->editor.busy()));
}
bool TextEditorModel::canSave() const { return !m_stopped && !m_pending_save_sequence && valid() && m_snapshot->editor.canSave(); }
bool TextEditorModel::canDiscard() const { return !m_stopped && !m_pending_save_sequence && m_snapshot && m_snapshot->editor.canDiscard(); }
TextEditError TextEditorModel::error() const { if (m_stopped) return {TextEditError::Closed, tr("This editor is closed.")}; return m_immediate_error.code != TextEditError::None ? m_immediate_error : m_snapshot ? m_snapshot->error : TextEditError{}; }
bool TextEditorModel::conflict() const { return m_snapshot && m_snapshot->editor.conflicts().any(); }
QList<TextEditConflict> TextEditorModel::conflicts() const
{
    return conflict() ? QList<TextEditConflict>{{QStringLiteral("text"), committedText()}} : QList<TextEditConflict>{};
}
QString TextEditorModel::committedText() const { return m_snapshot ? m_snapshot->editor.base()[0] : QString{}; }
QString TextEditorModel::closePromptId() const { return QString::number(m_snapshot ? m_snapshot->editor.closePromptId() : 0); }
TextEditSaveResult TextEditorModel::saveResult() const { return m_snapshot ? m_snapshot->result : TextEditSaveResult{}; }
bool TextEditorModel::refuseBusy(const QString& command)
{
    if (!available() || !busy()) return false;
    Q_EMIT commandRejected(m_editor_id + "/" + command + "/" + QUuid::createUuid().toString(QUuid::WithoutBraces),
        (TextEditError{TextEditError::Refused, tr("The save is still in progress.")}));
    return true;
}
void TextEditorModel::save() { saveCommand(); }
void TextEditorModel::saveCommand(std::optional<uint64_t> close_id)
{
    if (refuseBusy(QStringLiteral("save"))) return;
    const bool can_submit = available() && !m_input_invalid && m_next_save_sequence != UINT64_MAX;
    const auto request = m_next_save_sequence == UINT64_MAX ? 0 : m_next_save_sequence + 1;
    const auto value = m_text.text(); const auto sequence = m_input_sequence;
    const QPointer<TextEditorModel> observer{this};
    bool started{false};
    {
        const auto state = m_state.lock();
        Writer writer;
        try {
            if (can_submit && state) writer = state->callbacks.beginWrite ? state->callbacks.beginWrite() : state->callbacks.write;
        }
        catch (...) {}
        if (!observer) return;
        started = writer && state->post([writer = std::move(writer), close_id, value, sequence, request](State& state) mutable {
            state.edit(value, sequence);
            if (close_id && !state.editor.answerClose(*close_id, persistentedit::CloseChoice::Save)) {
                state.seen_request = std::max(state.seen_request, request);
                state.reject({TextEditError::Changed, tr("The close question changed. Review the current edit before answering.")}); state.publish(); return;
            }
            state.save(std::move(writer), request);
        });
    }
    if (!observer) return;
    if (started) {
        m_next_save_sequence = request; m_pending_save_sequence = request;
        m_immediate_error = {}; Q_EMIT changed(); return;
    }
    m_immediate_error = {!available() ? TextEditError::Closed : m_input_invalid ? TextEditError::Invalid : TextEditError::Refused,
        !available() ? tr("This editor is closed.") : m_input_invalid ? tr("Correct the rejected text before saving.") : tr("Saving could not start. Try again.")};
    const auto rejected = m_immediate_error;
    const QPointer<TextEditorModel> guard{this};
    Q_EMIT changed(); if (guard) Q_EMIT commandRejected(QStringLiteral("save"), rejected);
}
void TextEditorModel::discard() { if (refuseBusy(QStringLiteral("discard"))) return; m_input_invalid = false; submit([sequence = m_input_sequence](State& state) {
    state.input = std::max(state.input, sequence);
    state.pending_input.reset(); state.pending_save.reset(); state.close_after_load = false;
    if (state.editor.discard()) { state.error = {}; state.error_from_save = false; state.validation_valid = state.evaluate(); }
    state.publish();
}, QStringLiteral("discard")); }
void TextEditorModel::requestClose() { if (phase() == Closed || refuseBusy(QStringLiteral("requestClose"))) return; submit([](State& state) {
    if (state.editor.phase() == persistentedit::Phase::Loading && state.pending_input && !state.read_failed) state.close_after_load = true;
    else state.editor.requestClose();
    state.publish();
}, QStringLiteral("requestClose")); }
void TextEditorModel::answerClose(const QString& prompt_id, CloseChoice choice)
{
    bool okay{false}; const auto number = prompt_id.toULongLong(&okay);
    if (!okay || choice < Save || choice > KeepEditing || refuseBusy(QStringLiteral("answerClose"))) return;
    if (choice == Save) { saveCommand(number); return; }
    submit([number, choice](State& state) {
        if (state.editor.answerClose(number, static_cast<persistentedit::CloseChoice>(choice)) && choice == Discard) {
            state.error = {}; state.error_from_save = false; state.validation_valid = state.evaluate();
        }
        state.publish();
    }, QStringLiteral("answerClose"));
}
void TextEditorModel::resolveConflict(const QString& field, ConflictChoice choice)
{
    if (field != QStringLiteral("text") || (choice != KeepEdit && choice != UseCurrent)) return;
    submit([choice](State& state) { if (state.editor.resolve(0, choice == KeepEdit)) { state.error = {}; state.error_from_save = false; state.validation_valid = state.evaluate(); } state.publish(); }, QStringLiteral("resolveConflict"));
}
void TextEditorModel::refresh() { submit([](State& state) { state.read(); }, QStringLiteral("refresh")); }
void TextEditorModel::recheck() { submit([](State& state) { state.recheck(); }, QStringLiteral("recheck")); }
void TextEditorModel::dispose()
{
    if (std::exchange(m_stopped, true)) return;
    if (m_shared) m_shared->disposed.store(true);
    if (const auto state = m_state.lock()) state->post([](State& owner) { owner.dispose(); });
    m_state_owner.reset();
    const QPointer<TextEditorModel> guard{this};
    m_text.setAvailable(false);
    if (guard) Q_EMIT changed();
}
