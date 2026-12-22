// Copyright (c) 2011-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/peerlistmodel.h>

#include <interfaces/node.h>
#include <qml/models/sortedlistdiff.h>
#include <qml/peerstatsutil.h>

#include <QTimer>

#include <chrono>
#include <optional>
#include <utility>

namespace {
constexpr auto MODEL_UPDATE_DELAY{std::chrono::milliseconds{250}};
} // namespace

PeerListModel::PeerListModel(NodeSession& session, QObject* parent, bool backend_ready)
    : QAbstractListModel(parent),
      m_session(session),
      m_refresh_task(session.nodeStrand(), execution::SingleFlightPolicy::Coalesce),
      m_backend_ready(backend_ready)
{
    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &PeerListModel::refresh);
    m_timer->setInterval(MODEL_UPDATE_DELAY);

    refresh();
}

PeerListModel::~PeerListModel()
{
    beginShutdown();
}

void PeerListModel::startAutoRefresh()
{
    if (m_stopping) return;
    m_auto_refresh_requested = true;
    if (m_backend_ready) m_timer->start();
}

void PeerListModel::stopAutoRefresh()
{
    m_auto_refresh_requested = false;
    m_timer->stop();
}

void PeerListModel::backendInitialized()
{
    if (m_stopping || m_backend_ready) return;
    m_backend_ready = true;
    refresh();
    if (m_auto_refresh_requested) m_timer->start();
}

void PeerListModel::beginShutdown()
{
    m_stopping = true;
    stopAutoRefresh();
    m_refresh_task.stop();
}

int PeerListModel::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid()) return 0;
    return static_cast<int>(m_peers_data.size());
}

QVariant PeerListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) return {};
    const CNodeCombinedStats& rec = m_peers_data.at(static_cast<size_t>(index.row()));

    switch (role) {
    case NetNodeId:
        return static_cast<qint64>(rec.nodeStats.nodeid);
    case Age:
        return PeerStatsUtil::FormatPeerAge(rec.nodeStats.m_connected);
    case Address:
        return QString::fromStdString(rec.nodeStats.m_addr_name);
    case Direction:
        return QString(rec.nodeStats.fInbound ? tr("Inbound") : tr("Outbound"));
    case ConnectionType:
        return PeerStatsUtil::ConnectionTypeToQString(rec.nodeStats.m_conn_type, /*prepend_direction=*/false);
    case Network:
        return PeerStatsUtil::NetworkToQString(rec.nodeStats.m_network);
    case Ping:
        return PeerStatsUtil::FormatPingTime(rec.nodeStats.m_min_ping_time);
    case Sent:
        return PeerStatsUtil::FormatBytes(rec.nodeStats.nSendBytes);
    case Received:
        return PeerStatsUtil::FormatBytes(rec.nodeStats.nRecvBytes);
    case Subversion:
        return QString::fromStdString(rec.nodeStats.cleanSubVer);
    case Transport:
        return PeerStatsUtil::TransportToQString(rec.nodeStats.m_transport_type);
    case StatsRole:
        return QVariant::fromValue(&rec);
    }

    return {};
}

QHash<int, QByteArray> PeerListModel::roleNames() const
{
    QHash<int, QByteArray> roles;
    roles[NetNodeId] = "nodeId";
    roles[Age] = "age";
    roles[Address] = "address";
    roles[Direction] = "direction";
    roles[ConnectionType] = "connectionType";
    roles[Network] = "network";
    roles[Ping] = "ping";
    roles[Sent] = "sent";
    roles[Received] = "received";
    roles[Subversion] = "subversion";
    roles[Transport] = "transport";
    roles[StatsRole] = "stats";
    return roles;
}

Qt::ItemFlags PeerListModel::flags(const QModelIndex& index) const
{
    if (!index.isValid()) return Qt::NoItemFlags;
    return Qt::ItemIsSelectable | Qt::ItemIsEnabled;
}

void PeerListModel::refresh()
{
    if (m_stopping || !m_backend_ready) return;
    m_refresh_task.run(
        [node = &m_session.unsafeNodeForStrand()]() -> std::optional<std::vector<CNodeCombinedStats>> {
            interfaces::Node::NodesStats nodes_stats;
            if (!node->getNodesStats(nodes_stats)) return std::nullopt;
            std::vector<CNodeCombinedStats> result;
            result.reserve(nodes_stats.size());
            for (const auto& node_stats : nodes_stats) {
                result.push_back(CNodeCombinedStats{std::get<0>(node_stats), std::get<2>(node_stats), std::get<1>(node_stats)});
            }
            return result;
        },
        [this](std::optional<std::vector<CNodeCombinedStats>> next) {
            if (m_stopping || !next) return;
            applyPeers(std::move(*next));
        });
}

void PeerListModel::applyPeers(std::vector<CNodeCombinedStats> next)
{
    struct Hooks {
        PeerListModel* self;
        bool exists() const { return true; }
        bool alive() const { return true; }
        void beginInsert(int first, int last) { self->beginInsertRows({}, first, last); }
        void endInsert() { self->endInsertRows(); }
        void beginRemove(int first, int last) { self->beginRemoveRows({}, first, last); }
        void endRemove() { self->endRemoveRows(); }
        void emitChanged(int first, int last)
        {
            Q_EMIT self->dataChanged(self->index(first, 0), self->index(last, 0));
        }
        bool reorder(const std::function<void()>& apply, const std::vector<int>& old_to_new)
        {
            Q_EMIT self->layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
            const auto persistent = self->persistentIndexList();
            QModelIndexList updated;
            updated.reserve(persistent.size());
            for (const auto& idx : persistent) {
                const int old_row = idx.row();
                const int new_row = (old_row >= 0 && static_cast<size_t>(old_row) < old_to_new.size())
                    ? old_to_new[static_cast<size_t>(old_row)]
                    : -1;
                updated.push_back(new_row >= 0 ? self->index(new_row, idx.column()) : QModelIndex{});
            }
            apply();
            self->changePersistentIndexList(persistent, updated);
            Q_EMIT self->layoutChanged({}, QAbstractItemModel::VerticalSortHint);
            return true;
        }
    };
    // Always treat surviving peers as updated so dynamic age/traffic/ping roles refresh.
    listdiff::ApplyKeyed(
        m_peers_data, std::move(next),
        [](const CNodeCombinedStats& s) { return s.nodeStats.nodeid; },
        [](const CNodeCombinedStats&, const CNodeCombinedStats&) { return false; },
        Hooks{this});
}
