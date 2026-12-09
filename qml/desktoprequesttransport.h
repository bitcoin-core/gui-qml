// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_DESKTOPREQUESTTRANSPORT_H
#define BITCOIN_QML_DESKTOPREQUESTTRANSPORT_H

#include <qml/atomicsharedptr.h>
#include <qml/desktoprequestservice.h>

#include <chrono>
#include <functional>
#include <memory>
#include <vector>

class DesktopRequestTransportTests;

namespace desktoprequest::transport {
enum class StartStatus { Primary, Forwarded, Rejected, Unknown };
struct StartResult {
    StartStatus status{StartStatus::Rejected};
    QString error;
    std::vector<DeliveryResult> receipts;
    std::vector<QString> producer_keys{};
};
enum class ProbeStatus { Missing, Forwarded, Rejected, Unknown };
struct ProbeResult {
    ProbeStatus status{ProbeStatus::Rejected};
    // Exact existing transfer DTO for the startup result/trace. A probe never
    // returns Primary. Missing carries no start or transfer results.
    StartResult transfer{};
};
struct Limits {
    using Time = std::chrono::steady_clock::time_point;
    std::function<Time()> now{std::chrono::steady_clock::now};
    std::chrono::milliseconds startup{5000}, connect{1000}, acknowledge{2500}, query{1500}, client{3000}, slice{10};
};

class Service final {
public:
    static std::shared_ptr<Service> Create(std::shared_ptr<desktoprequest::Service> owner, Limits limits = {});
    ~Service();
    execution::SubmitResult probeExisting(QString profile_directory, QString network, const std::vector<Input>& inputs,
                                       std::function<void(ProbeResult)> completed);
    execution::SubmitResult start(QString profile_directory, QString network, std::vector<Input> inputs,
                               std::function<void(StartResult)> completed);
    // Synchronous start boundary only; no signals, I/O or drain work.
    void close();
    // Acceptance means stop was requested. closed is delivered only after
    // Native sockets/server/lock are physically gone. Destruction also stops.
    execution::SubmitResult stop(std::function<void()> disposed = {});
    bool disposed() const;
private:
    friend class ::DesktopRequestTransportTests;
    struct State;
    struct Flags;
    explicit Service(std::shared_ptr<State> state);
    bool post(std::function<void()> work) const;
    execution::SubmitResult begin(QString directory, QString network, std::vector<Input> inputs, bool existing_only,
                               std::function<void(StartResult)> completed, std::function<void()> missing);
    execution::AtomicSharedPtr<State> m_state;
    const std::shared_ptr<Flags> m_flags;
};
} // namespace desktoprequest::transport
#endif // BITCOIN_QML_DESKTOPREQUESTTRANSPORT_H
