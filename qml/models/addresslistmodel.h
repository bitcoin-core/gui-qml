// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_ADDRESSLISTMODEL_H
#define BITCOIN_QML_MODELS_ADDRESSLISTMODEL_H

#include <qml/asynctask.h>
#include <qml/walletsession.h>

#include <consensus/amount.h>

#include <QAbstractListModel>
#include <QString>
#include <QVariantList>

#include <memory>
#include <vector>

class WalletQmlModel;

namespace listdiff { struct ModelAccess; }

class AddressListModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(Category category READ category WRITE setCategory NOTIFY categoryChanged)
    Q_PROPERTY(QVariantList categoryOptions READ categoryOptions CONSTANT)
    Q_PROPERTY(bool showUsed READ showUsed WRITE setShowUsed NOTIFY showUsedChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    enum Category {
        SingleUse,
        Change
    };
    Q_ENUM(Category)

    enum AddressRoles {
        AddressRole = Qt::UserRole + 1,
        FormattedAddressRole,
        EllipsesAddressRole,
        LabelRole,
        CategoryRole,
        UsedRole,
        CurrentBalanceRole,
        DisplayAmountRole,
        HasAmountRole,
        ScriptTypeRole,
        CanEditLabelRole,
        CanCreatePaymentRequestRole
    };

    explicit AddressListModel(WalletQmlModel* parent = nullptr);
    ~AddressListModel() override;

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    int count() const;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    Category category() const;
    void setCategory(Category category);
    QVariantList categoryOptions() const;
    bool showUsed() const;
    void setShowUsed(bool show_used);
    void setDisplayUnit(int unit);
    void stop();

    Q_INVOKABLE void refresh();
    Q_INVOKABLE bool setAddressLabel(const QString& address, const QString& label);
    Q_INVOKABLE QString addressAt(int row) const;

Q_SIGNALS:
    void categoryChanged();
    void showUsedChanged();
    void countChanged();

private:
    friend struct listdiff::ModelAccess;
    struct AddressEntry {
        QString address;
        QString label;
        Category category{SingleUse};
        bool used{false};
        CAmount current_balance{0};
        QString script_type;
        bool can_edit_label{false};
        bool can_create_payment_request{false};

        bool operator==(const AddressEntry&) const = default;
    };

    struct Snapshot {
        std::vector<AddressEntry> receive_entries;
        std::vector<AddressEntry> change_entries;
    };

    void rebuildVisible();
    static Snapshot CollectSnapshot(interfaces::Wallet& wallet);

    WalletQmlModel* m_wallet_model{nullptr};
    std::shared_ptr<WalletSession> m_session;
    std::unique_ptr<execution::AsyncTask> m_refresh_task;
    std::vector<AddressEntry> m_all_receive;
    std::vector<AddressEntry> m_all_change;
    std::vector<AddressEntry> m_entries;
    Category m_category{SingleUse};
    bool m_show_used{false};
    bool m_stopped{false};
    int m_display_unit{0};
};

#endif // BITCOIN_QML_MODELS_ADDRESSLISTMODEL_H
