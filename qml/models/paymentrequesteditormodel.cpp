// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/models/paymentrequesteditormodel.h>
#include <qml/guithread.h>
#include <qml/retainedvalue.h>
#include <QPointer>
#include <QScopeGuard>
#include <QUuid>
#include <array>
#include <algorithm>
#include <mutex>

namespace {
constexpr std::array<const char*, 4> FIELD_IDS{"label", "message", "note", "amount"};
QString ErrorText(walletrequests::Error error, bool saved = false) { return walletrequests::ErrorText(error, saved); }
TextEditError Failure(walletrequests::Error error, bool saved = false)
{
    if (error == walletrequests::Error::None) return {};
    const auto code = error == walletrequests::Error::Closed ? TextEditError::Closed :
        error == walletrequests::Error::Uncertain ? TextEditError::Unknown :
        (error == walletrequests::Error::Changed || error == walletrequests::Error::Missing || error == walletrequests::Error::Paid) ? TextEditError::Changed :
        error == walletrequests::Error::Invalid ? TextEditError::Invalid :
        error == walletrequests::Error::Rejected ? TextEditError::Refused : TextEditError::Persistence;
    return {code, ErrorText(error, saved)};
}
bool ValidValues(const requestedit::Editor::Values& values)
{
    using namespace requestedit;
    size_t bytes{2048};
    for (size_t i{Label}; i <= Note; ++i) {
        if (values[i].text.size() > 16'384) return false;
        bytes += static_cast<size_t>(values[i].text.size()) * sizeof(QChar);
    }
    return bytes <= 60'000 && values[Amount].acceptable && MoneyRange(values[Amount].amount);
}
QString FieldText(const requestedit::Value& value, size_t field)
{
    return field == requestedit::Amount && value.acceptable ? BitcoinAmount::satsToBtcString(value.amount) : value.text;
}
}

requestedit::Source requestedit::PrepareSource(const walletrequests::SharedRecord& record, uint64_t view)
{
    Source source; source.view = view; source.loaded = source.current = true;
    if (!record) return source;
    source.id = record->entry.id; source.revision = record->revision; source.exists = true;
    source.address = record->display.address; source.address_type = record->display.address_type;
    source.created = record->display.created;
    source.values[Label].text = record->display.label; source.values[Message].text = record->display.message;
    source.values[Note].text = record->display.note; source.values[Amount].amount = record->entry.recipient.amount;
    source.used = record->entry.payment_received;
    if (source.id <= 0 || source.revision == 0 || source.address.size() > 128 || source.address_type.size() > 16 || !ValidValues(source.values)) {
        source.error = walletrequests::Error::Invalid; source.values = {}; source.address.clear(); source.address_type.clear(); source.created = {}; return source;
    }
    source.uri = source.used ? QString{} : record->display.uri;
    return source;
}

struct PaymentRequestEditorModel::Snapshot {
    requestedit::Editor editor;
    requestedit::Source source;
    TextEditError error, rejected_error;
    RequestSaveResult result;
    uint64_t input{0}, seen_save{0}, rejection{0}, result_sequence{0};
    bool valid{false}, erase{false};
    uint64_t keep_sequence{0};
    QString kept_id;
    std::array<uint64_t, 4> applied{};
};
struct PaymentRequestEditorModel::SharedState {
    std::mutex mutex;
    std::shared_ptr<const Snapshot> latest;
    std::atomic_bool disposed{false}, drained{false}, notice_pending{false};
};
struct PaymentRequestEditorModel::State : std::enable_shared_from_this<State> {
    State(QString editor_id, QString target_id, int64_t id, uint64_t view, bool erase, Callbacks callbacks,
          std::optional<requestedit::Editor::Values> initial, std::shared_ptr<SharedState> shared_state, std::function<void()> notify)
        : editor({editor_id.toStdString(), target_id.toStdString()}), id(id), view(view), erase(erase), callbacks(std::move(callbacks)),
          initial(std::move(initial)), shared_state(std::move(shared_state)), notify(std::move(notify)) {}
    requestedit::Editor editor;
    int64_t id;
    const uint64_t view;
    const bool erase;
    const Callbacks callbacks;
    std::optional<requestedit::Editor::Values> initial;
    requestedit::Source source;
    TextEditError error, rejected_error;
    RequestSaveResult result;
    uint64_t observation_revision{0}, input{0}, read_id{0}, seen_save{0}, rejection{0}, result_sequence{0};
    bool reading{false}, read_again{false}, initialized{false}, read_error{false};
    std::atomic_bool validation_started{false};
    uint64_t keep_sequence{0};
    QString kept_id;
    requestedit::Inputs loading_input;
    std::array<uint64_t, 4> applied{};
    const std::shared_ptr<SharedState> shared_state;
    const std::function<void()> notify;
    ~State() { shared_state->drained.store(true); try { notify(); } catch (...) {} }
    bool post(std::function<void(State&)> command, bool allow_disposed = false)
    {
        auto work = [self = shared_from_this(), command = std::move(command), allow_disposed] {
            if (self->shared_state->disposed.load() && !allow_disposed) self->dispose();
            else command(*self);
        };
        const auto task = execution::MakeTask(std::move(work), [] {}, {});
        return callbacks.postWork([task] {
            task->execute();
            task->deliver();
        });
    }
    bool publicConflict() const
    {
        if (!source.used || erase) return false;
        for (const auto field : {requestedit::Label, requestedit::Message, requestedit::Amount})
            if (editor.draft()[field] != source.values[field]) return true;
        return false;
    }
    bool valid() const { return source.current && admissible(); }
    //! The request, its address and the draft can be submitted. Whether the
    //! store's payment checks are current is the store's decision at write time.
    bool admissible() const
    {
        return initialized && source.loaded && !source.closed && source.error == walletrequests::Error::None &&
            (id > 0 ? source.exists : source.reservation && !source.reservation->revoked->load() && !source.used) &&
            !source.address.isEmpty() && !publicConflict() && ValidValues(editor.draft());
    }
    void publish()
    {
        auto value = std::make_shared<const Snapshot>(Snapshot{editor, source, error, rejected_error, result, input, seen_save, rejection, result_sequence, valid(), erase, keep_sequence, kept_id, applied});
        { std::lock_guard lock{shared_state->mutex}; shared_state->latest = std::move(value); }
        notify();
    }
    void refuse(TextEditError failure) { rejected_error = failure; error = std::move(failure); if (rejection != UINT64_MAX) ++rejection; }
    void edit(size_t field, requestedit::Value value, uint64_t sequence)
    {
        if (field >= 4 || sequence <= applied[field]) return;
        if (!initialized) { loading_input[field] = requestedit::Input{std::move(value), sequence}; return; }
        if (field != requestedit::Note && erase && value != editor.draft()[field]) {
            applied[field] = sequence; input = std::max(input, sequence);
            refuse({TextEditError::Changed, tr("Deleting a request does not change its payment details.")}); publish(); return;
        }
        editor.edit(field, std::move(value));
        applied[field] = sequence; input = std::max(input, sequence);
        if (publicConflict()) error = {TextEditError::Changed, tr("This address was used. Resolve the public payment edits before saving.")};
        else if (!read_error) error = ValidValues(editor.draft()) ? TextEditError{} : TextEditError{TextEditError::Invalid, tr("Correct the request fields before saving.")};
        publish();
    }
    void apply(requestedit::Inputs inputs)
    {
        std::array<size_t, 4> order{0, 1, 2, 3};
        std::sort(order.begin(), order.end(), [&inputs](size_t a, size_t b) {
            return (inputs[a] ? inputs[a]->sequence : 0) < (inputs[b] ? inputs[b]->sequence : 0);
        });
        for (const auto field : order) if (inputs[field]) edit(field, std::move(inputs[field]->value), inputs[field]->sequence);
    }
    void read()
    {
        if (editor.busy() || editor.phase() == persistentedit::Phase::Closed || read_id == UINT64_MAX) return;
        if (reading) { read_again = true; return; }
        reading = true; read_again = false; const auto prompt_id = ++read_id; const auto self = shared_from_this();
        bool accepted{false};
        try { accepted = callbacks.read && bool(callbacks.read(id, view, [self, prompt_id](requestedit::Source value) { self->readDone(prompt_id, std::move(value)); })); }
        catch (...) {}
        if (!accepted) { reading = false; source.current = false; read_error = true; refuse({TextEditError::Refused, tr("The request could not be read. Try again.")}); publish(); }
    }
    void readDone(uint64_t prompt_id, requestedit::Source value)
    {
        if (prompt_id != read_id) return;
        reading = false;
        const bool again = std::exchange(read_again, false);
        if (shared_state->disposed.load()) { dispose(); return; }
        if (value.closed) { source.closed = true; error = {TextEditError::Closed, tr("This wallet opening has closed.")}; dispose(); return; }
        if (!value.loaded || !value.current || value.error != walletrequests::Error::None || (id > 0 && !value.exists)) {
            source.current = false;
            read_error = true;
            error = value.error != walletrequests::Error::None ? Failure(value.error) :
                TextEditError{TextEditError::Changed, id > 0 && value.loaded && !value.exists ? tr("This request no longer exists.") : tr("The payment request is being checked.")};
            if (value.error == walletrequests::Error::Invalid || value.error == walletrequests::Error::Missing || value.error == walletrequests::Error::Closed ||
                (id > 0 && value.loaded && value.current && !value.exists)) { dispose(); return; }
            publish(); if (again) read(); return;
        }
        source = std::move(value);
        if (std::exchange(read_error, false)) error = result.present && result.requestSaved ? Failure(result.error, true) : TextEditError{};
        if (observation_revision == UINT64_MAX) { refuse({TextEditError::Refused, tr("This editor has reached its revision limit.")}); publish(); return; }
        editor.observe(source.values, ++observation_revision);
        if (!initialized) {
            initialized = true;
            if (initial) { for (size_t i{0}; i < 4; ++i) editor.edit(i, (*initial)[i]); initial.reset(); }
            if (id == 0 || erase) { auto intent = editor.draft()[requestedit::Mutation]; intent.intent = true; editor.edit(requestedit::Mutation, intent); }
            auto pending = std::move(loading_input); loading_input = {}; apply(std::move(pending));
            if (erase) editor.requestClose();
        }
        if (publicConflict()) error = {TextEditError::Changed, tr("This address was used. Discard changes to the public payment details; the private note can still be saved.")};
        else if ((error.code == TextEditError::Changed || error.code == TextEditError::Refused) &&
            !(result.present && result.requestSaved && result.error != walletrequests::Error::None)) error = {};
        publish();
        if (again) read();
    }
    void save(requestedit::Inputs inputs, requestedit::Source captured, Writer writer,
              uint64_t request, std::optional<uint64_t> close_id);
    void finish(const requestedit::EditRequest& intent, requestedit::Write outcome, bool recheckState);
    void recheck();
    void dispose()
    {
        if (validation_started.load()) return;
        loading_input = {}; initial.reset(); editor.dispose(); publish();
    }
};

void PaymentRequestEditorModel::State::save(requestedit::Inputs inputs, requestedit::Source captured,
    Writer writer, uint64_t request, std::optional<uint64_t> close_id)
{
    const auto consumed = qScopeGuard([this] {
        validation_started.store(false);
        if (shared_state->disposed.load()) dispose();
    });
    seen_save = std::max(seen_save, request); apply(std::move(inputs));
    // A background read can find the store rechecking after the page saw a
    // current request. That is not a changed request: the store answers it
    // with Checking, which the page offers to save again.
    if (captured.id != source.id || captured.revision != source.revision || captured.reservation != source.reservation ||
        captured.address != source.address || !admissible()) {
        refuse({TextEditError::Changed, tr("The request or its address changed. Review it before saving.")}); publish(); return;
    }
    if (close_id && !editor.answerClose(*close_id, persistentedit::CloseChoice::Save)) {
        refuse({TextEditError::Changed, tr("The close question changed. Review the current request.")}); publish(); return;
    }
    const auto attempt = editor.check();
    if (!attempt) { refuse({TextEditError::Refused, tr("Resolve the current conflict or pending operation before saving.")}); publish(); return; }
    publish();
    if (!editor.validated(attempt->attempt_id, ValidValues(attempt->values))) {
        refuse({TextEditError::Invalid, tr("Correct the request fields before saving.")}); publish(); return;
    }
    const requestedit::EditRequest intent{*editor.active(), source, erase};
    if (read_id != UINT64_MAX) ++read_id;
    reading = false; publish();
    const auto self = shared_from_this();
    try {
        if (writer && writer(intent, [self, intent](requestedit::Write result) {
            self->finish(intent, std::move(result), false);
        })) return;
        walletrequests::Result result; result.error = walletrequests::Error::Rejected;
        finish(intent, {std::move(result), {}}, false);
    } catch (...) {
        walletrequests::Result result; result.error = walletrequests::Error::Uncertain;
        finish(intent, {std::move(result), {}}, false);
    }
}

void PaymentRequestEditorModel::State::finish(const requestedit::EditRequest& intent, requestedit::Write outcome, bool recheckState)
{
    if (shared_state->disposed.load()) dispose();
    if (outcome.actual.error == walletrequests::Error::None && !outcome.actual.request_saved && !outcome.actual.erased) {
        // A transport acknowledgment is not a persistence result.
        outcome.actual.error = walletrequests::Error::Uncertain;
    }
    const auto& actual = outcome.actual;
    const bool persisted = actual.request_saved || actual.erased;
    const auto kind = actual.error == walletrequests::Error::Uncertain ? persistentedit::Outcome::Unknown :
        actual.error == walletrequests::Error::None ? persistentedit::Outcome::Saved :
        persisted || actual.label_saved ? persistentedit::Outcome::Partial :
        actual.error == walletrequests::Error::Rejected ? persistentedit::Outcome::Rejected : persistentedit::Outcome::Failed;
    requestedit::Editor::SaveResult save_result{intent.edit, kind, {}, intent.edit.values, {}};
    if (persisted) {
        save_result.persisted.set();
        if (actual.record) save_result.values = requestedit::PrepareSource(actual.record, view).values;
        save_result.values[requestedit::Mutation].intent = false;
    }
    if (outcome.current && observation_revision != UINT64_MAX)
        save_result.observed = requestedit::Editor::ReadState{outcome.current->values, ++observation_revision, intent.edit.attempt_id};
    const bool resolving = recheckState || (editor.phase() == persistentedit::Phase::Uncertain && editor.active() && editor.active()->attempt_id == intent.edit.attempt_id);
    if (!(resolving ? editor.rechecked(save_result) : editor.finished(save_result))) return;
    error = Failure(actual.error, actual.request_saved);
    read_error = false;
    result = {true, kind != persistentedit::Outcome::Unknown, actual.request_saved, actual.erased, actual.label_saved,
        QString::fromStdString(intent.edit.identity.editor) + "/" + QString::number(intent.edit.attempt_id),
        QString::fromStdString(intent.edit.identity.editor), actual.id > 0 ? QString::number(actual.id) : intent.source.id > 0 ? QString::number(intent.source.id) : QString{},
        ErrorText(actual.error, actual.request_saved), actual.error};
    if (result_sequence != UINT64_MAX) ++result_sequence;
    if (actual.request_saved && actual.id > 0) {
        id = actual.id;
        if (actual.record) source = requestedit::PrepareSource(actual.record, view);
    }
    if (actual.erased) editor.dispose();
    if (!shared_state->disposed.load() && !actual.erased) read();
    publish();
}

void PaymentRequestEditorModel::State::recheck()
{
    if (editor.phase() != persistentedit::Phase::Uncertain || !editor.active()) return;
    const requestedit::EditRequest intent{*editor.active(), source, erase}; const auto self = shared_from_this();
    bool accepted{false};
    try { accepted = callbacks.query && bool(callbacks.query(intent, [self, intent](requestedit::Write value) {
        value.current.reset(); self->finish(intent, std::move(value), true);
    })); } catch (...) {}
    if (!accepted) { error = {TextEditError::Unknown, tr("The save may not have finished. It will not be repeated.")}; publish(); }
}

PaymentRequestEditorModel::PaymentRequestEditorModel(int64_t id, uint64_t view, bool erase, Callbacks callbacks,
    std::optional<requestedit::Editor::Values> initial, QObject* parent)
    : QObject(parent), m_editor_id(QUuid::createUuid().toString(QUuid::WithoutBraces)),
      m_target_id(id > 0 ? QStringLiteral("request/%1").arg(id) : QStringLiteral("draft/%1").arg(m_editor_id)), m_post(guithread::ReliablePost(std::move(callbacks.post)))
{
    m_shared = std::make_shared<SharedState>(); const QPointer<PaymentRequestEditorModel> observer{this};
    const auto value_cleanup = callbacks.value_cleanup;
    const bool can_post = bool(callbacks.postWork);
    auto make_state =
        [editor = m_editor_id, entity = m_target_id, id, view, erase, callbacks = std::move(callbacks), initial = std::move(initial),
         shared_state = m_shared, observer, post = m_post]() mutable {
            return std::make_unique<std::shared_ptr<State>>(std::make_shared<State>(editor, entity, id, view, erase, std::move(callbacks), std::move(initial), shared_state,
                [shared_state, observer, post] {
                    if (shared_state->notice_pending.exchange(true)) return;
                    try { post([shared_state, observer] { shared_state->notice_pending.store(false); if (observer) observer->publish(); }); }
                    catch (...) { shared_state->notice_pending.store(false); throw; }
                }));
        };
    if (value_cleanup && can_post) m_owner = execution::RetainValues<std::shared_ptr<State>>(value_cleanup, std::move(make_state));
    if (m_owner) m_state = std::shared_ptr<State>{m_owner, m_owner->get()}; else m_stopped = true;
    connect(&m_label, &TextEditInput::edited, this, [this](const QString& value) { edit(requestedit::Label, {value}); });
    connect(&m_message, &TextEditInput::edited, this, [this](const QString& value) { edit(requestedit::Message, {value}); });
    connect(&m_note, &TextEditInput::edited, this, [this](const QString& value) { edit(requestedit::Note, {value}); });
    const std::array<TextEditInput*, 3> fields{&m_label, &m_message, &m_note};
    for (size_t i{0}; i < fields.size(); ++i) {
        auto* field = fields[i];
        connect(field, &TextEditInput::changed, this, [this, field, i] {
            m_sharing_input->store(false);
            if (!m_projecting) edit(i, {field->text()});
        });
        connect(field, &TextEditInput::rejected, this, [this, field, i] {
            m_sharing_epoch->advance();
            m_text_invalid[i] = m_text_invalid[i] || field->available(); m_sharing_input->store(false);
            reject(QStringLiteral("edit"), {field->available() ? TextEditError::Invalid : TextEditError::Changed,
                field->available() ? tr("Correct the rejected text before saving.") : tr("This request field is read only.")});
        });
    }
    // A closed editor ignores its amount; the field is read-only by then.
    connect(&m_amount, &BitcoinAmount::valueEdited, this, [this] {
        if (!available()) return;
        m_sharing_epoch->advance(); m_amount_edit_intent = true; m_sharing_input->store(false);
    });
    connect(&m_amount, &BitcoinAmount::inputChanged, this, [this] {
        if (!std::exchange(m_amount_edit_intent, false) || !available()) return;
        m_invalid_input = !m_amount.inputAcceptable();
        edit(requestedit::Amount, {m_invalid_input ? m_amount.inputText() : QString{}, m_amount.satoshi(), false, !m_invalid_input});
    });
    refresh();
}

PaymentRequestEditorModel::~PaymentRequestEditorModel()
{
    m_sharing_epoch->closed.store(true);
    m_sharing_input->store(false);
    if (!std::exchange(m_stopped, true)) {
        m_shared->disposed.store(true);
        if (const auto state = m_state.lock()) state->post([](State& owner) { owner.dispose(); });
    }
    m_owner.reset();
}
bool PaymentRequestEditorModel::reject(const QString& command, TextEditError failure)
{
    m_immediate_error = failure; const QPointer<PaymentRequestEditorModel> guard{this};
    m_sharing_input->store(available() && !dirty() && !busy() && valid() && m_snapshot && m_snapshot->source.id > 0 && !m_snapshot->source.used);
    Q_EMIT changed(); if (guard) Q_EMIT commandRejected(command, failure); return false;
}
bool PaymentRequestEditorModel::submit(std::function<void(State&)> command, const QString& name)
{
    bool accepted{false};
    { const auto state = m_state.lock(); accepted = available() && state && state->post(std::move(command)); }
    if (accepted) { m_immediate_error = {}; return true; }
    return reject(name, {m_stopped ? TextEditError::Closed : TextEditError::Refused, tr("The change could not be applied. Try again.")});
}
void PaymentRequestEditorModel::edit(size_t field, requestedit::Value value)
{
    if (m_stopped) return;
    if (field >= 4) return;
    if (m_input == UINT64_MAX) { reject(QStringLiteral("edit"), {TextEditError::Refused, tr("This editor has reached its revision limit.")}); return; }
    m_sharing_epoch->advance();
    m_sharing_input->store(false);
    if (field < m_text_invalid.size()) m_text_invalid[field] = value.text.size() > 16'384;
    const uint64_t observed = m_snapshot ? m_snapshot->applied[field] : 0;
    if ((m_inputs[field] && m_inputs[field]->value == value && m_inputs[field]->sequence > observed) ||
        (m_snapshot && value == m_snapshot->editor.draft()[field] && (!m_inputs[field] || m_inputs[field]->sequence <= observed))) {
        if (m_immediate_error.code == TextEditError::Invalid) m_immediate_error = {};
        m_sharing_input->store(available() && !dirty() && !busy() && valid() && m_snapshot && m_snapshot->source.id > 0 && !m_snapshot->source.used);
        Q_EMIT changed(); return;
    }
    const auto sequence = ++m_input;
    m_inputs[field] = requestedit::Input{value, sequence};
    const QPointer<PaymentRequestEditorModel> guard{this};
    const bool accepted = submit([field, value = std::move(value), sequence](State& owner) mutable { owner.edit(field, std::move(value), sequence); }, QStringLiteral("edit"));
    if (guard && accepted) Q_EMIT changed();
}

void PaymentRequestEditorModel::publish()
{
    if (m_publishing) { m_publish_again = true; return; }
    { std::lock_guard lock{m_shared->mutex}; if (!m_shared->latest) return; m_snapshot = m_shared->latest; }
    m_publishing = true;
    m_sharing_input->store(false);
    const auto update = m_snapshot;
    if (m_pending_save && m_snapshot->seen_save >= m_pending_save) m_pending_save = 0;
    if (m_pending_reset && m_snapshot->input >= m_pending_reset) m_pending_reset = 0;
    const QPointer<PaymentRequestEditorModel> guard{this};
    if (m_snapshot->editor.hasClosePrompt()) {
        const auto prompt_id = QString::number(m_snapshot->editor.closePromptId());
        if (!m_prompt || m_prompt->id() != prompt_id) {
            if (m_prompt) m_prompt->deleteLater();
            m_prompt = new TextEditClosePrompt(prompt_id, this);
            connect(m_prompt, &TextEditClosePrompt::answered, this, &PaymentRequestEditorModel::answerClose);
        }
    } else if (m_prompt) { m_prompt->deleteLater(); m_prompt = nullptr; }
    m_projecting = true;
    m_label.setAvailable(available() && publicFieldsEditable()); if (!guard) return;
    m_message.setAvailable(available() && publicFieldsEditable()); if (!guard) return;
    m_note.setAvailable(available() && mutationKind() != Delete); if (!guard) return;
    const std::array<TextEditInput*, 3> fields{&m_label, &m_message, &m_note};
    for (size_t i{0}; i < fields.size(); ++i) if (!m_inputs[i] || update->applied[i] >= m_inputs[i]->sequence) {
        fields[i]->project(update->editor.draft()[i].text); if (!guard) return;
    }
    if (!m_inputs[requestedit::Amount] || update->applied[requestedit::Amount] >= m_inputs[requestedit::Amount]->sequence) {
        const auto& amount = update->editor.draft()[requestedit::Amount];
        const bool reset = m_reset_amount_at && update->applied[requestedit::Amount] >= m_reset_amount_at &&
            (!m_inputs[requestedit::Amount] || m_inputs[requestedit::Amount]->sequence <= m_reset_amount_at);
        if (amount.acceptable && (reset || m_amount.satoshi() != amount.amount)) m_amount.setSatoshi(amount.amount, BitcoinAmount::Origin::Model);
        if (!guard) return;
        if (m_reset_amount_at && update->applied[requestedit::Amount] >= m_reset_amount_at) m_reset_amount_at = 0;
    }
    m_projecting = false;
    const bool has_result = update->result_sequence > m_seen_result;
    if (has_result) m_seen_result = update->result_sequence;
    m_payments.setSource(requestId(), address(), historicallyUsed(), available()); if (!guard) return;
    m_publishing = false;
    m_sharing_input->store(available() && !dirty() && !busy() && valid() && update->source.id > 0 && !update->source.used);
    if (has_result) { const auto actual = update->result; Q_EMIT persisted(actual); if (!guard) return; }
    Q_EMIT changed(); if (!guard) return;
    if (update->keep_sequence > m_seen_keep) {
        m_seen_keep = update->keep_sequence; const auto prompt_id = update->kept_id;
        Q_EMIT keptEditing(m_editor_id, prompt_id); if (!guard) return;
    }
    if (m_snapshot->rejection > m_seen_rejection) {
        m_seen_rejection = m_snapshot->rejection; const auto failure = m_snapshot->rejected_error;
        Q_EMIT commandRejected(m_editor_id + "/command-" + QString::number(m_seen_rejection), failure); if (!guard) return;
    }
    if (phase() == Closed && m_owner) {
        m_shared->disposed.store(true);
        { const auto state = m_state.lock(); if (state) state->post([](State& owner) { owner.dispose(); }); }
        m_owner.reset(); if (!guard) return;
    }
    if (!m_closed_notified && phase() == Closed) { m_closed_notified = true; Q_EMIT closed(m_editor_id); }
    if (!guard) return;
    if (std::exchange(m_publish_again, false)) m_post([guard] { if (guard) guard->publish(); });
}

PaymentRequestEditorModel::Phase PaymentRequestEditorModel::phase() const
{
    if (m_stopped && m_shared->drained.load()) return Closed;
    if (m_pending_save) return Checking;
    if (m_snapshot && m_snapshot->editor.phase() == persistentedit::Phase::Editing && m_snapshot->source.used && !m_snapshot->erase) {
        for (const auto field : {requestedit::Label, requestedit::Message, requestedit::Amount})
            if (m_snapshot->editor.draft()[field] != m_snapshot->source.values[field]) return Conflict;
    }
    return m_snapshot ? static_cast<Phase>(m_snapshot->editor.phase()) : m_stopped ? Closed : Loading;
}
bool PaymentRequestEditorModel::available() const { return !m_stopped && phase() != Closed && phase() != Closing; }
bool PaymentRequestEditorModel::dirty() const
{
    if (m_invalid_input || std::any_of(m_text_invalid.begin(), m_text_invalid.end(), [](bool invalid) { return invalid; })) return true;
    for (size_t field{0}; field < m_inputs.size(); ++field)
        if (m_inputs[field] && m_inputs[field]->sequence > (m_snapshot ? m_snapshot->applied[field] : 0)) return true;
    if (!m_snapshot) return false;
    if (m_snapshot->erase || m_snapshot->source.id > 0) return m_snapshot->editor.dirty();
    for (size_t field{0}; field < 4; ++field) if (m_snapshot->editor.dirtyFields()[field]) return true;
    return false;
}
bool PaymentRequestEditorModel::valid() const
{
    if (!m_snapshot || !m_snapshot->valid) return false;
    const auto& source = m_snapshot->source;
    if (source.id == 0 && (!source.reservation || source.reservation->revoked->load())) return false;
    return !m_invalid_input && std::none_of(m_text_invalid.begin(), m_text_invalid.end(), [](bool invalid) { return invalid; }) && m_amount.inputAcceptable();
}
bool PaymentRequestEditorModel::busy() const { return !m_shared->drained.load() && (m_publishing || m_pending_save || m_pending_reset || (m_snapshot && m_snapshot->editor.busy())); }
// A pending deletion has no field edits; its confirmation saves the erase.
bool PaymentRequestEditorModel::canSave() const { return available() && !busy() && valid() && (m_snapshot->erase || m_snapshot->editor.canSave()); }
bool PaymentRequestEditorModel::canDiscard() const { return available() && !busy() && dirty() && m_snapshot && m_snapshot->editor.canDiscard(); }
bool PaymentRequestEditorModel::publicFieldsEditable() const { return available() && m_snapshot && !m_snapshot->source.used && !m_snapshot->erase; }
PaymentRequestEditorModel::MutationKind PaymentRequestEditorModel::mutationKind() const { return m_snapshot && m_snapshot->erase ? Delete : m_snapshot && m_snapshot->source.id > 0 ? Update : Create; }
TextEditError PaymentRequestEditorModel::error() const
{
    if (m_stopped) return {TextEditError::Closed, tr("This editor is closed.")};
    if (m_invalid_input || std::any_of(m_text_invalid.begin(), m_text_invalid.end(), [](bool invalid) { return invalid; }))
        return {TextEditError::Invalid, tr("Correct the rejected request input before saving.")};
    return m_immediate_error.code != TextEditError::None ? m_immediate_error : m_snapshot ? m_snapshot->error : TextEditError{};
}
QList<TextEditConflict> PaymentRequestEditorModel::conflicts() const
{
    QList<TextEditConflict> result;
    if (m_snapshot) for (size_t i{0}; i < 4; ++i) {
        const bool frozen = m_snapshot->source.used && i != requestedit::Note && m_snapshot->editor.draft()[i] != m_snapshot->source.values[i];
        if (m_snapshot->editor.conflicts()[i] || frozen)
            result.push_back({QString::fromLatin1(FIELD_IDS[i]), FieldText(m_snapshot->editor.base()[i], i)});
    }
    return result;
}
RequestSaveResult PaymentRequestEditorModel::saveResult() const { return m_snapshot ? m_snapshot->result : RequestSaveResult{}; }
QString PaymentRequestEditorModel::requestId() const { return m_snapshot && m_snapshot->source.id > 0 ? QString::number(m_snapshot->source.id) : QString{}; }
QString PaymentRequestEditorModel::address() const { return m_snapshot ? m_snapshot->source.address : QString{}; }
QDateTime PaymentRequestEditorModel::created() const { return m_snapshot && m_snapshot->source.exists ? m_snapshot->source.created : QDateTime{}; }
QString PaymentRequestEditorModel::addressType() const { return m_snapshot ? m_snapshot->source.address_type : QString{}; }
QString PaymentRequestEditorModel::paymentUri() const { return m_snapshot ? m_snapshot->source.uri : QString{}; }
bool PaymentRequestEditorModel::historicallyUsed() const { return m_snapshot && m_snapshot->source.used; }

void PaymentRequestEditorModel::save() { saveCommand(); }
void PaymentRequestEditorModel::saveCommand(std::optional<uint64_t> close_id)
{
    if (busy() || !available() || !valid() || m_next_save == UINT64_MAX || m_input == UINT64_MAX) {
        reject(QStringLiteral("save"), {TextEditError::Refused, tr("This request cannot be saved until its fields are complete and checked.")}); return;
    }
    Writer writer;
    bool accepted{false};
    const QPointer<PaymentRequestEditorModel> guard{this};
    const auto captured = m_snapshot->source; const auto inputs = m_inputs;
    const auto request = m_next_save + 1;
    {
        const auto state = m_state.lock();
        try { if (state && state->callbacks.beginWrite) writer = state->callbacks.beginWrite(); } catch (...) {}
        if (!guard) return;
        if (state && writer && !state->validation_started.exchange(true)) {
            accepted = state->post(
                [inputs, captured, writer = std::move(writer), request, close_id](State& owner) mutable {
                    owner.save(inputs, captured, std::move(writer), request, close_id);
                }, true);
            if (!accepted) state->validation_started.store(false);
        }
    }
    if (!guard) return;
    if (accepted) { m_pending_save = m_next_save = request; m_immediate_error = {}; Q_EMIT changed(); }
    else reject(QStringLiteral("save"), {TextEditError::Refused, tr("Saving could not start. Try again.")});
}
void PaymentRequestEditorModel::discard()
{
    if (!canDiscard()) { reject(QStringLiteral("discard"), {TextEditError::Refused, tr("This editor cannot discard its current state.")}); return; }
    if (m_input == UINT64_MAX) { reject(QStringLiteral("discard"), {TextEditError::Refused, tr("This editor has reached its revision limit.")}); return; }
    m_sharing_epoch->advance(); m_sharing_input->store(false);
    const auto input = m_input + 1; const QPointer<PaymentRequestEditorModel> guard{this};
    const bool accepted = submit([input](State& owner) {
        owner.input = std::max(owner.input, input);
        const bool had_question = owner.editor.hasClosePrompt(); const auto question = owner.editor.closePromptId();
        if (owner.editor.discard()) {
            owner.applied.fill(input); owner.loading_input = {};
            owner.error = {};
            if (had_question && owner.keep_sequence != UINT64_MAX) { ++owner.keep_sequence; owner.kept_id = QString::number(question); }
            if (owner.id == 0 && !owner.erase) { auto value = owner.editor.draft()[requestedit::Mutation]; value.intent = true; owner.editor.edit(requestedit::Mutation, value); }
        } else owner.refuse({TextEditError::Refused, tr("Your changes could not be discarded.")});
        owner.publish();
    }, QStringLiteral("discard"));
    if (guard && accepted) {
        m_input = m_pending_reset = m_reset_amount_at = input; m_invalid_input = false; m_text_invalid.fill(false); Q_EMIT changed();
    }
}
void PaymentRequestEditorModel::requestClose()
{
    if (phase() == Closed) return;
    if (busy()) { reject(QStringLiteral("requestClose"), {TextEditError::Refused, tr("The save is still in progress.")}); return; }
    m_sharing_epoch->advance(); m_sharing_input->store(false);
    const auto inputs = m_inputs;
    submit([inputs](State& owner) {
        owner.apply(inputs);
        bool fields_dirty{false}; for (size_t field{0}; field < 4; ++field) fields_dirty = fields_dirty || owner.editor.dirtyFields()[field];
        if (owner.id == 0 && !owner.erase && !fields_dirty && ValidValues(owner.editor.draft())) {
            auto marker = owner.editor.draft()[requestedit::Mutation]; marker.intent = false; owner.editor.edit(requestedit::Mutation, marker);
        }
        owner.editor.requestClose(); owner.publish();
    }, QStringLiteral("requestClose"));
}
void PaymentRequestEditorModel::answerClose(const QString& prompt_id, TextEditClosePrompt::Choice choice)
{
    bool okay{false}; const auto number = prompt_id.toULongLong(&okay);
    if (!okay || choice < TextEditClosePrompt::Save || choice > TextEditClosePrompt::KeepEditing) return;
    if (choice == TextEditClosePrompt::Save) { saveCommand(number); return; }
    if (busy()) { reject(QStringLiteral("answerClose"), {TextEditError::Refused, tr("The save is still in progress.")}); return; }
    submit([number, choice](State& owner) {
        if (!owner.editor.answerClose(number, static_cast<persistentedit::CloseChoice>(choice)))
            owner.refuse({TextEditError::Changed, tr("The close question changed. Review the current request.")});
        else if (choice == TextEditClosePrompt::KeepEditing && owner.keep_sequence != UINT64_MAX) {
            ++owner.keep_sequence; owner.kept_id = QString::number(number);
        }
        owner.publish();
    }, QStringLiteral("answerClose"));
}
void PaymentRequestEditorModel::resolveConflict(const QString& field, TextEditorModel::ConflictChoice choice)
{
    if (choice < TextEditorModel::KeepEdit || choice > TextEditorModel::UseCurrent || busy()) return;
    for (size_t i{0}; i < FIELD_IDS.size(); ++i) if (field == QString::fromLatin1(FIELD_IDS[i])) {
        if (choice == TextEditorModel::UseCurrent) {
            if (i < m_text_invalid.size()) m_text_invalid[i] = false;
            if (i == requestedit::Amount) { m_invalid_input = false; m_reset_amount_at = m_input; }
        }
        submit([i, choice](State& owner) {
            if (owner.source.used && i != requestedit::Note && owner.editor.draft()[i] != owner.source.values[i]) {
                if (choice == TextEditorModel::KeepEdit) owner.refuse({TextEditError::Changed, tr("Public payment details are immutable after use.")});
                else { owner.editor.edit(i, owner.source.values[i]); owner.error = {}; }
            } else { owner.editor.resolve(i, choice == TextEditorModel::KeepEdit); owner.error = {}; }
            owner.publish();
        }, QStringLiteral("resolveConflict")); return;
    }
    reject(QStringLiteral("resolveConflict"), {TextEditError::Invalid, tr("This request field is unknown.")});
}
void PaymentRequestEditorModel::refresh() { if (!busy()) submit([](State& owner) { owner.read(); }, QStringLiteral("refresh")); }
void PaymentRequestEditorModel::reservationChanged()
{
    if (!m_snapshot || m_snapshot->source.id > 0 || m_stopped) return;
    m_sharing_input->store(false); Q_EMIT changed();
}
void PaymentRequestEditorModel::recheck() { submit([](State& owner) { owner.recheck(); }, QStringLiteral("recheck")); }
void PaymentRequestEditorModel::dispose()
{
    if (std::exchange(m_stopped, true)) return;
    m_sharing_epoch->closed.store(true);
    m_sharing_input->store(false);
    m_shared->disposed.store(true);
    { const auto state = m_state.lock(); if (state) state->post([](State& owner) { owner.dispose(); }); }
    m_owner.reset();
    const QPointer<PaymentRequestEditorModel> guard{this};
    m_payments.setSource(requestId(), address(), historicallyUsed(), false); if (!guard) return;
    m_label.setAvailable(false); if (!guard) return;
    m_message.setAvailable(false); if (!guard) return;
    m_note.setAvailable(false); if (!guard) return;
    if (guard) Q_EMIT changed();
}
