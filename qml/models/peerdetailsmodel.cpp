// Copyright (c) 2024-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/peerdetailsmodel.h>

PeerDetailsModel::PeerDetailsModel(const CNodeCombinedStats* nodeStats, PeerListModel* parent)
    : QObject(parent),
      m_node_id{static_cast<int>(nodeStats->nodeStats.nodeid)},
      m_addr{nodeStats->nodeStats.addr},
      m_combinedStats{*nodeStats},
      m_model{parent}
{
    connect(parent, &PeerListModel::rowsRemoved, this, &PeerDetailsModel::syncFromModel);
    connect(parent, &PeerListModel::dataChanged, this, &PeerDetailsModel::syncFromModel);
    connect(parent, &PeerListModel::layoutChanged, this, &PeerDetailsModel::syncFromModel);
    connect(parent, &PeerListModel::modelReset, this, &PeerDetailsModel::syncFromModel);
}

void PeerDetailsModel::syncFromModel()
{
    if (m_disconnected || !m_model) return;

    for (int row = 0; row < m_model->rowCount(); ++row) {
        const QModelIndex idx = m_model->index(row, 0);
        if (m_model->data(idx, PeerListModel::NetNodeId).toInt() == m_node_id) {
            if (const auto* stats = m_model->data(idx, PeerListModel::StatsRole).value<const CNodeCombinedStats*>()) {
                m_combinedStats = *stats;
                if (m_combinedStats.fNodeStateStatsAvailable) {
                    Q_EMIT dataChanged();
                }
            }
            return;
        }
    }

    m_disconnected = true;
    Q_EMIT disconnected();
}
