// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_TASKLEDGER_H
#define BITCOIN_QML_TASKLEDGER_H
#include <qml/executor.h>
#include <qml/execution.h>
#include <qml/guithread.h>
#include <QObject>
#include <QPointer>
#include <map>
#include <atomic>
#include <cassert>
#include <limits>
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>
namespace execution {
class TaskLedger final : public QObject
{
    struct Ledger {
        std::mutex mutex;
        size_t pending{0}; bool closed{false}, notified{false};
        std::function<void()> drained;
        bool begin() { std::lock_guard lock{mutex}; if(closed)return false; ++pending; return true; }
        void finish() { {std::lock_guard lock{mutex}; --pending;} notify(); }
        void close(std::function<void()> callback) { {std::lock_guard lock{mutex};closed=true;if(callback)drained=std::move(callback);} notify(); }
        void notify() {
            std::function<void()> callback;
            {std::lock_guard lock{mutex}; if(!closed||pending||notified||!drained)return;notified=true;callback=std::exchange(drained,{});}
            try {callback();} catch (...) {
                std::lock_guard lock{mutex};notified=false;drained=std::move(callback);
            }
        }
    };
    struct Queues : std::enable_shared_from_this<Queues> {
        Queues(Executor& executor, Queue queue_kind)
            : core(executor.makeQueue(queue_kind)), outcomes(executor.makeQueue(Queue::Utility)) {}
        bool submit(Queue queue_kind, std::shared_ptr<Task> task)
        {
            const auto self = shared_from_this();
            if (queue_kind == Queue::Domain) {
                return outcomes.post([self, task = std::move(task)] {
                    std::lock_guard lock{self->utility_mutex};
                    task->execute();
                    task->deliver();
                });
            }
            return core.post([self, task = std::move(task)]() mutable {
                task->execute();
                const auto deliver = [self, task = std::move(task)] {
                    std::lock_guard lock{self->utility_mutex};
                    task->deliver();
                };
                // A rejected dispatch still settles the effect. Serialize
                // that delivery with any task accepted on Utility meanwhile.
                if (!self->outcomes.post(deliver)) deliver();
            });
        }
        void close()
        {
            core.close();
            core.whenDrained([self = shared_from_this()] { self->outcomes.close(); });
        }
        SerialQueue core, outcomes;
        std::recursive_mutex utility_mutex;
    };
    struct Operation { virtual ~Operation()=default; virtual void publish()=0; };
    template<typename Value,typename Done,typename Failed> struct Result final : Operation {
        struct Packet { std::optional<Value> value; std::exception_ptr error; };
        std::shared_ptr<Packet> packet; Done done; Failed failed;
        Result(std::shared_ptr<Packet> value,Done completion,Failed error) : packet(std::move(value)),done(std::move(completion)),failed(std::move(error)) {}
        void publish() override { if(packet->error)failed(packet->error);else done(std::as_const(*packet->value)); }
    };
public:
    explicit TaskLedger(Executor& executor, guithread::Post post = {}, Queue queue_kind = Queue::Core)
        : m_post(guithread::ReliablePost(std::move(post))), m_ledger(std::make_shared<Ledger>()),
          m_queues(std::make_shared<Queues>(executor, queue_kind)) {}
    ~TaskLedger() override { close(); }

    using QueuePost = std::function<bool(Queue, std::shared_ptr<Task>)>;
    QueuePost queuePost() const
    {
        return [queues = m_queues](Queue queue_kind, std::shared_ptr<Task> task) {
            return queues->submit(queue_kind, std::move(task));
        };
    }
    template<typename Work,typename Done,typename Failed>
    bool submit(Work work,Done done,Failed failed,Queue queue_kind=Queue::Core) {
        using Value=std::invoke_result_t<Work>;
        using Pending=Result<Value,Done,Failed>;
        const auto queues = m_queues;
        using Packet = typename Pending::Packet;
        auto packet = std::make_shared<Packet>();
        if(!m_ledger->begin()) { failed(std::make_exception_ptr(NotStarted{NotStarted::Cause::Transport}));return false; }
        const auto id=++m_next;
        m_operations.emplace(id,std::make_shared<Pending>(packet,std::move(done),std::move(failed)));
        const QPointer<TaskLedger> observer{this}; const auto ledger=m_ledger;
        const auto complete=[ledger,observer,id,post=m_post] {
            ledger->finish();
            try {post([observer,id] {if(observer)observer->publish(id);});} catch (...) {
                // The retained operation still owns the actual outcome. Quiet
                // close releases it independently of UI availability.
            }
        };
        auto task = MakeTask([packet, work = std::move(work)]() mutable { packet->value = work(); },
            complete, [packet, complete](std::exception_ptr error) { packet->error = error; complete(); });
        const bool submitted = queues->submit(queue_kind, std::move(task));
        if (!submitted) {
            packet->error = std::make_exception_ptr(NotStarted{NotStarted::Cause::Transport});
            complete();
        }
        return submitted;
    }
    template<typename Value,typename Starter,typename Done,typename Failed>
    bool submitAsync(Starter starter,Done done,Failed failed) {
        using Pending=Result<Value,Done,Failed>;
        using Packet = typename Pending::Packet;
        auto packet = std::make_shared<Packet>();
        if(!m_ledger->begin()){failed(std::make_exception_ptr(NotStarted{NotStarted::Cause::Transport}));return false;}
        const auto id=++m_next;const QPointer<TaskLedger> observer{this};const auto ledger=m_ledger;
        m_operations.emplace(id,std::make_shared<Pending>(packet,std::move(done),std::move(failed)));
        const auto completed=std::make_shared<std::atomic<bool>>(false);
        const auto complete=[packet,completed,ledger,observer,id,post=m_post](std::optional<Value> value,std::exception_ptr error) {
            if(completed->exchange(true))return;
            packet->value=std::move(value);packet->error=error;ledger->finish();
            try{post([observer,id]{if(observer)observer->publish(id);});}catch(...){}
        };
        try{
            const bool started=bool(starter([complete](Value value){complete(std::move(value),{});},[complete](std::exception_ptr error){complete({},error);}));
            if(!started)complete({},std::make_exception_ptr(NotStarted{NotStarted::Cause::Transport}));
            return started;
        }catch(...){complete({},std::current_exception());return false;}
    }
    void close(std::function<void()> drained = {})
    {
        m_operations.clear();
        const auto queues = m_queues;
        const auto post = m_post;
        if (!std::exchange(m_queues_closing, true)) m_ledger->close([queues] { queues->close(); });
        if (drained) whenQueuesDrained([post, drained = std::move(drained)] { post(drained); });
    }

    // A standalone executor owner can join after queue drain even if GUI
    // update is still held.
    void whenQueuesDrained(std::function<void()> done)
    {
        m_queues->outcomes.whenDrained(std::move(done));
    }
private:
    void publish(uint64_t id) {
        const auto found=m_operations.find(id);if(found==m_operations.end())return;
        const auto operation=std::move(found->second);m_operations.erase(found);operation->publish();
    }
    const guithread::Post m_post;
    std::shared_ptr<Ledger> m_ledger;
    const std::shared_ptr<Queues> m_queues;
    bool m_queues_closing{false};
    std::map<uint64_t,std::shared_ptr<Operation>> m_operations;
    uint64_t m_next{0};
};
} // namespace execution
#endif // BITCOIN_QML_TASKLEDGER_H
