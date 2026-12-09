// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_MODELS_TEXTEDITORMODEL_H
#define BITCOIN_QML_MODELS_TEXTEDITORMODEL_H
#include <qml/persistenteditor.h>
#include <qml/retainedvalue.h>
#include <qml/guithread.h>
#include <QObject>
#include <QString>

class TextEditInput final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString text READ text NOTIFY changed)
    Q_PROPERTY(bool available READ available NOTIFY changed)
public:
    explicit TextEditInput(QObject* parent) : QObject(parent) {}
    QString text() const { return m_text; }
    Q_INVOKABLE void edit(const QString& value);
    void project(const QString& value);
    bool available() const { return m_available; }
    void setAvailable(bool value) { if (m_available != value) { m_available = value; Q_EMIT changed(); } }
Q_SIGNALS:
    void changed();
    void edited(const QString& value);
    void rejected();
private:
    QString m_text;
    bool m_available{true};
};

class TextEditError {
    Q_GADGET
    Q_PROPERTY(Code code MEMBER code)
    Q_PROPERTY(QString message MEMBER message)
public:
    enum Code { None, Invalid, Changed, Refused, Persistence, Unknown, Closed };
    Q_ENUM(Code)
    Code code{None};
    QString message;
    bool operator==(const TextEditError&) const = default;
};
Q_DECLARE_METATYPE(TextEditError)

class TextEditConflict {
    Q_GADGET
    Q_PROPERTY(QString fieldId MEMBER fieldId)
    Q_PROPERTY(QString committedText MEMBER committedText)
public:
    QString fieldId, committedText;
};
Q_DECLARE_METATYPE(TextEditConflict)

class TextEditSaveResult {
    Q_GADGET
    Q_PROPERTY(QString editorId MEMBER editorId)
    Q_PROPERTY(Outcome outcome MEMBER outcome)
    Q_PROPERTY(bool present MEMBER present)
    Q_PROPERTY(bool persisted MEMBER persisted)
    Q_PROPERTY(bool outcomeKnown MEMBER outcomeKnown)
    Q_PROPERTY(QString value MEMBER value)
    Q_PROPERTY(TextEditError error MEMBER error)
public:
    enum Outcome { Saved, Rejected, Failed, Unknown, Partial };
    Q_ENUM(Outcome)
    QString operationId, editorId;
    Outcome outcome{Unknown};
    bool present{false}, persisted{false}, outcomeKnown{false};
    QString value;
    TextEditError error;
};
Q_DECLARE_METATYPE(TextEditSaveResult)

class TextEditClosePrompt final : public QObject {
    Q_OBJECT
public:
    enum Choice { Save, Discard, KeepEditing };
    Q_ENUM(Choice)
    TextEditClosePrompt(QString prompt_id, QObject* parent) : QObject(parent), m_id(std::move(prompt_id)) {}
    QString id() const { return m_id; }
    Q_INVOKABLE void answer(Choice choice) { if (choice >= Save && choice <= KeepEditing) Q_EMIT answered(m_id, choice); }
Q_SIGNALS:
    void answered(const QString& prompt_id, Choice choice);
private:
    const QString m_id;
};

/** Bounded QML model. The editor state and all read/validation/write decisions
 * belong to State on Domain. Callbacks must report actual effects, not UI guesses.
 * The owner survives a destroyed snapshot until an accepted write settles.
 */
class TextEditorModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString editorId READ editorId CONSTANT)
    Q_PROPERTY(Phase phase READ phase NOTIFY changed)
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(bool dirty READ dirty NOTIFY changed)
    /** True from the first local edit, before the worker has seen it. A view
     * shows text.text from then on, even while the editor is still Loading. */
    Q_PROPERTY(bool hasLocalInput READ hasLocalInput NOTIFY changed)
    Q_PROPERTY(bool valid READ valid NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool canSave READ canSave NOTIFY changed)
    Q_PROPERTY(bool canDiscard READ canDiscard NOTIFY changed)
    Q_PROPERTY(TextEditError error READ error NOTIFY changed)
    Q_PROPERTY(bool conflict READ conflict NOTIFY changed)
    Q_PROPERTY(QList<TextEditConflict> conflicts READ conflicts NOTIFY changed)
    Q_PROPERTY(QString committedText READ committedText NOTIFY changed)
    Q_PROPERTY(TextEditInput* text READ text CONSTANT)
    Q_PROPERTY(TextEditClosePrompt* closePrompt READ closePrompt NOTIFY changed)
    Q_PROPERTY(TextEditSaveResult saveResult READ saveResult NOTIFY changed)
public:
    enum Phase { Loading, Editing, Checking, Saving, Conflict, Uncertain, Closing, Closed };
    Q_ENUM(Phase)
    enum ConflictChoice { KeepEdit, UseCurrent };
    Q_ENUM(ConflictChoice)
    enum CloseChoice { Save, Discard, KeepEditing };
    Q_ENUM(CloseChoice)
    using Editor = persistentedit::Editor<QString, 1>;
    struct Read { QString value; TextEditError error; };
    struct Write {
        persistentedit::Outcome outcome{persistentedit::Outcome::Failed};
        bool persisted{false};
        QString value;
        std::optional<Read> current;
        TextEditError error;
    };
    using Writer = std::function<execution::SubmitResult(const Editor::Attempt&, std::function<void(Write)>)>;
    struct Callbacks {
        guithread::Post post;
        std::function<bool(std::function<void()>)> postWork;
        // Completions run on the same worker queue as this editor. They must
        // survive quiet close; GUI delivery is never a persistence dependency.
        std::function<execution::SubmitResult(std::function<void(Read)>)> read;
        Writer write;
        std::function<Writer()> beginWrite;
        // Query only: never call the write callback again for an uncertain attempt.
        std::function<execution::SubmitResult(const Editor::Attempt&, std::function<void(Write)>)> query;
        std::function<bool(const QString&)> validate;
        execution::ValueCleanup value_cleanup;
    };
    TextEditorModel(QString entity, Callbacks callbacks, QObject* parent = nullptr);
    ~TextEditorModel() override;
    QString editorId() const { return m_editor_id; }
    QString targetId() const { return m_target_id; }
    Phase phase() const;
    bool available() const { return !m_stopped && phase() != Closed && phase() != Closing; }
    bool dirty() const;
    bool hasLocalInput() const { return !m_stopped && m_input_sequence > 0; }
    bool valid() const;
    bool busy() const;
    bool canSave() const;
    bool canDiscard() const;
    TextEditError error() const;
    bool conflict() const;
    QList<TextEditConflict> conflicts() const;
    QString committedText() const;
    TextEditInput* text() { return &m_text; }
    TextEditClosePrompt* closePrompt() const { return m_prompt; }
    TextEditSaveResult saveResult() const;
    Q_INVOKABLE void save();
    Q_INVOKABLE void discard();
    Q_INVOKABLE void requestClose();
    Q_INVOKABLE void resolveConflict(const QString& field, ConflictChoice choice);
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void recheck();
    void dispose();
Q_SIGNALS:
    void changed();
    void closed(const QString& editor_id);
    void commandRejected(const QString& command_id, const TextEditError& error);
private:
    struct State;
    struct Snapshot;
    struct SharedState;
    void publish();
    QString closePromptId() const;
    void answerClose(const QString& prompt_id, CloseChoice choice);
    void saveCommand(std::optional<uint64_t> close_id = {});
    bool refuseBusy(const QString& command);
    bool submit(std::function<void(State&)> command, const QString& name);
    const QString m_editor_id, m_target_id;
    TextEditError m_immediate_error;
    TextEditClosePrompt* m_prompt{nullptr};
    TextEditInput m_text{this};
    std::weak_ptr<State> m_state;
    std::shared_ptr<SharedState> m_shared;
    std::shared_ptr<std::shared_ptr<State>> m_state_owner;
    std::shared_ptr<const Snapshot> m_snapshot;
    uint64_t m_input_sequence{0}, m_next_save_sequence{0}, m_pending_save_sequence{0}, m_seen_rejection{0};
    bool m_stopped{false}, m_input_invalid{false}, m_closed_notified{false};
};
#endif // BITCOIN_QML_MODELS_TEXTEDITORMODEL_H
