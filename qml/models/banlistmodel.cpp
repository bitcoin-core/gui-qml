// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/banlistmodel.h>

#include <interfaces/node.h>
#include <net_types.h>
#include <qml/models/sortedlistdiff.h>

#include <QDateTime>
#include <QLocale>

#include <string>
#include <utility>

BanListModel::BanListModel(NodeSession& session, QObject* parent, bool backend_ready)
    : QAbstractListModel(parent),
      m_session(session),
      m_refresh_task(session.nodeStrand(), execution::SingleFlightPolicy::Coalesce),
      m_unban_task(session.nodeStrand(), execution::SingleFlightPolicy::RejectIfBusy),
      m_backend_ready(backend_ready)
{
}

BanListModel::~BanListModel()
{
    beginShutdown();
}

void BanListModel::backendInitialized()
{
    if (m_stopping || m_backend_ready) return;
    m_backend_ready = true;
    refresh();
}

void BanListModel::beginShutdown()
{
    m_stopping = true;
    m_refresh_task.stop();
    m_unban_task.stop();
}

int BanListModel::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid()) return 0;
    return static_cast<int>(m_ban_list.size());
}

QVariant BanListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) return {};
    const BanListEntry& entry = m_ban_list.at(static_cast<size_t>(index.row()));
    switch (static_cast<BanRoles>(role)) {
    case BanRoles::AddressRole:
        return QString::fromStdString(entry.subnet.ToString());
    case BanRoles::BanUntilRole: {
        QDateTime dt = QDateTime::fromSecsSinceEpoch(entry.ban_entry.nBanUntil);
        return QLocale::system().toString(dt, QStringLiteral("MMMM d, yyyy h:mm AP"));
    }
    }
    return {};
}

QHash<int, QByteArray> BanListModel::roleNames() const
{
    return {
        {static_cast<int>(BanRoles::AddressRole), "address"},
        {static_cast<int>(BanRoles::BanUntilRole), "banUntil"},
    };
}

bool BanListModel::unbanAt(int row)
{
    if (m_stopping || !m_backend_ready || row < 0 || row >= rowCount()) return false;
    const CSubNet subnet = m_ban_list.at(static_cast<size_t>(row)).subnet;
    return m_unban_task.run(
        [node = &m_session.unsafeNodeForStrand(), subnet] {
            return node->unban(subnet);
        },
        [this](bool success) {
            if (m_stopping) return;
            Q_EMIT unbanFinished(success);
            if (success) refresh();
        });
}

void BanListModel::refresh()
{
    if (m_stopping || !m_backend_ready) return;
    m_refresh_task.run(
        [node = &m_session.unsafeNodeForStrand()] {
            banmap_t ban_map;
            node->getBanned(ban_map);
            std::vector<BanListEntry> entries;
            entries.reserve(ban_map.size());
            for (const auto& [subnet, entry] : ban_map) {
                entries.push_back(BanListEntry{subnet, entry});
            }
            return entries;
        },
        [this](std::vector<BanListEntry> next) {
            if (m_stopping) return;
            applyBanList(std::move(next));
        });
}

void BanListModel::applyBanList(std::vector<BanListEntry> next)
{
    struct Hooks {
        BanListModel* self;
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
    const int old_count = count();
    listdiff::ApplyKeyed(
        m_ban_list, std::move(next),
        [](const BanListEntry& e) { return e.subnet.ToString(); },
        [](const BanListEntry& a, const BanListEntry& b) {
            return a.subnet == b.subnet && a.ban_entry.nBanUntil == b.ban_entry.nBanUntil;
        },
        Hooks{this});
    if (count() != old_count) {
        Q_EMIT countChanged();
    }
}
