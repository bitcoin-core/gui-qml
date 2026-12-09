// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_NETWORKCOMMAND_H
#define BITCOIN_QML_NETWORKCOMMAND_H

#include <qml/uiservices.h>
#include <qml/snapshotquery.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace networkcommand {
struct Status { bool active{false}; uint64_t generation{0}; };
enum class Outcome { Idle, Pending, Succeeded, Superseded, Rejected, Uncertain, Closed };
enum class Error { None, Unavailable, Rejected, Unknown, Mismatch, Closed };
struct Request {
    uint64_t id{0};
    bool active{false};
    uint64_t base{0}, availability{0};
    bool read_only{false};
};
enum class EffectStatus { Applied, Superseded, NotStarted, Uncertain };
struct Effect {
    uint64_t id{0};
    EffectStatus status{EffectStatus::NotStarted};
    bool attempted{false}, succeeded{false}, own_cutoff{false};
    // own_cutoff means the scalar generations are compatible with only the
    // command's own notice. They do not prove notification origin: independent
    // RPC between the Native boundary and set remains outside an atomic guarantee.
    uint64_t before{0}, after{0}, current{0};
    std::optional<Status> observed_status;
};
struct Snapshot {
    bool active{false}, known{false}, ready{false}, pending{false}, closed{false};
    uint64_t generation{0}, request_id{0}, acknowledged{0}, availability{0};
    Outcome outcome{Outcome::Idle};
    Error error{Error::None};
    // Factual result of the most recently accounted Native effect, including
    // an older effect whose GUI request has since been superseded or closed.
    Effect effect;
};

/** Pure serial Domain decisions. Only status updates change observed activity.
 * A queued GUI successor may cross the first command's own notification, but
 * never a newer external status check. Unknown effects are never replayed.
 */
class Command final
{
public:
    void setAvailable(bool available, uint64_t revision);
    bool observe(Status observed_status);
    void queryUnavailable();
    std::optional<Request> request(Request intent);
    std::optional<Request> finish(Effect effect);
    void close();
    Snapshot snapshot() const;
    const std::optional<Request>& running() const { return m_running; }
    const std::optional<Request>& queued() const { return m_queued; }
private:
    std::optional<Request> start(Request intent);
    bool m_available{false}, m_closed{false};
    uint64_t m_availability{0}, m_request_id{0};
    std::optional<Status> m_observed;
    std::optional<Request> m_running, m_queued;
    Outcome m_outcome{Outcome::Idle};
    Error m_error{Error::None};
    Effect m_effect;
};

struct Callbacks {
    // All three callbacks run on Native. Status must pair the actual value
    // with its generation; Node owns that generation and notification queue.
    std::function<Status()> observe;
    std::function<void(bool)> set_active;
    std::function<uint64_t()> generation;
};

/** Bounded asynchronous service. The model accepts requests and close, Core
 * runs the effects, and Utility reduces outcomes and closes the callbacks.
 */
class Service final
{
public:
    struct Queues {
        std::shared_ptr<execution::SerialQueue> core, utility;
        UiServices::CleanupValue dispose;
    };
    Service(Queues queues, Callbacks callbacks,
            std::function<void()> changed, std::function<void()> drained = {});
    ~Service();
    Service(const Service&) = delete;
    Service& operator=(const Service&) = delete;
    bool request(Request intent);
    bool observe(Status observed_status);
    bool setAvailable(bool available, uint64_t revision);
    Snapshot snapshot() const;
    void dispose();
    void close();
private:
    struct PendingUpdate;
    struct State;
    std::shared_ptr<PendingUpdate> m_update;
    std::shared_ptr<State> m_owner;
    std::weak_ptr<State> m_state;
};
} // namespace networkcommand

#endif // BITCOIN_QML_NETWORKCOMMAND_H
