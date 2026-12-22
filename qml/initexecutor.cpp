// Copyright (c) 2014-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/initexecutor.h>

#ifdef ENABLE_TEST_AUTOMATION
#include <common/args.h>
#include <stdexcept>
#endif

#include <interfaces/handler.h>
#include <interfaces/node.h>
#include <util/exception.h>

#include <QString>

#include <atomic>
#include <utility>

struct QmlInitExecutor::WorkerState {
    SubscriptionFactory pending_subscription_factory;
    std::unique_ptr<interfaces::Handler> subscription;
    std::atomic_bool stopping{false};
    bool initialization_threw{false};

    explicit WorkerState(SubscriptionFactory subscribe) : pending_subscription_factory(std::move(subscribe)) {}
    void retireSubscription()
    {
        subscription.reset();
        pending_subscription_factory = {};
    }
};

QmlInitExecutor::QmlInitExecutor(NodeSession& session, SubscriptionFactory subscribe)
    : QObject(),
      m_session(session),
      m_worker_state(std::make_shared<WorkerState>(std::move(subscribe))),
      m_lifecycle_strand(session.pool()),
      m_init_task(m_lifecycle_strand, execution::SingleFlightPolicy::RejectIfBusy),
      m_shutdown_task(m_lifecycle_strand, execution::SingleFlightPolicy::RejectIfBusy),
      m_interrupt_task(session.pool(), execution::SingleFlightPolicy::RejectIfBusy)
{
}

QmlInitExecutor::~QmlInitExecutor()
{
    m_worker_state->stopping = true;
    m_init_task.stop();
    m_shutdown_task.stop();
    m_interrupt_task.stop();
    m_lifecycle_strand.post([state = std::move(m_worker_state)] { state->retireSubscription(); });
    m_lifecycle_strand.close();
}

void QmlInitExecutor::handleRunawayException(std::exception_ptr error)
{
    m_runaway_exception = true;
    QString message{tr("Unknown exception")};
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& e) {
        PrintExceptionContinue(&e, "Runaway exception");
        message = QString::fromUtf8(e.what());
    } catch (...) {
        PrintExceptionContinue(nullptr, "Runaway exception");
    }
    Q_EMIT runawayException(message);
}

void QmlInitExecutor::initialize()
{
    if (m_initialize_requested || m_shutdown_requested || m_runaway_exception) return;
    m_initialize_requested = true;
    struct Result {
        bool success{false};
        interfaces::BlockAndHeaderTipInfo tip{};
        bool initial_block_download{false};
        bool shutdown_requested{false};
    };
    m_init_task.run(
        [node = &m_session.unsafeNodeForStrand(), state = m_worker_state] {
            try {
                Result result{};
                result.success = node->appInitMain(&result.tip);
#ifdef ENABLE_TEST_AUTOMATION
                if (result.success && gArgs.IsArgSet("-test-automation") && gArgs.GetArg("-test-fatal-exception", "") == "initialize") {
                    throw std::runtime_error("Test fatal exception after initialization");
                }
#endif
                if (result.success && state->pending_subscription_factory && !state->stopping && !node->shutdownRequested()) {
                    auto subscribe_once{std::exchange(state->pending_subscription_factory, {})};
                    state->subscription = subscribe_once();
                }
                result.initial_block_download = result.success && node->isInitialBlockDownload();
                result.shutdown_requested = node->shutdownRequested();
                return result;
            } catch (...) {
                // Shutdown may already be queued behind this task before the GUI
                // receives runawayException. Never clean up a fatally failed node.
                state->initialization_threw = true;
                throw;
            }
        },
        [this](Result result) {
            if (!m_runaway_exception) {
                Q_EMIT initializeResult(result.success, result.tip, result.initial_block_download, result.shutdown_requested);
            }
        },
        [this](std::exception_ptr error) { handleRunawayException(error); });
}

void QmlInitExecutor::interrupt()
{
    if (m_interrupt_requested || m_runaway_exception) return;
    m_interrupt_requested = true;
    m_worker_state->stopping = true;
    m_interrupt_task.run(
        [node = &m_session.unsafeNodeForStrand()] {
            node->startShutdown();
#ifdef ENABLE_TEST_AUTOMATION
            if (gArgs.IsArgSet("-test-automation") && gArgs.GetArg("-test-fatal-exception", "") == "interrupt") {
                throw std::runtime_error("Test fatal exception during interruption");
            }
#endif
        },
        [this] {
            if (!m_runaway_exception) Q_EMIT interruptResult();
            finishShutdown();
        },
        [this](std::exception_ptr error) {
            handleRunawayException(error);
        });
}

void QmlInitExecutor::shutdown()
{
    if (m_shutdown_requested || m_runaway_exception) return;
    m_shutdown_requested = true;
    m_worker_state->stopping = true;
    m_shutdown_task.run(
        [node = &m_session.unsafeNodeForStrand(), state = m_worker_state] {
            if (state->initialization_threw) return false;
#ifdef ENABLE_TEST_AUTOMATION
            if (gArgs.IsArgSet("-test-automation") && gArgs.GetArg("-test-fatal-exception", "") == "shutdown") {
                throw std::runtime_error("Test fatal exception before shutdown");
            }
#endif
            state->retireSubscription();
            node->appShutdown();
            return true;
        },
        [this](bool completed) {
            if (!completed) return;
            m_app_shutdown_complete = true;
            finishShutdown();
        },
        [this](std::exception_ptr error) { handleRunawayException(error); });
}

void QmlInitExecutor::finishShutdown()
{
    if (m_runaway_exception || !m_app_shutdown_complete || m_shutdown_result_emitted) return;
    if (m_interrupt_task.busy()) return;
    m_shutdown_result_emitted = true;
    Q_EMIT shutdownResult();
}
