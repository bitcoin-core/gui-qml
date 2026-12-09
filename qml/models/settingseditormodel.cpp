// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/models/settingseditormodel.h>
#include <qml/execution.h>
#include <qml/guithread.h>
#include <QCoreApplication>
#include <QPointer>
#include <QUuid>
#include <algorithm>
#include <mutex>
namespace {
using namespace effectivesettings;
size_t Index(Key key){return static_cast<size_t>(key);}
QString SourceLabel(Source value){switch(value){case Source::Default:return QStringLiteral("default");case Source::Configuration:return QStringLiteral("bitcoin.conf");case Source::Persistent:return QStringLiteral("settings.json");case Source::CommandLine:return QStringLiteral("command line");case Source::Startup:return QStringLiteral("startup");}return {};}
QString Failure(){return QCoreApplication::translate("SettingsEditorModel","The action could not finish. It will not be repeated.");}
}
struct SettingsEditorModel::Snapshot {
    settingsedit::Session session;
    std::array<Value,settingsedit::FIELDS> running;
    std::array<uint64_t,settingsedit::FIELDS> inputs;
    bool reading{false},restart{false},notice{false},redownload{false};
    uint64_t redownload_id{0},finished_save{0},rejection{0};
};
struct SettingsEditorModel::SharedState {
    std::mutex mutex;
    std::shared_ptr<const Snapshot> latest;
    std::atomic_bool disposed{false},drained{false},notice_pending{false};
};
struct SettingsEditorModel::State : std::enable_shared_from_this<State> {
    struct Queues {
        Queues(execution::Executor& executor, execution::Queue queue_kind)
            : core(executor.makeQueue(queue_kind)), utility(executor.makeQueue(execution::Queue::Utility)) {}
        execution::SerialQueue core, utility;
        // A refused outcome dispatch falls back on Core. Serialize that
        // delivery with any new Utility input before touching the state machine.
        std::recursive_mutex state_core;
    };

    State(QString id, Callbacks callbacks, std::shared_ptr<SharedState> shared_state, std::function<void()> notify,
          std::shared_ptr<Queues> worker_queues)
        : session({id.toStdString(), "effective-settings"}, settingsedit::Editor::Mask{}.set()),
          callbacks(std::move(callbacks)), queues(std::move(worker_queues)),
          notify(std::move(notify)), shared_state(std::move(shared_state)) {}

    settingsedit::Session session;
    const Callbacks callbacks;
    const std::shared_ptr<Queues> queues;
    const std::function<void()> notify;
    std::array<Value,settingsedit::FIELDS> running{};
    std::array<uint64_t,settingsedit::FIELDS> inputs{};
    bool initialized{false},reading{false},read_pending{false},disposed{false},redownload{false},allow_redownload{false};
    QString pending_restart,acknowledged_restart;
    std::optional<settingsedit::Save> redownload_attempt;
    uint64_t read_id{0};
    std::optional<effectivesettings::Result> save_result;
    const std::shared_ptr<SharedState> shared_state;
    uint64_t finished_save{0},rejection{0};

    static void acknowledge(const std::shared_ptr<SharedState>& shared_state,
                            const std::function<void()>& disposed,
                            const std::function<void()>& notify)
    {
        shared_state->drained = true;
        if (disposed) disposed();
        notify();
    }

    static void destroy(State* state)
    {
        const auto queues = state->queues;
        const auto dispose = [state, queues] {
            const auto shared_state = state->shared_state;
            const auto disposed = state->callbacks.disposed;
            const auto notify = state->notify;
            delete state;
            // The last State reference accounts for the whole accepted save,
            // including its transfers, even if the editor has been deleted.
            queues->core.close();
            queues->core.whenDrained([queues, shared_state, disposed, notify] {
                queues->utility.close();
                queues->utility.whenDrained([shared_state, disposed, notify] {
                    acknowledge(shared_state, disposed, notify);
                });
            });
        };
        if (!queues->utility.post(dispose)) dispose();
    }

    template <typename Work, typename Done>
    bool submit(Work work, Done done,
                std::function<void(std::exception_ptr)> failed, execution::Queue queue_kind)
    {
        auto task = execution::MakeTask(std::move(work), std::move(done), std::move(failed));
        if (queue_kind == execution::Queue::Utility) {
            return queues->utility.post([queues = queues, task = std::move(task)] {
                std::lock_guard lock{queues->state_core};
                task->execute();
                task->deliver();
            });
        }
        return queues->core.post([queues = queues, task = std::move(task)]() mutable {
            task->execute();
            const auto deliver = [queues, task = std::move(task)] {
                std::lock_guard lock{queues->state_core};
                task->deliver();
            };
            if (!queues->utility.post(deliver)) deliver();
        });
    }

    bool post(std::function<void(State&)> command, std::function<void(std::exception_ptr)> failed = {})
    {
        return submit([self = shared_from_this(), command = std::move(command)] {
            if (self->shared_state->disposed.load()) self->dispose();
            command(*self);
        }, [] {}, std::move(failed), execution::Queue::Utility);
    }
    QString restartSet()const {
        QString result;
        if(!initialized)return result;
        for(const auto& field:session.snapshot().fields)if(field.applicability==Applicability::Restart&&field.next_start!=running[Index(field.key)])result+=Name(field.key)+QLatin1Char('=')+settingsedit::Session::Format(field.next_start)+QLatin1Char('\n');
        return result;
    }
    void publish(){const auto changes=restartSet();if(changes!=pending_restart){pending_restart=changes;acknowledged_restart={};}auto value=std::make_shared<const Snapshot>(Snapshot{session,running,inputs,reading,!changes.isEmpty(),!changes.isEmpty()&&acknowledged_restart!=changes,redownload,redownload_attempt?redownload_attempt->attempt.attempt_id:0,finished_save,rejection});{std::lock_guard lock{shared_state->mutex};shared_state->latest=std::move(value);}notify();}
    void observe(effectivesettings::Snapshot value){if(!initialized&&value.ready){for(const auto& field:value.fields)if(Index(field.key)<settingsedit::FIELDS)running[Index(field.key)]=field.effective;initialized=true;}session.observe(std::move(value));}
    void read(std::function<void(bool)> owner={}){
        const auto finished=[&owner](bool result){if(owner)owner(result);};
        if(disposed){finished(false);return;}
        const auto phase=session.editor().phase();
        if(reading||phase==persistentedit::Phase::Checking||phase==persistentedit::Phase::Saving){read_pending=true;finished(false);return;}
        if(phase==persistentedit::Phase::Uncertain||phase==persistentedit::Phase::Closed||read_id==UINT64_MAX){finished(false);return;}
        reading=true;read_pending=false;const auto prompt_id=++read_id;const auto self=shared_from_this();
        const auto complete=[self,prompt_id,owner](effectivesettings::Snapshot value){
            if(prompt_id!=self->read_id){if(owner)owner(false);return;}
            if(self->shared_state->disposed.load())self->dispose();
            self->reading=false;if(!self->disposed)self->observe(std::move(value));
            const bool again=std::exchange(self->read_pending,false);self->publish();
            if(again&&!self->disposed){if(!self->post([owner](State& state){state.read(owner);})&&owner)owner(false);}
            else if(owner)owner(true);
        };
        const auto rejected=[complete](std::exception_ptr){effectivesettings::Snapshot failed;failed.error=Failure();complete(std::move(failed));};
        if(!callbacks.read||!submit(callbacks.read,complete,rejected,execution::Queue::Core)){effectivesettings::Snapshot failed;failed.error=Failure();complete(std::move(failed));}
        publish();
    }
    void save(std::optional<uint64_t> prompt_id,std::function<void(bool)> owner){
        if(disposed||reading){publish();owner(false);return;}
        if(prompt_id&&!session.answerClose(*prompt_id,persistentedit::CloseChoice::Save)){publish();owner(false);return;}
        auto attempt=session.check();if(!attempt){publish();owner(false);return;}attempt->batch.accept_redownload=allow_redownload;
        redownload=false;const auto self=shared_from_this();publish();
        const auto done=[self,attempt=*attempt,owner](Check checked){
            if(self->shared_state->disposed.load())self->dispose();
            self->redownload=checked.validation.requires_redownload;
            self->redownload_attempt=self->redownload?std::make_optional(attempt):std::nullopt;
            if(!self->session.validated(attempt.attempt.attempt_id,checked.valid,checked.error,checked.validation.errors)){self->publish();owner(false);return;}
            self->publish();
            // Keep the immutable accepted attempt in State. Continue after
            // the review callback returns, independently of GUI update.
            const auto prompt_id=attempt.attempt.attempt_id;
            const bool redownload=attempt.batch.accept_redownload;
            const auto rejected=[self,prompt_id,owner](std::exception_ptr error){
                if(!self->session.active()||self->session.active()->attempt.attempt_id!=prompt_id)return;
                const auto accepted=*self->session.active();
                Result result;result.outcome=Outcome::Rejected;result.error=Failure();
                if(error)try{std::rethrow_exception(error);}catch(const execution::NotStarted&){}catch(...){result.outcome=Outcome::Uncertain;}
                self->save_result=result;self->finish(accepted,std::move(result),false,owner);
            };
            if(!self->post([prompt_id,redownload,owner](State& state){state.write(prompt_id,redownload,owner);},rejected))rejected({});
        };
        const auto failed=[done](std::exception_ptr){Check checked;checked.error=Failure();done(std::move(checked));};
        if(!callbacks.review||!submit([review=callbacks.review,attempt=*attempt]{return review(attempt);},done,failed,execution::Queue::Core)){Check checked;checked.error=Failure();done(std::move(checked));}
    }
    void write(uint64_t prompt_id,bool redownload,std::function<void(bool)> owner){
        if(!session.active()||session.active()->attempt.attempt_id!=prompt_id){publish();owner(false);return;}
        auto accepted=*session.active();accepted.batch.accept_redownload=redownload;
        const auto self=shared_from_this();
        const auto written=[self,accepted,owner](Result value){self->save_result=value;self->finish(accepted,std::move(value),false,owner);};
        const auto failed=[written](std::exception_ptr error){Result result;result.outcome=Outcome::Uncertain;result.error=Failure();
            try{std::rethrow_exception(error);}catch(const execution::NotStarted&){result.outcome=Outcome::Rejected;}catch(...){}
            written(std::move(result));};
        if(!callbacks.write||!submit([write=callbacks.write,accepted]{return write(accepted);},written,failed,execution::Queue::Core)){Result result;result.outcome=Outcome::Rejected;result.error=Failure();written(std::move(result));}
    }
    void finish(const settingsedit::Save& attempt,Result result,bool query,std::function<void(bool)> owner={}){
        if(shared_state->disposed.load())dispose();
        if(!(query?session.rechecked(result):session.finished(result,true))){if(owner)owner(false);return;}
        if(result.runtime_confirmed)for(const auto& edit:attempt.batch.edits)if(const auto* field=Find(result.snapshot,edit.key);field&&field->applicability==Applicability::Live)running[Index(edit.key)]=field->next_start;
        allow_redownload=false;
        if(session.needsRefresh()&&!disposed){session.clearRefreshRequest();read_pending=false;read([owner](bool){if(owner)owner(true);});}
        else if(owner)owner(true);
        publish();
    }
    void recheck(){if(!save_result||!session.active()||session.editor().phase()!=persistentedit::Phase::Uncertain){publish();return;}const auto attempt=*session.active();auto value=*save_result;value.snapshot={};finish(attempt,std::move(value),true);}
    void dispose(){if(std::exchange(disposed,true))return;read_pending=false;session.dispose();publish();}

};
SettingsEditorModel::SettingsEditorModel(Callbacks callbacks, QObject* parent)
    : QObject(parent), m_id(QUuid::createUuid().toString(QUuid::WithoutBraces)), m_post(guithread::ReliablePost(std::move(callbacks.post)))
{
    for (size_t i = 0; i < m_entries.size(); ++i) m_entries[i] = new SettingsEntryModel(static_cast<Key>(i), *this);
    m_shared = std::make_shared<SharedState>();
    const auto original_closed = callbacks.disposed;
    const QPointer<SettingsEditorModel> observer{this};
    const auto notify = [shared_state = m_shared, observer, post = m_post] {
        if (shared_state->notice_pending.exchange(true)) return;
        try {
            post([shared_state, observer] {
                shared_state->notice_pending = false;
                if (observer) observer->publish();
            });
        } catch (...) {
            shared_state->notice_pending = false;
            throw;
        }
    };
    if (callbacks.executor) {
        const auto queues = std::make_shared<State::Queues>(*callbacks.executor, callbacks.queue_kind);
        m_owner = std::shared_ptr<State>{new State{m_id, std::move(callbacks), m_shared, notify, queues}, State::destroy};
        m_state = m_owner;
        refresh();
    } else {
        m_immediate_error = tr("The settings editor could not open. Try again.");
        m_stopped = true;
        m_shared->drained = true;
        if (original_closed) original_closed();
        m_post([observer] { if (observer) observer->publish(); });
    }
}
SettingsEditorModel::~SettingsEditorModel(){dispose();}
bool SettingsEditorModel::command(std::function<void(State&)> callback, const QString& name)
{
    const QPointer<SettingsEditorModel> observer{this};
    bool started{false};
    {
        const auto state = m_state.lock();
        started = !m_stopped && state && state->post(std::move(callback));
    }
    if (!observer) return started;
    if (started) { m_immediate_error = {}; return true; }
    m_immediate_error = tr("This settings change could not start. Try again.");
    Q_EMIT changed();
    if (observer) Q_EMIT commandRejected(name, m_immediate_error);
    return false;
}
void SettingsEditorModel::publish(){
    std::shared_ptr<const Snapshot> value;{std::lock_guard lock{m_shared->mutex};value=m_shared->latest;}
    if(value)m_snapshot=std::move(value);
    if(m_snapshot)for(size_t i=0;i<m_inputs.size();++i)if(m_snapshot->inputs[i]>=m_inputs[i].sequence)m_inputs[i].value.reset();
    if(m_snapshot&&m_pending_save&&m_snapshot->finished_save>=m_pending_save){m_pending_save=0;m_immediate_error={};}
    const bool rejected=m_snapshot&&m_snapshot->rejection>m_seen_rejection;if(rejected)m_seen_rejection=m_snapshot->rejection;
    const bool drained=m_stopped&&m_shared->drained.load()&&!m_drained;if(drained)m_drained=true;
    if(hasClosePrompt()){
        const auto prompt_id=closePromptId();
        if(!m_prompt||m_prompt->id()!=prompt_id){
            if(m_prompt)m_prompt->deleteLater();
            m_prompt=new TextEditClosePrompt(prompt_id,this);
            connect(m_prompt,&TextEditClosePrompt::answered,this,[this](const QString& prompt_id,TextEditClosePrompt::Choice choice){answerClose(prompt_id,static_cast<CloseChoice>(choice));});
        }
    }else if(m_prompt){m_prompt->deleteLater();m_prompt=nullptr;}
    const QPointer<SettingsEditorModel> guard{this};for(auto* entry:m_entries){Q_EMIT entry->changed();if(!guard)return;}Q_EMIT changed();if(!guard)return;
    if(rejected){Q_EMIT commandRejected(QStringLiteral("save"),tr("The settings were not saved. Your edits are kept."));if(!guard)return;}
    if(!m_closed_emitted&&phase()==Closed){m_closed_emitted=true;Q_EMIT closed();if(!guard)return;}
    if(drained)Q_EMIT shutdownFinished();
}
QQmlListProperty<SettingsEntryModel> SettingsEditorModel::entries(){return {this,this,nullptr,[](QQmlListProperty<SettingsEntryModel>* list)->qsizetype{return qsizetype(static_cast<SettingsEditorModel*>(list->data)->m_entries.size());},[](QQmlListProperty<SettingsEntryModel>* list,qsizetype index)->SettingsEntryModel*{const auto& entries=static_cast<SettingsEditorModel*>(list->data)->m_entries;return index>=0&&size_t(index)<entries.size()?entries[size_t(index)]:nullptr;},nullptr};}
SettingsEditorModel::Phase SettingsEditorModel::phase()const{return m_stopped&&m_shared->drained.load()?Closed:m_snapshot?static_cast<Phase>(m_snapshot->session.editor().phase()):m_stopped?Closing:Loading;}
bool SettingsEditorModel::fresh()const{return m_snapshot&&m_snapshot->session.fresh()&&!m_snapshot->reading;}
bool SettingsEditorModel::inputPending()const{return std::any_of(m_inputs.begin(),m_inputs.end(),[](const auto& input){return input.value.has_value();});}
bool SettingsEditorModel::dirty()const{return inputPending()||(m_snapshot&&m_snapshot->session.editor().dirty());}
bool SettingsEditorModel::busy()const{return !m_stopped&&(inputPending()||m_pending_save||(m_snapshot&&(m_snapshot->reading||m_snapshot->session.editor().busy())));}
bool SettingsEditorModel::canSave()const{return !m_stopped&&!m_pending_save&&!inputPending()&&fresh()&&m_snapshot->session.canSave();}
bool SettingsEditorModel::canDiscard()const{return !m_stopped&&!m_pending_save&&m_snapshot&&m_snapshot->session.editor().canDiscard();}
QString SettingsEditorModel::error()const{return !m_immediate_error.isEmpty()?m_immediate_error:m_snapshot?m_snapshot->session.error():QString{};}
SettingsSaveResult SettingsEditorModel::saveResult()const{
    SettingsSaveResult result;result.editorId=m_id;
    if(!m_snapshot)return result;
    const auto& saved=m_snapshot->session.result();result.operationId=m_id+QLatin1Char(':')+QString::number(saved.attempt_id);
    result.present=saved.present;result.persisted=saved.persisted;result.outcomeKnown=saved.known;result.actualValues=saved.actual_values;result.error=saved.error;
    if(m_snapshot->session.editor().result())result.outcome=static_cast<SettingsSaveResult::Outcome>(m_snapshot->session.editor().result()->outcome);
    return result;
}
QString SettingsEditorModel::lastSaveId()const{return QString::number(m_snapshot?m_snapshot->session.result().attempt_id:0);}
QString SettingsEditorModel::closePromptId()const{return QString::number(m_snapshot?m_snapshot->session.editor().closePromptId():0);}
bool SettingsEditorModel::hasClosePrompt()const{return m_snapshot&&m_snapshot->session.editor().hasClosePrompt();}
bool SettingsEditorModel::lastSavePresent()const{return m_snapshot&&m_snapshot->session.result().present;}
bool SettingsEditorModel::lastSavePersisted()const{return m_snapshot&&m_snapshot->session.result().persisted;}
bool SettingsEditorModel::lastSaveKnown()const{return m_snapshot&&m_snapshot->session.result().known;}
bool SettingsEditorModel::restartRequired()const{return m_snapshot&&m_snapshot->restart;}
bool SettingsEditorModel::restartNoticeVisible()const{return m_snapshot&&m_snapshot->notice;}
QString SettingsEditorModel::restartExplanation()const{return tr("Saved settings differ from this process's startup configuration. Restart Bitcoin Core to apply them. Acknowledging this notice does not apply the settings.");}
bool SettingsEditorModel::redownloadWarning()const{return m_snapshot&&m_snapshot->redownload;}
SettingsEntryModel* SettingsEditorModel::entry(const QString& key)const{for(auto* item:m_entries)if(item->key()==key)return item;return nullptr;}
const Field* SettingsEditorModel::field(Key key)const{return m_snapshot?Find(m_snapshot->session.snapshot(),key):nullptr;}
void SettingsEditorModel::save(){saveCommand();}
void SettingsEditorModel::saveCommand(std::optional<uint64_t> prompt_id)
{
    const QPointer<SettingsEditorModel> observer{this};
    if (m_pending_save) {
        Q_EMIT commandRejected(QStringLiteral("save"), tr("The settings are still being saved."));
        return;
    }
    bool started{false};
    if (!m_stopped && m_next_save != UINT64_MAX) {
        const auto state = m_state.lock();
        if (state) {
            const auto request = ++m_next_save;
            m_pending_save = request;
            started = state->post([prompt_id, request](State& owner) {
                const auto self = owner.shared_from_this();
                owner.save(prompt_id, [self, request](bool okay) {
                    self->finished_save = std::max(self->finished_save, request);
                    if (!okay && self->rejection != UINT64_MAX) ++self->rejection;
                    self->publish();
                });
            });
        }
    }
    if (!observer) return;
    if (started) { m_immediate_error = {}; Q_EMIT changed(); return; }
    m_pending_save = 0;
    m_immediate_error = tr("The settings could not be saved. Try again.");
    Q_EMIT changed();
    if (observer) Q_EMIT commandRejected(QStringLiteral("save"), m_immediate_error);
}
void SettingsEditorModel::discard(){command([](State& state){state.session.discard();state.allow_redownload=false;state.redownload=false;state.redownload_attempt.reset();state.publish();},QStringLiteral("discard"));}
void SettingsEditorModel::refresh(){command([](State& state){state.read();},QStringLiteral("refresh"));}
void SettingsEditorModel::recheck(){command([](State& state){state.recheck();},QStringLiteral("recheck"));}
void SettingsEditorModel::requestClose(){command([](State& state){state.session.requestClose();state.publish();},QStringLiteral("close"));}
void SettingsEditorModel::answerClose(const QString& prompt_id,CloseChoice choice){bool okay{false};const auto number=prompt_id.toULongLong(&okay);if(!okay||choice<Save||choice>KeepEditing)return;if(choice==Save){saveCommand(number);return;}command([number,choice](State& state){state.session.answerClose(number,static_cast<persistentedit::CloseChoice>(choice));state.publish();},QStringLiteral("close"));}
void SettingsEditorModel::acknowledgeRestart(){command([](State& state){state.acknowledged_restart=state.restartSet();state.publish();},QStringLiteral("acknowledge"));}
void SettingsEditorModel::setPruneMode(PruneMode mode){if(mode<Disabled||mode>Automatic)return;command([mode](State& state){int64_t value=mode==Disabled?0:mode==Manual?1:550;if(mode==Automatic){const auto& cell=state.session.editor().draft()[Index(Key::Prune)];const auto* current=std::get_if<int64_t>(&cell.value);const auto* memory=cell.remembered?std::get_if<int64_t>(&*cell.remembered):nullptr;if(current&&*current>=550)value=*current;else if(memory&&*memory>=550)value=*memory;}state.session.useValue(Key::Prune,value);state.allow_redownload=false;state.redownload=false;state.redownload_attempt.reset();state.publish();},QStringLiteral("prune"));}
void SettingsEditorModel::confirmRedownload(){
    if(!m_snapshot)return;
    const auto number=m_snapshot->redownload_id;
    command([number](State& state){
        bool current=state.redownload_attempt&&state.redownload_attempt->attempt.attempt_id==number&&state.redownload_attempt->original.revision==state.session.snapshot().revision;
        for(size_t i=0;i<settingsedit::FIELDS&&current;++i)current=state.redownload_attempt->inputs[i]==state.session.input(static_cast<Key>(i));
        if(current){state.allow_redownload=true;state.session.clearFieldError(Key::Prune);}
        state.publish();
    },QStringLiteral("confirm"));
}
void SettingsEditorModel::close(){dispose();}
void SettingsEditorModel::dispose(std::function<void()> done){
    if(done){if(m_drained)m_post(std::move(done));else connect(this,&SettingsEditorModel::shutdownFinished,this,std::move(done));}
    if(std::exchange(m_stopped,true)){if(m_shared->drained.load()&&!m_drained)publish();return;}
    m_shared->disposed.store(true);
    {const auto state=m_state.lock();if(state)state->post([](State& owner){owner.dispose();});}
    m_owner.reset();
    const QPointer<SettingsEditorModel> observer{this};Q_EMIT changed();if(observer&&m_shared->drained.load())publish();
}
void SettingsEditorModel::editInput(Key key,std::variant<bool,QString> value){
    const QPointer<SettingsEditorModel> guard{this};
    if(m_next_input==UINT64_MAX){Q_EMIT commandRejected(QStringLiteral("edit"),tr("This setting could not be updated. Try again."));return;}
    const auto request=++m_next_input;
    const bool started=command([key,value,request](State& state){
        if(const auto* boolean=std::get_if<bool>(&value))state.session.editBoolean(key,*boolean);
        else state.session.editText(key,std::get<QString>(value));
        state.inputs[Index(key)]=std::max(state.inputs[Index(key)],request);
        state.allow_redownload=false;state.redownload=false;state.redownload_attempt.reset();state.publish();
    },QStringLiteral("edit"));
    if(!guard)return;
    if(!started){Q_EMIT m_entries[Index(key)]->changed();return;}
    m_inputs[Index(key)]={request,std::move(value)};
    Q_EMIT m_entries[Index(key)]->changed();if(guard)Q_EMIT changed();
}
void SettingsEditorModel::editBoolean(Key key,bool value){editInput(key,value);}
void SettingsEditorModel::editText(Key key,QString text){editInput(key,text.left(32769));}
void SettingsEditorModel::useConfiguration(Key key){command([key](State& state){state.session.useConfiguration(key);state.allow_redownload=false;state.redownload=false;state.redownload_attempt.reset();state.publish();},QStringLiteral("reset"));}
void SettingsEditorModel::resolve(Key key,bool keep){command([key,keep](State& state){state.session.resolve(key,keep);state.publish();},QStringLiteral("resolve"));}
SettingsEntryModel::SettingsEntryModel(Key key,SettingsEditorModel& editor):QObject(&editor),m_key(key),m_editor(editor){}
QString SettingsEntryModel::key()const{return Name(m_key);}
bool SettingsEntryModel::editable()const{const auto* field=m_editor.field(m_key);return !m_editor.m_stopped&&field&&field->editable;}
bool SettingsEntryModel::booleanValue()const{const auto& pending=m_editor.m_inputs[Index(m_key)].value;if(pending)if(const auto* value=std::get_if<bool>(&*pending))return *value;if(!m_editor.m_snapshot)return false;const auto* value=std::get_if<bool>(&m_editor.m_snapshot->session.editor().draft()[Index(m_key)].value);return value&&*value;}
QString SettingsEntryModel::text()const{const auto& pending=m_editor.m_inputs[Index(m_key)].value;if(pending)if(const auto* value=std::get_if<QString>(&*pending))return *value;return m_editor.m_snapshot?m_editor.m_snapshot->session.literal(m_key):QString{};}
QString SettingsEntryModel::committedText()const{return m_editor.m_snapshot?settingsedit::Session::Format(m_editor.m_snapshot->session.editor().base()[Index(m_key)].value):QString{};}
QString SettingsEntryModel::effectiveText()const{const auto* field=m_editor.field(m_key);return field?settingsedit::Session::Format(m_editor.m_snapshot->running[Index(m_key)]):QString{};}
QString SettingsEntryModel::nextStartText()const{const auto* field=m_editor.field(m_key);return field?settingsedit::Session::Format(field->next_start):QString{};}
QString SettingsEntryModel::source()const{const auto* field=m_editor.field(m_key);return field?SourceLabel(field->source):QString{};}
QString SettingsEntryModel::information()const{const auto* field=m_editor.field(m_key);return field?field->information:QString{};}
QString SettingsEntryModel::error()const{return m_editor.m_snapshot?m_editor.m_snapshot->session.fieldError(m_key):QString{};}
bool SettingsEntryModel::dirty()const{return m_editor.m_snapshot&&m_editor.m_snapshot->session.editor().dirtyFields()[Index(m_key)];}
bool SettingsEntryModel::conflict()const{return m_editor.m_snapshot&&m_editor.m_snapshot->session.editor().conflicts()[Index(m_key)];}
bool SettingsEntryModel::overridden()const{return m_editor.m_snapshot&&m_editor.m_snapshot->session.editor().draft()[Index(m_key)].intent==Intent::ExplicitOverride;}
void SettingsEntryModel::editBoolean(bool value){m_editor.editBoolean(m_key,value);}
void SettingsEntryModel::editText(const QString& text){m_editor.editText(m_key,text);}
void SettingsEntryModel::useConfiguration(){m_editor.useConfiguration(m_key);}
void SettingsEntryModel::resolve(bool keep){m_editor.resolve(m_key,keep);}

SettingsEntryModel::InputKind SettingsEntryModel::kind()const{return static_cast<InputKind>(Type(m_key));}
QString SettingsEntryModel::section()const{switch(m_key){case Key::Listen:case Key::Natpmp:case Key::Server:case Key::Proxy:case Key::Onion:return QStringLiteral("connection");case Key::Prune:case Key::Dbcache:case Key::Threads:return QStringLiteral("storage");case Key::Mempool:return QStringLiteral("mempool");case Key::Signer:return QStringLiteral("external-signer");}return {};}
QString SettingsEntryModel::title()const{switch(m_key){case Key::Listen:return tr("Allow incoming connections");case Key::Natpmp:return tr("Map port using NAT-PMP");case Key::Server:return tr("Enable RPC server");case Key::Prune:return tr("Block storage target (MiB; 0 disables, 1 is manual)");case Key::Proxy:return tr("Default SOCKS5 proxy (empty disables)");case Key::Onion:return tr("Tor SOCKS5 proxy (empty inherits; 0 disables)");case Key::Dbcache:return tr("Database cache (MiB)");case Key::Threads:return tr("Script verification threads (0 automatic)");case Key::Mempool:return tr("Mempool size (MB; 0 is unlimited)");case Key::Signer:return tr("External signer command");}return {};}
