// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_MODELS_NETWORKMODEL_H
#define BITCOIN_QML_MODELS_NETWORKMODEL_H

#include <qml/networkcommand.h>

#include <QObject>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>

// GUI model: cached getters and narrow scalar incoming; decisions stay Domain.
class NetworkModel final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool known READ known NOTIFY changed)
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    Q_PROPERTY(bool pending READ pending NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(Outcome outcome READ outcome NOTIFY changed)
    Q_PROPERTY(quint64 requestId READ requestId NOTIFY changed)
public:
    enum Outcome { Idle, Pending, Succeeded, Superseded, Rejected, Uncertain, Closed };
    Q_ENUM(Outcome)
    struct Callbacks {
        // post must enqueue on GUI, never invoke its callback inline.
        std::function<void(std::function<void()>)> post;
        std::function<networkcommand::Status()> observe;
        std::function<void(bool)> set_active;
        std::function<uint64_t()> generation;
        networkcommand::Service::Queues queues{};
        std::function<void()> native_drained{};
    };
    explicit NetworkModel(Callbacks callbacks, QObject* parent = nullptr);
    ~NetworkModel() override;
    bool observedActive() const { return m_snapshot.active; }
    bool known() const { return m_snapshot.known; }
    uint64_t observedGeneration() const { return m_snapshot.generation; }
    bool ready() const { return !m_closed && m_available && m_snapshot.ready && m_snapshot.availability == m_availability; }
    bool pending() const { return m_incoming_pending || m_snapshot.pending; }
    QString error() const;
    Outcome outcome() const { return m_outcome; }
    quint64 requestId() const { return m_request_id; }
    bool drained() const { return m_drained; }
    const networkcommand::Effect& effect() const { return m_snapshot.effect; }
    bool requestActive(bool active);
    void observe(bool active, uint64_t generation);
    void setAvailable(bool available);
    void dispose();
    void close();
Q_SIGNALS:
    void changed();
    void shutdownFinished();
private:
    void publish();
    void finishDrain();
    std::unique_ptr<networkcommand::Service> m_service;
    networkcommand::Snapshot m_snapshot;
    networkcommand::Error m_error{networkcommand::Error::None};
    Outcome m_outcome{Idle};
    uint64_t m_request_id{0}, m_availability{0}, m_status_input{0};
    bool m_incoming_pending{false}, m_available{false}, m_closed{false}, m_drained{false};
};

#endif // BITCOIN_QML_MODELS_NETWORKMODEL_H
