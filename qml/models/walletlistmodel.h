// Copyright (c) 2024 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_WALLETLISTMODEL_H
#define BITCOIN_QML_MODELS_WALLETLISTMODEL_H

#include <qml/guithread.h>
#include <qml/walletlist.h>
#include <QAbstractListModel>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QString>

class WalletModel;
Q_MOC_INCLUDE("qml/models/walletmodel.h")

namespace interfaces {
class Node;
}

class WalletListModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(bool walletDirLoaded READ walletDirLoaded NOTIFY walletDirLoadedChanged)
    Q_PROPERTY(QString readError READ readError NOTIFY stateChanged)
    Q_PROPERTY(ReaderPhase phase READ phase NOTIFY stateChanged)
    Q_PROPERTY(bool fresh READ fresh NOTIFY stateChanged)

public:
    enum class LoadState {
        Closed    = 0,
        Open      = 1,
        Loading   = 2,
        LoadError = 3,
    };
    Q_ENUM(LoadState)
    enum class ReaderPhase { Idle, Scheduled, Reading, ReadingWithPendingWork, Applying, Current, Failed, Stopping, Stopped };
    Q_ENUM(ReaderPhase)
    enum class BackendAvailability { Uninitialized, Available, Disabled, Unavailable };
    Q_ENUM(BackendAvailability)

    WalletListModel(interfaces::Node& node, QObject *parent = nullptr);
    WalletListModel(interfaces::Node& node, execution::Executor& executor, guithread::Post post, QObject* parent = nullptr);
    ~WalletListModel() override;
    void close();
    void whenClosed(std::function<void()> done);
    bool updatePending() const { return m_pending; }
    QString readError() const { return m_error; }
    ReaderPhase phase() const { return m_phase; }
    bool fresh() const { return m_fresh; }
    BackendAvailability backendAvailability() const { return m_availability; }

    enum Roles {
        NameRole = Qt::UserRole + 1,
        FormatRole,
        DisplayNameRole,
        LoadStateRole,
        ErrorMessageRole,
        BalanceRole,
        KeySchemeKindRole,
        WalletSectionRole,
        BalanceSatoshiRole,
        BalanceKnownRole,
        WalletIdRole,
        OpenWalletRole,
        OperationIdRole,
        RowErrorRole,
    };

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;
    bool walletDirLoaded() const { return m_wallet_dir_loaded; }

Q_SIGNALS:
    void walletListChanged(bool has_wallets);
    void walletDirLoadedChanged();
    void stateChanged();

public Q_SLOTS:
    void listWalletDir();
    void setWalletLoadState(const QString& name, LoadState state, const QString& error = {});
    void setDisplayUnit(int unit);
    void setWalletInfo(const QString& name, qint64 balance, int keySchemeKind, bool balanceKnown = true);
    void refreshDisplayNames();
    void refresh();
    void setBackendAvailability(BackendAvailability availability);
    void setOpenWallet(const QString& walletId, WalletModel* wallet);
    void setOperationId(const QString& walletId, const QString& operationId);

private:
    WalletListModel(interfaces::Node& node, execution::Executor* executor, guithread::Post post, QObject* parent);
    struct OpenWalletBinding {
        QPointer<WalletModel> wallet;
        const WalletModel* identity{nullptr};
        QMetaObject::Connection destroyed;
    };
    void enqueue(walletlist::Input input);
    void observe(const walletlist::ReadResult& read_result);
    void publishSnapshot();
    void publishNotices(quint64 revision);
    std::shared_ptr<walletlist::Reader> m_reader;
    std::shared_ptr<const walletlist::Snapshot> m_visible;
    QHash<QString, OpenWalletBinding> m_open_wallets;
    guithread::Post m_post;
    std::shared_ptr<execution::Executor> m_owned_executor;
    quint64 m_revision{0}, m_directory_epoch{0};
    size_t m_notice{0};
    bool m_pending{false}, m_stopping{false}, m_wallet_dir_loaded{false};
    bool m_fresh{false};
    ReaderPhase m_phase{ReaderPhase::Idle};
    BackendAvailability m_availability{BackendAvailability::Available};
    QString m_error;
};

#endif // BITCOIN_QML_MODELS_WALLETLISTMODEL_H
