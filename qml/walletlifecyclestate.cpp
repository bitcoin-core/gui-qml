// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/walletlifecyclestate.h>

namespace walletlifecycle {
std::optional<UpdateKind> State::apply(Event event)
{
    switch (event) {
    case Event::Registered:
        if (m_phase != Phase::Registering) return {};
        m_phase = Phase::Active;
        return UpdateKind::Ready;
    case Event::RegistrationFailed:
        if (m_phase != Phase::Registering && m_phase != Phase::Active) return {};
        m_phase = Phase::Failed;
        return UpdateKind::Failed;
    case Event::Notification:
        if (m_phase == Phase::Active) return UpdateKind::Changed;
        return {};
    case Event::Close:
        if (m_phase != Phase::Closed) m_phase = Phase::Closing;
        return {};
    case Event::CleanupFinished:
        if (m_phase != Phase::Closing) return {};
        m_phase = Phase::Closed;
        return UpdateKind::Closed;
    }
    return {};
}
} // namespace walletlifecycle
