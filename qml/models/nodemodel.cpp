// Copyright (c) 2021 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/nodemodel.h>

#include <common/args.h>
#include <common/system.h>
#include <chainparams.h>
#include <interfaces/node.h>
#include <net.h>
#include <net_processing.h>
#include <netbase.h>
#include <node/interface_ui.h>
#include <qml/guithread.h>
#include <util/fs.h>
#include <util/string.h>
#include <util/time.h>
#include <validation.h>

#include <cassert>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <vector>
#include <mutex>
#include <optional>
#include <utility>

#include <QDateTime>
#include <QEventLoop>
#include <QScopedValueRollback>
#include <QTimerEvent>
#include <QVariantMap>

using namespace std::chrono_literals;

static constexpr int MEMPOOL_INFO_POLLING_INTERVAL_MS{3000};
static constexpr int HEADER_HEIGHT_DELTA_SYNC{24};

namespace {
QStringList SplitWarnings(const QString& warnings)
{
    QString normalized{warnings};
    normalized.replace(QStringLiteral("<hr/>"), QStringLiteral("<hr />"), Qt::CaseInsensitive);
    normalized.replace(QStringLiteral("<hr>"), QStringLiteral("<hr />"), Qt::CaseInsensitive);

    QStringList result;
    for (const QString& warning : normalized.split(QStringLiteral("<hr />"), Qt::SkipEmptyParts)) {
        const QString trimmed{warning.trimmed()};
        if (!trimmed.isEmpty()) {
            result.push_back(trimmed);
        }
    }
    return result;
}

QString RuntimeDialogTitle(unsigned int style)
{
    if (style & CClientUIInterface::ICON_ERROR) {
        return QObject::tr("Error");
    }
    if (style & CClientUIInterface::ICON_WARNING) {
        return QObject::tr("Warning");
    }
    return QObject::tr("Information");
}

QString RuntimeDialogIcon(unsigned int style)
{
    if (style & CClientUIInterface::ICON_ERROR) {
        return QStringLiteral("image://images/error");
    }
    if (style & CClientUIInterface::ICON_WARNING) {
        return QStringLiteral("image://images/alert-filled");
    }
    return QStringLiteral("image://images/info-filled");
}

unsigned int RuntimeDialogButtons(unsigned int style)
{
    const unsigned int buttons{style & CClientUIInterface::BTN_MASK};
    return buttons ? buttons : CClientUIInterface::BTN_OK;
}

bool HasMultipleRuntimeDialogButtons(unsigned int buttons)
{
    return (buttons & (buttons - 1)) != 0;
}

QVariant InformationRow(const QString& label, const QString& value, bool mono = false)
{
    QVariantMap row;
    row.insert(QStringLiteral("label"), label);
    row.insert(QStringLiteral("value"), value);
    row.insert(QStringLiteral("mono"), mono);
    return QVariant::fromValue(row);
}
} // namespace

// Core callbacks share a bounded mailbox and coalesce changes into one pending
// GUI delivery. The mutex also protects the receiver until shutdown detaches it.
struct NodeModel::Notifications {
    struct Block { SynchronizationState state; interfaces::BlockTip tip; double progress; };
    struct Header { interfaces::BlockTip tip; bool presync; };
    std::mutex mutex;
    NodeModel* receiver{nullptr};
    bool delivery_pending{false};
    std::optional<Block> block;
    std::optional<Header> header;
    std::optional<int> peers;
    std::optional<int> last_peer_total;
    std::optional<bool> network_active;
    bool warnings{false};
    bool bans{false};
    uint64_t status_generation{0};
    uint64_t network_generation{0};

    // Called with mutex held, so detaching the receiver cannot race dispatch.
    void schedule()
    {
        if (!receiver || delivery_pending) return;
        delivery_pending = true;
        QMetaObject::invokeMethod(receiver, [target = receiver] {
            {
                std::lock_guard lock{target->m_notifications->mutex};
                target->m_notifications->delivery_pending = false;
            }
            target->publishNotifications();
        }, Qt::QueuedConnection);
    }
};

struct NodeModel::StatusSnapshot {
    int inbound{0};
    int outbound{0};
    QString warnings;
    std::optional<bool> network_active;
    bool mempool_available{true};
    int64_t total_bytes_recv{0};
    int64_t total_bytes_sent{0};
    int node_blocks{0};
    int64_t last_block_time{0};
    int header_height{0};
    int64_t header_time{0};
    QString local_addresses;
};

NodeModel::NodeModel(NodeSession& session, bool backend_ready)
    : m_session{session},
      m_strand{session.pool()},
      m_drain_target{std::make_shared<std::atomic<NodeModel*>>(this)},
      m_notifications{std::make_shared<Notifications>()},
      m_handlers{std::make_shared<std::vector<std::unique_ptr<interfaces::Handler>>>()},
      m_status_task{m_strand, execution::SingleFlightPolicy::Coalesce},
      m_mempool_task{m_strand, execution::SingleFlightPolicy::Coalesce},
      m_network_action_task{m_strand, execution::SingleFlightPolicy::Coalesce},
      m_peer_action_task{m_strand, execution::SingleFlightPolicy::RejectIfBusy},
      m_shutdown_poll_task{session.pool(), execution::SingleFlightPolicy::Coalesce},
      m_backend_queries_ready{backend_ready}
{
    m_notifications->receiver = this;
    m_sync_progress_clock.start();
    m_mempool_info_timer.setInterval(MEMPOOL_INFO_POLLING_INTERVAL_MS);
    connect(&m_mempool_info_timer, &QTimer::timeout, this, &NodeModel::refreshMempoolInfo);

    registerCoreHandlers();
    refreshStatus();
    refreshMempoolInfo();
}

NodeModel::~NodeModel()
{
    m_drain_target->store(nullptr, std::memory_order_release);
    detachNotifications();
    resolveAllRuntimeDialogs();
    stopShutdownPolling();
    m_mempool_info_timer.stop();
    m_status_task.stop();
    m_mempool_task.stop();
    m_network_action_task.stop();
    m_peer_action_task.stop();
    m_shutdown_poll_task.stop();
    m_strand.post([handlers = m_handlers] {
        for (const auto& h : *handlers) {
            if (h) h->disconnect();
        }
        handlers->clear();
    });
    m_strand.close();
}

void NodeModel::beginShutdown()
{
    if (m_workers_stopping) return;
    detachNotifications();
    resolveAllRuntimeDialogs();
    setMempoolInfoPollingActive(false);
    m_workers_stopping = true;
    Q_EMIT networkActionReadyChanged();
    setNodeReady(false);
    stopShutdownPolling();
    m_status_task.stop();
    m_mempool_task.stop();
    m_network_action_task.stop();
    m_peer_action_task.stop();
    m_shutdown_poll_task.stop();
    m_strand.post([handlers = m_handlers] {
        for (const auto& h : *handlers) {
            if (h) h->disconnect();
        }
        handlers->clear();
    });
    m_strand.close();
    m_strand.whenDrained([target = m_drain_target] {
        guithread::PostToGui([target] {
            if (auto* self = target->load(std::memory_order_acquire)) {
                if (!self->m_drained) {
                    self->m_drained = true;
                    Q_EMIT self->workDrained();
                }
            }
        });
    });
}

void NodeModel::detachNotifications()
{
    std::lock_guard lock{m_notifications->mutex};
    m_notifications->receiver = nullptr;
}

void NodeModel::publishNotifications()
{
    if (m_workers_stopping || m_shutdown_requested) return;
    std::optional<Notifications::Block> block;
    std::optional<Notifications::Header> header;
    std::optional<int> peers;
    std::optional<bool> network_active;
    bool warnings;
    bool bans;
    {
        std::lock_guard lock{m_notifications->mutex};
        block = std::exchange(m_notifications->block, {});
        header = std::exchange(m_notifications->header, {});
        peers = std::exchange(m_notifications->peers, {});
        network_active = std::exchange(m_notifications->network_active, {});
        warnings = std::exchange(m_notifications->warnings, false);
        bans = std::exchange(m_notifications->bans, false);
    }
    {
        // Decide sync completion only after both heights belong to this snapshot.
        const QScopedValueRollback applying{m_applying_sync_snapshot, true};
        if (header) {
            m_seen_header_tip = true;
            setHeaderSyncState(header->tip.block_height, header->tip.block_time, header->presync);
        }
        if (block) {
            m_seen_block_tip = true;
            m_block_tip_time = block->tip.block_time;
            setBlockTipHeight(block->tip.block_height);
            setVerificationProgress(block->progress);
            setBlockSyncActive(block->state != SynchronizationState::POST_INIT);
            Q_EMIT blockTipTimeChanged(m_block_tip_time);
        }
    }
    updateSyncCompletion();
    if (peers || warnings) refreshStatus();
    if (network_active) {
        m_network_known = true;
        if (m_pause != !*network_active) {
            m_pause = !*network_active;
            Q_EMIT pauseChanged(m_pause);
        }
    }
    if (bans) Q_EMIT bannedListChanged();
    if (block || header || peers || warnings || network_active) Q_EMIT nodeInformationChanged();
}

void NodeModel::refreshStatus()
{
    if (!m_backend_queries_ready || m_shutdown_requested || m_workers_stopping) return;
    uint64_t generation{0};
    uint64_t network_generation{0};
    {
        std::lock_guard lock{m_notifications->mutex};
        generation = m_notifications->status_generation;
        network_generation = m_notifications->network_generation;
    }
    const bool ready = m_node_ready;
    m_session.run(m_status_task,
        [ready](interfaces::Node& node) {
            StatusSnapshot snapshot;
            snapshot.inbound = static_cast<int>(node.getNodeCount(ConnectionDirection::In));
            snapshot.outbound = static_cast<int>(node.getNodeCount(ConnectionDirection::Out));
            snapshot.warnings = QString::fromStdString(node.getWarnings().translated);
            snapshot.mempool_available = !gArgs.GetBoolArg("-blocksonly", DEFAULT_BLOCKSONLY);
            snapshot.total_bytes_recv = node.getTotalBytesRecv();
            snapshot.total_bytes_sent = node.getTotalBytesSent();
            if (ready) {
                snapshot.network_active = node.getNetworkActive();
                snapshot.node_blocks = node.getNumBlocks();
                snapshot.last_block_time = node.getLastBlockTime();
                node.getHeaderTip(snapshot.header_height, snapshot.header_time);
                QString local_addresses;
                for (const auto& [addr, info] : node.getNetLocalAddresses()) {
                    local_addresses += QString::fromStdString(addr.ToStringAddr());
                    if (!addr.IsI2P()) {
                        local_addresses += QStringLiteral(":") + QString::number(info.nPort);
                    }
                    local_addresses += QStringLiteral(", ");
                }
                if (!local_addresses.isEmpty()) local_addresses.chop(2);
                snapshot.local_addresses = std::move(local_addresses);
            }
            return snapshot;
        },
        [this, generation, network_generation](StatusSnapshot snapshot) {
            if (m_shutdown_requested || m_workers_stopping) return;
            bool current{false};
            bool network_current{false};
            std::optional<int> total;
            {
                std::lock_guard lock{m_notifications->mutex};
                current = generation == m_notifications->status_generation;
                network_current = network_generation == m_notifications->network_generation;
                total = m_notifications->last_peer_total;
            }
            m_status_ready = true;
            m_cached_bytes_recv = snapshot.total_bytes_recv;
            m_cached_bytes_sent = snapshot.total_bytes_sent;
            if (snapshot.network_active) {
                m_cached_node_blocks = snapshot.node_blocks;
                m_cached_last_block_time = snapshot.last_block_time;
                m_cached_header_height = snapshot.header_height;
                m_cached_header_time = snapshot.header_time;
                m_cached_local_addresses = std::move(snapshot.local_addresses);
            }
            setNumInboundPeers(snapshot.inbound);
            setNumOutboundPeers(snapshot.outbound);
            setNumPeers(total.value_or(snapshot.inbound + snapshot.outbound));
            setWarnings(snapshot.warnings);
            if (snapshot.network_active && network_current) {
                m_network_known = true;
                if (m_pause != !*snapshot.network_active) {
                    m_pause = !*snapshot.network_active;
                    Q_EMIT pauseChanged(m_pause);
                }
            }
            if (m_mempool_information_available != snapshot.mempool_available) {
                m_mempool_information_available = snapshot.mempool_available;
                Q_EMIT mempoolInfoChanged();
            }
            Q_EMIT nodeInformationChanged();
            if (!current && !m_status_task.busy()) refreshStatus();
        });
}

void NodeModel::setBlockTipHeight(int new_height)
{
    if (new_height != m_block_tip_height) {
        m_block_tip_height = new_height;
        Q_EMIT blockTipHeightChanged();
        updateSyncCompletion();
    }
}

void NodeModel::setNumOutboundPeers(int new_num)
{
    if (new_num != m_num_outbound_peers) {
        m_num_outbound_peers = new_num;
        Q_EMIT numOutboundPeersChanged();
    }
}

void NodeModel::setNumPeers(int new_num)
{
    if (new_num != m_num_peers) {
        m_num_peers = new_num;
        Q_EMIT numPeersChanged();
    }
}

void NodeModel::setNumInboundPeers(int new_num)
{
    if (new_num != m_num_inbound_peers) {
        m_num_inbound_peers = new_num;
        Q_EMIT numInboundPeersChanged();
    }
}

void NodeModel::setMempoolInfoPollingActive(bool active)
{
    if (m_workers_stopping) return;
    if (m_mempool_info_polling_active == active) {
        return;
    }
    m_mempool_info_polling_active = active;
    Q_EMIT mempoolInfoPollingActiveChanged(active);

    if (!m_backend_queries_ready) {
        return;
    }

    if (active) {
        m_mempool_info_timer.start();
        refreshMempoolInfo();
    } else {
        m_mempool_info_timer.stop();
    }
}

void NodeModel::refreshMempoolInfo()
{
    if (!m_backend_queries_ready || m_workers_stopping || m_shutdown_requested) return;
    m_session.run(m_mempool_task,
        [](interfaces::Node& node) {
            return MempoolInfo{
                static_cast<int>(node.getMempoolSize()),
                node.getMempoolDynamicUsage() / 1'000'000.0,
                node.getMempoolMaxUsage() / 1'000'000.0,
            };
        },
        [this](MempoolInfo info) {
            applyMempoolInfo(info);
        });
}

void NodeModel::applyMempoolInfo(const MempoolInfo& info)
{
    if (m_workers_stopping || m_shutdown_requested) return;
    if (info.transaction_count != m_mempool_transaction_count ||
        info.usage_mb != m_mempool_usage_mb ||
        info.max_usage_mb != m_mempool_max_usage_mb) {
        m_mempool_transaction_count = info.transaction_count;
        m_mempool_usage_mb = info.usage_mb;
        m_mempool_max_usage_mb = info.max_usage_mb;
        Q_EMIT mempoolInfoChanged();
    }
}

void NodeModel::setRemainingSyncTime(double new_progress)
{
    if (new_progress >= 1.0) {
        m_sync_progress_tracker.reset();
        if (m_remaining_sync_time != 0) {
            m_remaining_sync_time = 0;
            Q_EMIT remainingSyncTimeChanged();
        }
        return;
    }

    const std::optional<int64_t> estimate{
        m_sync_progress_tracker.addSample(m_sync_progress_clock.elapsed(), new_progress)};
    if (!estimate || *estimate == m_remaining_sync_time) return;

    m_remaining_sync_time = *estimate;
    Q_EMIT remainingSyncTimeChanged();
}
void NodeModel::setVerificationProgress(double new_progress)
{
    if (new_progress != m_verification_progress) {
        setRemainingSyncTime(new_progress);

        m_verification_progress = new_progress;
        Q_EMIT verificationProgressChanged();
    }
}

void NodeModel::setNodeReady(bool ready)
{
    if (m_node_ready == ready) return;

    m_node_ready = ready;
    updateSyncCompletion();
}

void NodeModel::setBlockSyncActive(bool active)
{
    if (m_block_sync_active == active) {
        return;
    }

    m_block_sync_active = active;
    Q_EMIT blockSyncActiveChanged();
    updateSyncCompletion();
}

void NodeModel::setHeaderSyncState(int height, int64_t block_time, bool presync)
{
    m_header_tip_height = height;
    m_header_tip_time = block_time;

    const int64_t estimate_headers_left{(GetTime() - block_time) / Params().GetConsensus().nPowTargetSpacing};
    const bool active{height > 0 && estimate_headers_left > HEADER_HEIGHT_DELTA_SYNC};
    const double progress{active ? 1.0 * height / (height + estimate_headers_left) : 0.0};

    if (m_header_sync_active != active ||
        m_header_presync != presync ||
        m_header_sync_progress != progress) {
        m_header_sync_active = active;
        m_header_presync = presync;
        m_header_sync_progress = progress;
        Q_EMIT headerSyncChanged();
    }
    updateSyncCompletion();
}

void NodeModel::updateSyncCompletion()
{
    if (m_applying_sync_snapshot) return;
    if (m_initial_sync_complete) {
        // Ignore ordinary header-first block announcements, but resume the
        // sync presentation after falling substantially behind (e.g. sleep).
        if (int64_t{m_header_tip_height} - m_block_tip_height > HEADER_HEIGHT_DELTA_SYNC) {
            m_initial_sync_complete = false;
            Q_EMIT initialSyncCompleteChanged();
        }
        return;
    }

    if (!m_node_ready ||
        m_block_sync_active ||
        m_header_sync_active ||
        m_header_presync ||
        m_block_tip_height < m_header_tip_height) {
        return;
    }

    // After startup or renewed catch-up, stay in the sync presentation until
    // the active chain reaches the best known header, even inside the gap
    // threshold above. This avoids flickering between the two presentations.
    m_initial_sync_complete = true;
    Q_EMIT initialSyncCompleteChanged();
}

void NodeModel::setPause(bool new_pause)
{
    if (!m_backend_queries_ready || m_shutdown_requested || m_workers_stopping) return;
    m_network_desired_pause = new_pause;
    if (m_network_action_pending || m_pause == new_pause) return;
    m_network_action_pending = true;
    m_network_action_error.clear();
    Q_EMIT networkActionErrorChanged();
    Q_EMIT networkActionPendingChanged();
    submitNetworkAction();
}

void NodeModel::submitNetworkAction()
{
    struct Result { bool paused; uint64_t generation; };
    const bool requested{m_network_desired_pause};
    m_session.run(m_network_action_task,
        [state = m_notifications, requested](interfaces::Node& node) {
            node.setNetworkActive(!requested);
            uint64_t generation;
            {
                std::lock_guard lock{state->mutex};
                generation = state->network_generation;
            }
            return Result{!node.getNetworkActive(), generation};
        },
        [this, requested](Result result) {
            if (m_shutdown_requested || m_workers_stopping) return;
            bool current;
            {
                std::lock_guard lock{m_notifications->mutex};
                current = result.generation == m_notifications->network_generation;
            }
            if (current) {
                m_network_known = true;
                if (m_pause != result.paused) {
                    m_pause = result.paused;
                    Q_EMIT pauseChanged(m_pause);
                }
            } else {
                publishNotifications();
                refreshStatus();
            }
            if (m_network_desired_pause != requested) {
                submitNetworkAction();
                return;
            }
            m_network_action_pending = false;
            if (current && result.paused != requested) m_network_action_error = tr("Unable to change network activity.");
            Q_EMIT networkActionPendingChanged();
            Q_EMIT networkActionErrorChanged();
            Q_EMIT nodeInformationChanged();
        },
        [this](std::exception_ptr) {
            m_network_action_pending = false;
            m_network_action_error = tr("Unable to change network activity.");
            Q_EMIT networkActionPendingChanged();
            Q_EMIT networkActionErrorChanged();
        });
}

void NodeModel::setErrorState(bool faulted)
{
    if (m_faulted != faulted) {
        m_faulted = faulted;
        Q_EMIT errorStateChanged(faulted);
    }
}

void NodeModel::setStartupError(const QString& error)
{
    if (m_startup_error != error) {
        m_startup_error = error;
        Q_EMIT startupErrorChanged();
    }
}

void NodeModel::addStartupWarnings(const QStringList& warnings)
{
    for (const QString& warning : warnings) {
        recordStartupWarningMessage(warning);
    }
}

void NodeModel::setWarnings(const QString& warnings)
{
    const QStringList warning_list{SplitWarnings(warnings)};
    if (m_warnings == warnings && m_warning_list == warning_list) {
        return;
    }
    m_warnings = warnings;
    m_warning_list = warning_list;
    Q_EMIT warningsChanged();
}

void NodeModel::showStartupWarnings()
{
    if (m_startup_warning_messages.isEmpty()) {
        return;
    }

    const QString warnings{m_startup_warning_messages.join(QStringLiteral("\n\n"))};
    m_startup_warning_messages.clear();
    // MSG_WARNING is modal; startup notices should be shown once without blocking initialization.
    auto request = std::make_shared<RuntimeDialogRequest>();
    request->message = warnings;
    request->style = CClientUIInterface::ICON_WARNING;
    request->question = false;
    request->blocking = false;
    enqueueRuntimeDialogOnGui(request);
}

void NodeModel::recordStartupErrorMessage(const QString& message)
{
    const QString error{message.trimmed()};
    if (error.isEmpty() || m_startup_error_messages.contains(error)) {
        return;
    }
    m_startup_error_messages.push_back(error);
}

void NodeModel::recordStartupWarningMessage(const QString& message)
{
    const QString warning{message.trimmed()};
    if (warning.isEmpty() || m_startup_warning_messages.contains(warning)) {
        return;
    }
    m_startup_warning_messages.push_back(warning);
}

void NodeModel::startNodeInitializionThread()
{
    if (m_initialization_requested) {
        return;
    }
    m_initialization_requested = true;
    Q_EMIT requestedInitialize();
}

void NodeModel::requestShutdown()
{
    if (m_fatal_exception) {
        std::_Exit(EXIT_FAILURE);
    }
    if (m_shutdown_requested) {
        return;
    }
    m_shutdown_requested = true;
    Q_EMIT networkActionReadyChanged();
    while (m_runtime_dialog_active) answerRuntimeDialog(CClientUIInterface::BTN_CANCEL);
    stopShutdownPolling();
    Q_EMIT requestedShutdown();
}

void NodeModel::initializeResult(bool success, interfaces::BlockAndHeaderTipInfo tip_info, bool initial_block_download, bool shutdown_requested)
{
    if (m_workers_stopping || m_fatal_exception) return;
    if (success && (m_shutdown_requested || shutdown_requested)) {
        requestShutdown();
        return;
    }

    if (!success) {
        if (m_startup_failure_dialog_shown) {
            requestShutdown();
            Q_EMIT nodeInitialized();
            return;
        }
        setErrorState(true);
        refreshStatus();
        QString startup_error{m_startup_error_messages.isEmpty() ? tr("Node initialization failed.") : m_startup_error_messages.join(QStringLiteral("\n\n"))};
        if (!m_startup_warning_messages.isEmpty()) {
            startup_error = tr("Startup warnings:") + QStringLiteral("\n") + m_startup_warning_messages.join(QStringLiteral("\n\n")) + QStringLiteral("\n\n") + startup_error;
        }
        m_startup_warning_messages.clear();
        setStartupError(startup_error);
        if (shutdown_requested) {
            requestShutdown();
        }
    } else {
        m_backend_queries_ready = true;
        Q_EMIT networkActionReadyChanged();
        if (m_mempool_info_polling_active) {
            m_mempool_info_timer.start();
        }
        m_startup_error_messages.clear();
        m_runtime_dialogs_enabled = true;
        showStartupWarnings();
        {
            const QScopedValueRollback applying{m_applying_sync_snapshot, true};
            publishNotifications();
            if (!m_seen_block_tip) {
                m_block_tip_time = tip_info.block_time;
                setBlockTipHeight(tip_info.block_height);
                setVerificationProgress(tip_info.verification_progress);
                setBlockSyncActive(initial_block_download);
            }
            // LoadChainTip emits an INIT_DOWNLOAD notification even on a caught-up
            // restart. Core's IBD flag only latches false: preserve a newer POST_INIT
            // notification, but let this final startup result clear the init flag.
            if (!initial_block_download) setBlockSyncActive(false);
            if (!m_seen_header_tip) setHeaderSyncState(tip_info.header_height, tip_info.header_time, /*presync=*/false);
            setNodeReady(true);
        }
        updateSyncCompletion();
        refreshStatus();
        refreshMempoolInfo();
        Q_EMIT chainStateReady();
    }
    Q_EMIT nodeInitialized();
}

void NodeModel::handleRunawayException(const QString& message)
{
    stopShutdownPolling();
    setMempoolInfoPollingActive(false);
    m_backend_queries_ready = false;
    m_shutdown_requested = true;
    if (!m_fatal_exception) {
        m_fatal_exception = true;
        Q_EMIT fatalExceptionChanged();
    }
    setErrorState(true);
    setStartupError(tr("A fatal error occurred. %1 can no longer continue safely and will quit.").arg(CLIENT_NAME)
                    + (message.isEmpty() ? QString{} : QStringLiteral("\n\n") + message));
}

void NodeModel::startShutdownPolling()
{
    if (m_fatal_exception || m_shutdown_polling_timer_id != 0) {
        return;
    }
    m_shutdown_polling_timer_id = startTimer(200ms);
}

void NodeModel::stopShutdownPolling()
{
    if (m_shutdown_polling_timer_id == 0) {
        return;
    }
    killTimer(m_shutdown_polling_timer_id);
    m_shutdown_polling_timer_id = 0;
}

void NodeModel::timerEvent(QTimerEvent* event)
{
    if (event->timerId() != m_shutdown_polling_timer_id) {
        return;
    }
    if (m_workers_stopping) return;
    m_session.run(m_shutdown_poll_task,
        [](interfaces::Node& node) {
            return node.shutdownRequested();
        },
        [this](bool requested) {
            if (requested && !m_fatal_exception && !m_workers_stopping) requestShutdown();
        });
}

void NodeModel::registerCoreHandlers()
{
    m_session.postOn(m_strand, [state = m_notifications,
                                handlers = m_handlers,
                                target = m_drain_target](interfaces::Node& node) {
        handlers->push_back(node.handleNotifyBlockTip(
            [state](SynchronizationState sync, interfaces::BlockTip tip, double progress) {
                std::lock_guard lock{state->mutex};
                state->block = Notifications::Block{sync, std::move(tip), progress};
                state->schedule();
            }));
        handlers->push_back(node.handleNotifyHeaderTip(
            [state](SynchronizationState, interfaces::BlockTip tip, bool presync) {
                std::lock_guard lock{state->mutex};
                state->header = Notifications::Header{std::move(tip), presync};
                state->schedule();
            }));
        handlers->push_back(node.handleNotifyNumConnectionsChanged(
            [state](int total) {
                std::lock_guard lock{state->mutex};
                state->peers = total;
                state->last_peer_total = total;
                ++state->status_generation;
                state->schedule();
            }));
        handlers->push_back(node.handleNotifyNetworkActiveChanged(
            [state](bool active) {
                std::lock_guard lock{state->mutex};
                state->network_active = active;
                ++state->network_generation;
                ++state->status_generation;
                state->schedule();
            }));
        handlers->push_back(node.handleNotifyAlertChanged([state] {
            std::lock_guard lock{state->mutex};
            state->warnings = true;
            ++state->status_generation;
            state->schedule();
        }));
        handlers->push_back(node.handleMessageBox(
            [target](const bilingual_str& message, unsigned int style) {
                if (auto* self = target->load(std::memory_order_acquire)) {
                    self->showRuntimeMessageBox(QString::fromStdString(message.translated), style);
                }
            }));
        handlers->push_back(node.handleQuestion(
            [target](const bilingual_str& message, [[maybe_unused]] const std::string& non_interactive_message, unsigned int style) {
                if (auto* self = target->load(std::memory_order_acquire)) {
                    return self->showRuntimeQuestion(QString::fromStdString(message.translated), style);
                }
                return false;
            }));
        handlers->push_back(node.handleBannedListChanged([state] {
            std::lock_guard lock{state->mutex};
            state->bans = true;
            state->schedule();
        }));
    });
}

bool NodeModel::validateProxyAddress(QString address_port)
{
    uint16_t port{0};
    std::string addr_port{address_port.toStdString()};
    std::string hostname;
    if (!SplitHostPort(addr_port, port, hostname) || !port) return false;

    CService serv(LookupNumeric(addr_port, DEFAULT_PROXY_PORT));
    Proxy addrProxy = Proxy(serv, true);
    return addrProxy.IsValid();
}

QString NodeModel::defaultProxyAddress()
{
    return QString::fromStdString(std::string(DEFAULT_PROXY_HOST) + ":" + util::ToString(DEFAULT_PROXY_PORT));
}

bool NodeModel::disconnectPeer(int nodeId)
{
    if (!m_backend_queries_ready || m_shutdown_requested || m_workers_stopping) return false;
    return m_session.run(m_peer_action_task,
        [nodeId](interfaces::Node& node) {
            return node.disconnectById(nodeId);
        },
        [](bool) {});
}

bool NodeModel::banPeer(const QString& rawAddress, int64_t banDuration)
{
    if (!m_backend_queries_ready || m_shutdown_requested || m_workers_stopping) return false;
    if (banDuration <= 0) return false;
    auto addr = LookupHost(rawAddress.toStdString(), /*fAllowLookup=*/false);
    if (!addr) return false;
    const CNetAddr& target_addr = *addr;
    return m_session.run(m_peer_action_task,
        [target_addr, banDuration](interfaces::Node& node) {
            const bool result = node.ban(target_addr, banDuration);
            if (result) {
                node.disconnectByAddress(target_addr);
            }
            return result;
        },
        [this](bool result) {
            if (result && !m_workers_stopping) Q_EMIT bannedListChanged();
        });
}

QVariantList NodeModel::nodeInformationRows()
{
    if (!m_backend_queries_ready || m_shutdown_requested || m_workers_stopping) return {};
    const int header_height{m_header_tip_height > 0 ? m_header_tip_height : m_cached_header_height};
    const int64_t header_time{m_header_tip_height > 0 ? m_header_tip_time : m_cached_header_time};
    const QString local_addresses{m_cached_local_addresses.isEmpty() ? tr("None") : m_cached_local_addresses};
    const int block_height{m_node_ready ? std::max(m_block_tip_height, m_cached_node_blocks) : m_block_tip_height};
    const int64_t last_block_time{m_node_ready ? std::max<int64_t>(m_block_tip_time, m_cached_last_block_time) : 0};
    const QString warning_text{m_warning_list.empty() ? tr("None") : m_warning_list.join(QStringLiteral("\n"))};

    const auto format_dir = [](const auto& getter) {
        try {
            const fs::path dir{getter()};
            return dir.empty() ? tr("Unknown") : QString::fromStdString(fs::PathToString(dir));
        } catch (const fs::filesystem_error&) {
            return tr("Unknown");
        }
    };

    QVariantList rows;
    rows.push_back(InformationRow(tr("Client version"), fullClientVersion(), /*mono=*/true));
    rows.push_back(InformationRow(tr("User agent"), QString::fromStdString(strSubVersion), /*mono=*/true));
    rows.push_back(InformationRow(tr("Datadir"), format_dir([] { return gArgs.GetDataDirNet(); }), /*mono=*/true));
    rows.push_back(InformationRow(tr("Blocks dir"), format_dir([] { return gArgs.GetBlocksDirPath(); }), /*mono=*/true));
    rows.push_back(InformationRow(tr("Startup time"), QDateTime::currentDateTime().addSecs(-TicksSeconds(GetUptime())).toString()));
    rows.push_back(InformationRow(tr("Network"), QString::fromStdString(Params().GetChainTypeString())));
    rows.push_back(InformationRow(tr("Block height"), QString::number(block_height)));
    rows.push_back(InformationRow(tr("Header height"), QString::number(header_height)));
    rows.push_back(InformationRow(tr("Header time"), header_time > 0 ? QDateTime::fromSecsSinceEpoch(header_time).toString() : tr("Unknown")));
    rows.push_back(InformationRow(tr("Last block time"), last_block_time > 0 ? QDateTime::fromSecsSinceEpoch(last_block_time).toString() : tr("Unknown")));
    rows.push_back(InformationRow(tr("Verification progress"), QStringLiteral("%1%").arg(QString::number(m_verification_progress * 100.0, 'f', 2))));
    rows.push_back(InformationRow(tr("Peers"), tr("%1 total (%2 inbound, %3 outbound)").arg(m_num_peers).arg(m_num_inbound_peers).arg(m_num_outbound_peers)));
    rows.push_back(InformationRow(tr("Network active"), m_network_known ? (!m_pause ? tr("Yes") : tr("No")) : tr("Unknown")));
    rows.push_back(InformationRow(tr("Local addresses"), local_addresses));
    rows.push_back(InformationRow(tr("Warnings"), warning_text));
    return rows;
}

void NodeModel::showRuntimeMessageBox(const QString& message, unsigned int style)
{
    auto request = std::make_shared<RuntimeDialogRequest>();
    request->message = message;
    request->style = style;
    request->question = false;
    request->blocking = (style & CClientUIInterface::MODAL) != 0 && !guithread::IsOnGuiThread();

    if (guithread::IsOnGuiThread()) {
        enqueueRuntimeDialogOnGui(request);
        return;
    }

    std::future<bool> future;
    if (request->blocking) future = request->promise.get_future();
    guithread::PostToGui([target = m_drain_target, request] {
        if (auto* self = target->load(std::memory_order_acquire)) {
            self->enqueueRuntimeDialogOnGui(request);
        } else {
            request->resolve(false);
        }
    });
    if (request->blocking) {
        (void)future.get();
    }
}

bool NodeModel::showRuntimeQuestion(const QString& message, unsigned int style)
{
    auto request = std::make_shared<RuntimeDialogRequest>();
    request->message = message;
    request->style = style;
    request->question = true;
    request->blocking = !guithread::IsOnGuiThread();

    if (guithread::IsOnGuiThread()) {
        QEventLoop loop;
        request->on_gui_resolved = [&loop] { loop.quit(); };
        enqueueRuntimeDialogOnGui(request);
        if (!request->resolved.load(std::memory_order_acquire)) {
            loop.exec();
        }
        request->on_gui_resolved = {};
        return request->answer;
    }

    auto future = request->promise.get_future();
    guithread::PostToGui([target = m_drain_target, request] {
        if (auto* self = target->load(std::memory_order_acquire)) {
            self->enqueueRuntimeDialogOnGui(request);
        } else {
            request->resolve(false);
        }
    });
    return future.get();
}

void NodeModel::enqueueRuntimeDialogOnGui(const std::shared_ptr<RuntimeDialogRequest>& request)
{
    if (m_shutdown_requested || m_workers_stopping) {
        request->resolve(false);
        return;
    }
    if (!m_runtime_dialogs_enabled && !request->question) {
        if (request->style & CClientUIInterface::ICON_WARNING) {
            recordStartupWarningMessage(request->message);
            request->resolve(false);
            return;
        }
        if (!(request->style & CClientUIInterface::MODAL)) {
            if (request->style & CClientUIInterface::ICON_ERROR) {
                recordStartupErrorMessage(request->message);
            }
            request->resolve(false);
            return;
        }
    }

    if (!m_runtime_dialogs_enabled && (request->question || (request->style & CClientUIInterface::ICON_ERROR))) {
        m_startup_failure_dialog_shown = true;
    }

    if (m_runtime_dialog_active) {
        m_runtime_dialog_queue.push_back(request);
    } else {
        showRuntimeDialogRequest(request);
    }
}

void NodeModel::resolveAllRuntimeDialogs()
{
    if (m_runtime_dialog_active) {
        m_runtime_dialog_active->resolve(false);
        m_runtime_dialog_active.reset();
    }
    while (!m_runtime_dialog_queue.empty()) {
        m_runtime_dialog_queue.front()->resolve(false);
        m_runtime_dialog_queue.pop_front();
    }
}

void NodeModel::showRuntimeDialogRequest(const std::shared_ptr<RuntimeDialogRequest>& request)
{
    m_runtime_dialog_active = request;
    m_runtime_dialog_title = RuntimeDialogTitle(request->style);
    m_runtime_dialog_message = request->message;
    m_runtime_dialog_icon = RuntimeDialogIcon(request->style);
    m_runtime_dialog_buttons = RuntimeDialogButtons(request->style);
    m_runtime_dialog_question = request->question || HasMultipleRuntimeDialogButtons(m_runtime_dialog_buttons);
    m_runtime_dialog_visible = true;
    Q_EMIT runtimeDialogChanged();
}

void NodeModel::answerRuntimeDialog(unsigned int button)
{
    if (!m_runtime_dialog_active) {
        return;
    }

    auto answered_dialog{std::move(m_runtime_dialog_active)};
    answered_dialog->resolve(button == CClientUIInterface::BTN_OK);

    if (!m_runtime_dialog_queue.empty()) {
        auto next_dialog{m_runtime_dialog_queue.front()};
        m_runtime_dialog_queue.pop_front();
        showRuntimeDialogRequest(next_dialog);
        return;
    }

    m_runtime_dialog_visible = false;
    Q_EMIT runtimeDialogChanged();
}

#ifdef ENABLE_TEST_AUTOMATION
void NodeModel::showRuntimeDialogForTest(const QString& message, unsigned int style, bool question)
{
    auto request{std::make_shared<RuntimeDialogRequest>()};
    request->message = message;
    request->style = style;
    request->question = question;
    enqueueRuntimeDialogOnGui(request);
}
#endif
