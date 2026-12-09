// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_DESKTOPREQUESTSERVICE_H
#define BITCOIN_QML_DESKTOPREQUESTSERVICE_H

#include <qml/desktoprequest.h>
#include <qml/execution.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>

namespace execution { class SerialQueue; }

namespace desktoprequest {
enum class Knowledge { Accepted, NotAccepted, Unknown };
struct InspectionResult {
    Knowledge knowledge{Knowledge::Unknown};
    uint64_t inspection{0};
};
/** One registered inspection receiver. Both methods retain/query the exact
 * key before acknowledging; query never creates another Source owner. */
struct Handler {
    uint64_t identity{0};
    using Completed = std::function<void(InspectionResult)>;
    std::function<execution::SubmitResult(Delivery, Completed)> inspect;
    std::function<execution::SubmitResult(DeliveryKey, Completed)> query;
    // Revoke unused UI. Accepted Source/child effects keep their
    // own outcomes; this is not a rollback or cancellation acknowledgment.
    std::function<void(DeliveryKey)> dispose;
};
struct Services {
    using Time = std::chrono::steady_clock::time_point;
    std::function<Time()> now{std::chrono::steady_clock::now};
    std::function<void(std::chrono::milliseconds, std::function<void()>)> wake;
    std::chrono::milliseconds ack_timeout{250};
    // The backend finalizes a terminal parent before GUI phase update.
    std::function<bool()> available{};
};

class Service final : public std::enable_shared_from_this<Service> {
public:
    using Notify = std::function<void(Snapshot)>;
    static std::shared_ptr<Service> Create(Services services, Notify notify,
                                         std::shared_ptr<execution::SerialQueue> queue);
    execution::SubmitResult acceptWork(std::vector<Input> inputs, std::function<void(Acceptance)> done);
    execution::SubmitResult prepareForwarding(std::vector<Input> arguments, std::function<void(ForwardingSnapshot)> done);
    execution::SubmitResult readiness(uint64_t revision, bool ready);
    execution::SubmitResult review(std::shared_ptr<const Handler> output_handler);
    execution::SubmitResult registerReceiver(std::shared_ptr<const Handler> output_handler);
    execution::SubmitResult releaseDisplay(DeliveryKey key);
    execution::SubmitResult recheck();
    execution::SubmitResult dismiss();
    execution::SubmitResult lookup(QString producer_key, std::function<void(std::optional<DeliveryResult>)> done);
    execution::SubmitResult stop();
    execution::SubmitResult tick();
private:
    struct State;
    struct ReplyCell;
    enum class ReplyKind { Inspect, Query };
    Service(Services services, std::shared_ptr<State> state, Notify notify, std::shared_ptr<execution::SerialQueue> queue);
    bool post(std::function<void()> decision, bool must_deliver = false);
    execution::SubmitResult submit(std::function<void()> decision);
    std::shared_ptr<ReplyCell> reserve(ReplyKind kind, DeliveryKey key);
    void received(uint64_t reply, ReplyKind kind, DeliveryKey key, InspectionResult result);
    bool reserveDisplay(DeliveryKey key);
    void displayReleased(DeliveryKey key);
    void stopped();
    void query();
    void deliver(std::shared_ptr<const Handler> output_handler);
    void pump();
    void disposeObsolete();
    void wake();
    void publish();
    const Services m_services;
    const std::shared_ptr<execution::SerialQueue> m_queue;
    const std::shared_ptr<State> m_state;
    const Notify m_notify;
    const std::shared_ptr<std::atomic_bool> m_closed{std::make_shared<std::atomic_bool>(false)};
    // Orders start with the forwarding boundary. Test dispatch can run inline.
    std::recursive_mutex m_start_mutex;
    std::recursive_mutex m_decision_mutex;
    std::atomic_bool m_forwarding_closed{false};
    std::mutex m_display_mutex;
    std::optional<DeliveryKey> m_display_release;
};
} // namespace desktoprequest
#endif // BITCOIN_QML_DESKTOPREQUESTSERVICE_H
