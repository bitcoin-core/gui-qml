// Copyright (c) 2014-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_INITEXECUTOR_H
#define BITCOIN_QML_INITEXECUTOR_H

#include <interfaces/node.h>
#include <qml/asynctask.h>
#include <qml/nodesession.h>

#include <exception>
#include <functional>
#include <memory>

#include <QObject>

QT_BEGIN_NAMESPACE
class QString;
QT_END_NAMESPACE

namespace interfaces {
class Handler;
}

/** Runs app initialization and shutdown work off the GUI thread. */
class QmlInitExecutor : public QObject
{
    Q_OBJECT
public:
    using SubscriptionFactory = std::function<std::unique_ptr<interfaces::Handler>()>;

    explicit QmlInitExecutor(NodeSession& session, SubscriptionFactory subscribe = {});
    ~QmlInitExecutor() override;

public Q_SLOTS:
    void initialize();
    void interrupt();
    void shutdown();

Q_SIGNALS:
    void initializeResult(bool success, interfaces::BlockAndHeaderTipInfo tip_info,
                          bool initial_block_download, bool shutdown_requested);
    void interruptResult();
    void shutdownResult();
    void runawayException(const QString& message);

private:
    void handleRunawayException(std::exception_ptr error);
    void finishShutdown();

    struct WorkerState;
    NodeSession& m_session;
    std::shared_ptr<WorkerState> m_worker_state;
    execution::Strand m_lifecycle_strand;
    execution::AsyncTask m_init_task;
    execution::AsyncTask m_shutdown_task;
    execution::AsyncTask m_interrupt_task;
    bool m_initialize_requested{false};
    bool m_interrupt_requested{false};
    bool m_shutdown_requested{false};
    bool m_app_shutdown_complete{false};
    bool m_shutdown_result_emitted{false};
    bool m_runaway_exception{false};
};

#endif // BITCOIN_QML_INITEXECUTOR_H
