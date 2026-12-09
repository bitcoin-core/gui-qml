// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_WALLETLIFECYCLESTATE_H
#define BITCOIN_QML_WALLETLIFECYCLESTATE_H

#include <optional>

namespace walletlifecycle {
enum class Phase { Registering, Active, Failed, Closing, Closed };
enum class Event { Registered, RegistrationFailed, Notification, Close, CleanupFinished };
enum class UpdateKind { Ready, Changed, Failed, Closed, InitialLoad };
enum class FailureReason { None, Backend, QueueFull };
struct Update { UpdateKind kind; bool cleanup_failed{false}; FailureReason reason{FailureReason::None}; };

class State
{
public:
    std::optional<UpdateKind> apply(Event event);
    Phase phase() const { return m_phase; }
private:
    Phase m_phase{Phase::Registering};
};
} // namespace walletlifecycle

#endif // BITCOIN_QML_WALLETLIFECYCLESTATE_H
