// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_RUNTIMEPROMPTSERVICE_H
#define BITCOIN_QML_RUNTIMEPROMPTSERVICE_H
#include <qml/uiservices.h>
#include <qml/runtimeprompt.h>
#include <functional>

namespace runtimeprompt {
struct Snapshot {
    State state{State::Idle};
    std::shared_ptr<const Prompt> active;
    size_t pending{0};
    Status last{Status::Accepted};
    uint64_t rejected{0};
    Status rejection{Status::Accepted};
};
class Continuation final {
public:
    Continuation(std::shared_ptr<const Request> request, std::function<void()> delivered);
    ~Continuation();
    Continuation(const Continuation&)=delete;
    Continuation& operator=(const Continuation&)=delete;
    Answer wait();
private:
    friend class Service;
    void rejected();
    struct Completion {
        std::function<void()> delivered;
        void release(){if(const auto done=std::exchange(delivered,{}))done();}
        ~Completion(){release();}
    };
    Completion m_completion;
    std::shared_ptr<const Request> m_request;

};
class Service final {
public:
    struct Queues {
        std::shared_ptr<execution::SerialQueue> utility;
        UiServices::CleanupValue dispose;
    };
    Service(Queues queues, std::function<void()> changed,
            std::function<void()> drained = {}, Limits limits = {});
    ~Service();
    bool enqueue(std::shared_ptr<const Request> request, bool blocking,
                 std::shared_ptr<Continuation>& continuation);
    bool visible(Id id);
    bool answer(Id id, uint32_t button);
    bool dismiss(Id id);
    bool unavailable(Id id);
    Snapshot snapshot() const;
    void close();
private:
    struct UpdateRecord;
    struct Impl;
    bool command(Id id, int kind, uint32_t button = 0);
    std::shared_ptr<UpdateRecord> m_update;
    std::shared_ptr<Impl> m_owner;
    std::weak_ptr<Impl> m_state;
};
} // namespace runtimeprompt
#endif // BITCOIN_QML_RUNTIMEPROMPTSERVICE_H
