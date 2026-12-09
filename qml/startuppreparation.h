// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_STARTUPPREPARATION_H
#define BITCOIN_QML_STARTUPPREPARATION_H

#include <qml/desktoprequesttransport.h>
#include <qml/onboarding_settings.h>
#include <qml/startupdiagnostics.h>
#include <qml/snapshotquery.h>

#include <functional>
#include <memory>
#include <optional>

namespace execution { class Executor; }

namespace startup::preparation {
namespace transport = desktoprequest::transport;
struct Profile {
    QString directory, network;
    bool operator==(const Profile&) const = default;
};
enum class Status { Ready, Forwarded, Failed, Uncertain };
// Full saved-profile context belongs on Domain/Native, never a QML model.
// A caller retains Native backing for an input rejected as duplicate/closed.
struct Context { std::optional<QmlOnboardingSettings::ProfileResult> saved_profile; };
struct Result {
    Status status{Status::Failed};
    std::optional<Profile> profile;
    std::optional<transport::StartResult> transport;
    std::optional<startup::PreparationOutcome> native;
    bool native_started{false}, closing{false}, endpoint_closed{false};
    // Known cancellation before Native preparation entered, independent of a
    // later close accompanying a real failure or an uncertain Native outcome.
    bool cancelled{false};
    QString error;
    std::optional<QmlOnboardingSettings::ProfileResult> saved_profile;
};
using CompleteTransport = std::function<void(transport::StartResult)>;
using Done = std::function<void()>;
// Full results contain native saved-profile recovery ownership. Both
// snapshots are allocated before effects and destroyed on a worker. Release
// them before global drain. GUI bridges copy bounded scalar details.
using CompleteResult = std::function<void(std::shared_ptr<const Result>)>;
struct Callbacks {
    std::function<Profile()> read_profile; // Native, read-only.
    std::function<execution::SubmitResult(Profile, CompleteTransport)> start_transport; // Utility.
    std::function<startup::PreparationOutcome(Profile)> prepare_native; // Native, Primary only.
    std::function<execution::SubmitResult(Done)> close_transport; // Utility; done means physical cleanup.
    std::function<bool()> transport_closed; // Worker-safe status check.
};
enum class Phase { Idle, Reading, StartingTransport, Preparing, Closing, CloseBlocked, Completed };
/** One accepted startup intent, with no synchronous Core/Domain waits.
 * Start and close serialize through one bounded input queue, including when
 * onboarding and application shutdown use different threads. Utility consumes
 * accepted input, including transport replies received from other threads.
 * Phase is safe to observe elsewhere. The application retains its callback
 * context on an unaccepted construction/start path.
 * Rejected start has no callback. An accepted start owns one terminal callback,
 * independent of model lifetime; duplicates cannot replay effects. Callbacks must
 * release or invoke accepted callbacks, including on stop.
 *
 * Non-Ready completion waits for physical endpoint cleanup. Ready transfers
 * the endpoint to the application: dropping this model does not stop it. Call
 * close explicitly to stop; a known Ready outcome remains Ready. A rejected
 * stop requires explicit retryCleanup while this recovery owner is retained.
 */
class Service final {
public:
    Service(execution::Executor& executor, Callbacks callbacks);
    ~Service();
    Service(const Service&) = delete;
    Service& operator=(const Service&) = delete;
    execution::SubmitResult start(Context context, CompleteResult completed);
    void close();
    execution::SubmitResult retryCleanup();
    // Register before releasing a shared-executor service. The result
    // follows work, result aliases and callback cleanup.
    void whenDrained(Done done);
    std::shared_ptr<const Result> result() const;
    Phase phase() const;
private:
    struct State;
    struct UpdateRecord;
    execution::SubmitResult postClose(bool retry);
    std::shared_ptr<UpdateRecord> m_update;
    std::shared_ptr<State> m_owner;
};
} // namespace startup::preparation
#endif // BITCOIN_QML_STARTUPPREPARATION_H
