// Copyright (c) 2011-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_PEERLISTMODEL_H
#define BITCOIN_QML_MODELS_PEERLISTMODEL_H

#include <net.h>
#include <net_processing.h>
#include <qml/asynctask.h>
#include <qml/nodesession.h>

#include <QAbstractListModel>
#include <QModelIndex>
#include <QStringList>
#include <QVariant>

#include <vector>

QT_BEGIN_NAMESPACE
class QTimer;
QT_END_NAMESPACE

struct CNodeCombinedStats {
    CNodeStats nodeStats;
    CNodeStateStats nodeStateStats;
    bool fNodeStateStatsAvailable;
};
Q_DECLARE_METATYPE(const CNodeCombinedStats*)

namespace listdiff { struct ModelAccess; }

class PeerListModel : public QAbstractListModel
{
    Q_OBJECT

public:
    explicit PeerListModel(NodeSession& session, QObject* parent, bool backend_ready = true);
    void backendInitialized();
    ~PeerListModel() override;

    Q_INVOKABLE
    void startAutoRefresh();
    Q_INVOKABLE
    void stopAutoRefresh();
    void beginShutdown();

    enum Role {
        StatsRole = Qt::UserRole,
        NetNodeId = Qt::UserRole + 1,
        Age,
        Address,
        Direction,
        ConnectionType,
        Network,
        Ping,
        Sent,
        Received,
        Subversion,
        Transport,
    };

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;

public Q_SLOTS:
    void refresh();

private:
    friend struct listdiff::ModelAccess;
    void applyPeers(std::vector<CNodeCombinedStats> next);

    std::vector<CNodeCombinedStats> m_peers_data{};
    NodeSession& m_session;
    execution::AsyncTask m_refresh_task;
    QTimer* m_timer{nullptr};
    bool m_stopping{false};
    bool m_backend_ready;
    bool m_auto_refresh_requested{false};
};

#endif // BITCOIN_QML_MODELS_PEERLISTMODEL_H
