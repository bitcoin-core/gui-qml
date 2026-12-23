// Copyright (c) 2024-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_WALLETLISTMODEL_H
#define BITCOIN_QML_MODELS_WALLETLISTMODEL_H

#include <interfaces/wallet.h>
#include <qml/asynctask.h>
#include <qml/models/preferencesstore.h>
#include <qml/nodesession.h>

#include <QAbstractListModel>
#include <QHash>
#include <QPair>
#include <QSet>
#include <QString>

#include <atomic>
#include <memory>
#include <optional>
#include <vector>

namespace listdiff { struct ModelAccess; }

class WalletListModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(bool walletDirLoaded READ walletDirLoaded NOTIFY walletDirLoadedChanged)

public:
    enum class LoadState {
        Closed    = 0,
        Open      = 1,
        Loading   = 2,
        LoadError = 3,
    };
    Q_ENUM(LoadState)

    explicit WalletListModel(NodeSession& session, PreferencesStore& preferences, QObject* parent = nullptr);
    ~WalletListModel() override;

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
    };

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;
    bool walletDirLoaded() const { return m_wallet_dir_loaded; }

Q_SIGNALS:
    void walletListChanged(bool has_wallets);
    void walletDirLoadedChanged();

public Q_SLOTS:
    void listWalletDir();
    void setWalletLoadState(const QString& name, LoadState state, const QString& error = {});
    void setDisplayUnit(int unit);
    void setWalletInfo(const QString& name, qint64 balance, int keySchemeKind);
    void refreshDisplayNames();

private:
    friend struct listdiff::ModelAccess;
    struct Item {
        QString name;
        QString format;
        bool from_wallet_dir{false};
        std::optional<qint64> balance;
        int keySchemeKind{-1}; // Unknown until this wallet has been loaded.
    };

    bool itemLess(const Item& a, const Item& b) const;
    void sortItems(std::vector<Item>& items) const;
    bool applyUpdatedItems(std::vector<Item> updated_items);
    void updateLoadStateForAllRows();
    void emitTransientStateChanged();
    int rowForName(const QString& name) const;
    QString displayNameFor(const QString& path) const;

    NodeSession& m_session;
    PreferencesStore& m_preferences;
    execution::Strand m_strand;
    std::shared_ptr<std::atomic<WalletListModel*>> m_alive;
    execution::AsyncTask m_list_task;
    int m_display_unit{0};
    std::vector<Item> m_items;
    QHash<QString, QString> m_display_names;
    QSet<QString> m_open_wallet_names;
    std::optional<QString> m_loading_wallet;
    std::optional<QPair<QString, QString>> m_load_error;
    bool m_wallet_dir_loaded{false};
};

#endif // BITCOIN_QML_MODELS_WALLETLISTMODEL_H
