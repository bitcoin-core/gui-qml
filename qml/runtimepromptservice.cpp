// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/runtimepromptservice.h>
#include <qml/executor.h>
#include <qml/retainedsnapshot.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <utility>
#include <QtGlobal>
#include <limits>
#include <stdexcept>

namespace runtimeprompt {
Continuation::Continuation(std::shared_ptr<const Request> request, std::function<void()> delivered)
    :m_completion{std::move(delivered)},m_request(std::move(request)){}
Continuation::~Continuation(){if(m_request)m_request->answer->cancel();}
Answer Continuation::wait(){return m_request->answer->wait();}
void Continuation::rejected()
{
    m_request->answer->cancel();m_request.reset();m_completion.release();
}
struct Service::UpdateRecord {
    std::mutex mutex;
    Snapshot value;
    size_t owned{0};bool closing{false};
    uint64_t rejected{0};Status rejection{Status::Accepted};
    void refused(Status reason){std::lock_guard lock{mutex};if(rejected!=std::numeric_limits<uint64_t>::max())++rejected;rejection=reason;}
};
struct Service::Impl {
    struct Completion {std::function<void()> done;~Completion(){try{if(done)done();}catch(...){}}};
    Completion completion; // Last destroyed, after every request and callback.
    struct Slot { std::shared_ptr<const Request> request; bool blocking{false}; Id id{0}; std::function<void()> completion; };
    const std::shared_ptr<execution::SerialQueue> utility;
    const std::shared_ptr<UpdateRecord> update_record;
    const std::function<void()> changed;
    Queue queue;
    // Fixed capacity bounds Native incoming before Domain has consumed it.
    std::mutex mutex;
    std::array<Slot,32> slots;
    std::atomic_bool stopping{false};
    std::recursive_mutex state_mutex;
    bool disposed{false};
    Impl(std::shared_ptr<UpdateRecord> output,
          std::function<void()> notify, std::function<void()> done, Limits limits, std::shared_ptr<execution::SerialQueue> utility)
        : completion{std::move(done)}, utility(std::move(utility)), update_record(std::move(output)),
          changed(std::move(notify)), queue(limits) {}
    void publish(Status last = Status::Accepted)
    {
        { std::lock_guard lock{update_record->mutex}; update_record->value={queue.state(),queue.active(),queue.size(),last}; }
        try { if (changed) changed(); } catch (...) {} // The request/answer remains owned.
    }
    bool post(std::function<void()> turn)
    {
        return utility->post(std::move(turn));
    }
    void release(size_t slot,const std::shared_ptr<const Request>& request)
    {
        { std::lock_guard lock{mutex}; if(slots.at(slot).request!=request)return; slots.at(slot)={};
          std::lock_guard output_lock{update_record->mutex};--update_record->owned; }
        if (stopping) closeIfEmpty();
    }
    void closeIfEmpty()
    {
        bool empty;
        { std::lock_guard lock{mutex}; empty=std::all_of(slots.begin(),slots.end(),[](const auto& slot){return !slot.request;}); }
        if (empty && !disposed) { queue.close(); disposed=true; }
    }
    void acknowledged(size_t slot,const std::shared_ptr<const Request>& request)
    {
        std::lock_guard reduce{state_mutex};
        Id id;
        { std::lock_guard lock{mutex}; if(slots.at(slot).request!=request)return; id=slots.at(slot).id; }
        if(stopping)queue.close();
        if(id)queue.delivered(id);
        release(slot,request);publish();
    }
    void intake(size_t slot,const std::shared_ptr<const Request>& request)
    {
        std::lock_guard reduce{state_mutex};
        { std::lock_guard lock{mutex}; if(slots.at(slot).request!=request)return; }
        const auto queued=queue.enqueue(request);
        { std::lock_guard lock{mutex}; slots.at(slot).id=queued.id; }
        if(!queued){
            update_record->refused(queued.status);
            finishNonblocking(slot,request);
        }
        publish(queued.status);
    }
    void command(Id id,int kind,uint32_t button)
    {
        std::lock_guard reduce{state_mutex};
        Status result{Status::InvalidRequest};
        switch(kind){
        case 0:result=queue.visible(id);break;
        case 1:result=queue.answer(id,button);break;
        case 2:result=queue.dismiss(id);break;
        case 3:result=queue.unavailable(id);if(result==Status::NotReady)result=queue.dismiss(id);break;
        }
        // Only blocking Native continuations need a separate return result.
        if(kind && (result==Status::Accepted||result==Status::AlreadyCompleted)){
            std::optional<size_t> slot;
            {std::lock_guard lock{mutex};for(size_t i=0;i<slots.size();++i)if(slots[i].id==id&&!slots[i].blocking)slot=i;}
            if(slot){std::shared_ptr<const Request> request;{std::lock_guard lock{mutex};request=slots[*slot].request;}finishNonblocking(*slot,request);}
        }
        publish(result);
    }
    void finishNonblocking(size_t index,const std::shared_ptr<const Request>& request)
    {
        std::function<void()> completed;
        { std::lock_guard lock{mutex};if(slots[index].request==request&&!slots[index].blocking)completed=std::exchange(slots[index].completion,{});}
        if (completed) completed();
    }
    void closeQueue()
    {
        std::lock_guard reduce{state_mutex};
        queue.close();
        closeIfEmpty();
        publish();
    }
};
Service::Service(Queues queues, std::function<void()> changed,
                 std::function<void()> drained, Limits limits)
    :m_update(std::make_shared<UpdateRecord>())
{
    if (!queues.utility || !queues.dispose)
        throw std::invalid_argument{"Missing runtime prompt execution"};
    m_owner = execution::RetainSnapshot<Impl>(queues.dispose, [&] {
        return std::make_unique<Impl>(m_update, std::move(changed), std::move(drained), limits, std::move(queues.utility));
    });
    m_state = m_owner;
}
Service::~Service(){close();}
bool Service::enqueue(std::shared_ptr<const Request> request,bool blocking,std::shared_ptr<Continuation>& continuation)
{
    const auto state=m_state.lock();
    if(request&&request->answer->result())return false;
    if(!state||state->stopping||!request){if(request)request->answer->cancel();return false;}
    std::optional<size_t> slot;
    {std::lock_guard lock{state->mutex};
     if(std::any_of(state->slots.begin(),state->slots.end(),[&](const auto& entry){return entry.request==request;}))return false;
     if(!state->stopping)for(size_t i=0;i<state->slots.size();++i)if(!state->slots[i].request){slot=i;state->slots[i]={request,blocking,0,{}};{std::lock_guard output_lock{m_update->mutex};++m_update->owned;}break;}}
    if(!slot){request->answer->cancel();m_update->refused(Status::Overflow);try{if(state->changed)state->changed();}catch(...){}return false;}
    bool completion_accepted{false};
    std::function<void()> complete;
    try {
        const auto acknowledge = [state, index = *slot, request] { state->acknowledged(index, request); };
        complete = [state, acknowledge] {
            try { if (state->post(acknowledge)) return; } catch (...) {}
            acknowledge();
        };
        completion_accepted = true;
        if (blocking) {
            continuation = std::make_shared<Continuation>(request, complete);
            complete = {};
        } else {
            std::lock_guard lock{state->mutex};
            if (!state->stopping) state->slots[*slot].completion = std::exchange(complete, {});
        }
        if (!state->stopping && state->post([state, index = *slot, request] { state->intake(index, request); })) return true;
    } catch (...) {}
    m_update->refused(Status::NotReady);
    request->answer->cancel();if(continuation)continuation->rejected();continuation.reset();
    state->finishNonblocking(*slot,request);
    if (complete) complete();
    // An installed completion owns the rollback acknowledgment.
    if(!completion_accepted){std::lock_guard lock{state->mutex};if(state->slots[*slot].request==request){state->slots[*slot]={};std::lock_guard output_lock{m_update->mutex};--m_update->owned;}}
    return false;
}
bool Service::command(Id id,int kind,uint32_t button)
{
    const auto state=m_state.lock();if(!state||state->stopping)return false;
    if(state->post([state,id,kind,button]{state->command(id,kind,button);}))return true;
    std::shared_ptr<const Request> request;std::optional<size_t> slot;
    {std::lock_guard lock{state->mutex};for(size_t i=0;i<state->slots.size();++i)if(state->slots[i].id==id){slot=i;request=state->slots[i].request;break;}}
    if(request){request->answer->cancel();state->finishNonblocking(*slot,request);}
    m_update->refused(Status::NotReady);
    try{if(state->changed)state->changed();}catch(...){}
    return false;
}
bool Service::visible(Id id){return command(id,0);}
bool Service::answer(Id id,uint32_t button){return command(id,1,button);}
bool Service::dismiss(Id id){return command(id,2);}
bool Service::unavailable(Id id){return command(id,3);}
Snapshot Service::snapshot()const{std::lock_guard lock{m_update->mutex};auto value=m_update->value;value.rejected=m_update->rejected;value.rejection=m_update->rejection;value.pending=m_update->owned;if(m_update->closing){value.state=value.pending?State::Stopping:State::Stopped;value.active.reset();}return value;}
void Service::close()
{
    {std::lock_guard lock{m_update->mutex};m_update->closing=true;}
    const auto state=m_state.lock();
    if(state&&!state->stopping.exchange(true)){
        std::array<std::function<void()>,32> completed;
        bool empty{true};
        {std::lock_guard lock{state->mutex};for(size_t i=0;i<state->slots.size();++i)if(state->slots[i].request){
            empty=false;state->slots[i].request->answer->cancel();
            if(!state->slots[i].blocking)completed[i]=std::exchange(state->slots[i].completion,{});
        }}
        // Blocking producers still own their return results after cancellation.
        for (auto& complete : completed) if (complete) complete();
        if (empty) state->post([state] { state->closeQueue(); });
    }
    m_owner.reset();
}

} // namespace runtimeprompt
