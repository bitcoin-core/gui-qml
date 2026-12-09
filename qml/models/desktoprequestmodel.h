// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_MODELS_DESKTOPREQUESTMODEL_H
#define BITCOIN_QML_MODELS_DESKTOPREQUESTMODEL_H
#include <bitcoin-build-config.h> // IWYU pragma: keep
#include <qml/desktoprequestservice.h>
#include <qml/guithread.h>
#include <qml/atomicsharedptr.h>
#include <QObject>
#include <QPointer>
#ifdef ENABLE_WALLET
#include <qml/models/paymentimportoperation.h>
class BitcoinUriModel;
#endif

namespace execution { class Executor; }

/** Cached application shared state. Producers submit owned values to Utility.
 * GUI commands perform only bounded UI transfers. */
class DesktopRequestModel final : public QObject {
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY changed)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY changed)
    Q_PROPERTY(bool canInspect READ canInspect NOTIFY changed)
    Q_PROPERTY(bool canDismiss READ canDismiss NOTIFY changed)
    Q_PROPERTY(bool canRecheck READ canRecheck NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(bool hasPendingRequest READ hasPendingRequest NOTIFY pendingRequestChanged)
    Q_PROPERTY(bool pendingRequestLoading READ pendingRequestLoading NOTIFY pendingRequestChanged)
    Q_PROPERTY(bool canContinue READ canContinue NOTIFY pendingRequestChanged)
    Q_PROPERTY(QString pendingRequestText READ pendingRequestText NOTIFY pendingRequestChanged)
#ifdef ENABLE_WALLET
    Q_PROPERTY(PaymentImportOperation* pendingRequest READ pendingRequest NOTIFY pendingRequestChanged)
#endif
public:
    enum class State { WaitingReady, Ready, Delivering, RecheckingDelivery, Stopping, Stopped, Forwarding };
    Q_ENUM(State)
    DesktopRequestModel(execution::Executor& executor, guithread::Post post, bool wallet_enabled, QObject* parent = nullptr);
    ~DesktopRequestModel() override;
    std::shared_ptr<desktoprequest::Service> service() const { return m_service; }
    State state() const { return static_cast<State>(m_snapshot.phase); }
    int pendingCount() const { return static_cast<int>(m_snapshot.pending); }
    bool canInspect() const { return !m_closed && m_ready && m_wallet_enabled && m_handler && m_snapshot.pending && !m_snapshot.active && !hasPendingRequest()
        && (m_snapshot.phase == desktoprequest::Phase::Ready || m_snapshot.error == desktoprequest::Error::TargetUnavailable); }
    bool canDismiss() const { return !m_closed && !m_snapshot.active && (m_snapshot.pending || m_snapshot.error != desktoprequest::Error::None || !m_incoming_error.isEmpty()); }
    bool canRecheck() const { return m_snapshot.phase == desktoprequest::Phase::RecheckingDelivery; }
    QString error() const;
    bool hasPendingRequest() const;
    bool pendingRequestLoading() const;
    bool canContinue() const;
    QString pendingRequestText() const;
    void installFileOpenHandler();
    void setWalletEnabled(bool enabled);
    void setReady(bool ready);
    void setClosedFlag(std::shared_ptr<const std::atomic_bool> closed) { m_parent_closed->store(std::move(closed)); }
    void close();
    // Worker-safe. Includes the last transport reference and queued results.
    void whenDrained(std::function<void()> done);
#ifdef ENABLE_WALLET
    void setFactory(BitcoinUriModel* factory);
    PaymentImportOperation* pendingRequest() const { return m_inspection; }
    Q_INVOKABLE PaymentImportOperation* takePendingRequest(QObject* receiver);
#endif
    Q_INVOKABLE void closePendingRequest();
    Q_INVOKABLE void inspectNext();
    Q_INVOKABLE void dismiss();
    Q_INVOKABLE void recheck();
Q_SIGNALS:
    void changed();
    void pendingRequestChanged();
    void requestAttention();
protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
private:
    void project(desktoprequest::Snapshot snapshot);
    const guithread::Post m_post;
    const std::shared_ptr<execution::SerialQueue> m_queue;
    bool m_wallet_enabled;
    const std::shared_ptr<std::atomic_bool> m_closed_gate{std::make_shared<std::atomic_bool>(false)};
    const std::shared_ptr<execution::AtomicSharedPtr<const std::atomic_bool>> m_parent_closed{std::make_shared<execution::AtomicSharedPtr<const std::atomic_bool>>()};
    std::shared_ptr<desktoprequest::Service> m_service;
    std::shared_ptr<const desktoprequest::Handler> m_handler;
    desktoprequest::Snapshot m_snapshot;
    uint64_t m_readiness{0};
    uint64_t m_file_sequence{0};
    QString m_incoming_error;
    bool m_ready{false}, m_closed{false};
#ifdef ENABLE_WALLET
    QPointer<PaymentImportOperation> m_inspection;
    std::optional<desktoprequest::DeliveryKey> m_inspection_handle;
#endif
};
#endif // BITCOIN_QML_MODELS_DESKTOPREQUESTMODEL_H
