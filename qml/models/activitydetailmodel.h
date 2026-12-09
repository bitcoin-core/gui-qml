// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_MODELS_ACTIVITYDETAILMODEL_H
#define BITCOIN_QML_MODELS_ACTIVITYDETAILMODEL_H

#include <qml/models/activitysnapshot.h>
#include <qml/models/activityreader.h>
#include <qml/snapshotquery.h>
#include <QAbstractItemModel>
#include <QPointer>
#include <QVariantMap>

class TransactionActivityModel;
class ActivityValueListModel;

class ActivityDetailModel final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString transactionId READ transactionId WRITE setTransactionId NOTIFY transactionIdChanged)
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
    Q_PROPERTY(State state READ state NOTIFY transactionDetailsChanged)
    Q_PROPERTY(bool pending READ pending NOTIFY transactionDetailsChanged)
    Q_PROPERTY(QString error READ error NOTIFY transactionDetailsChanged)
    Q_PROPERTY(QVariantMap selectedTransactionDetails READ selectedTransactionDetails NOTIFY transactionDetailsChanged)
    Q_PROPERTY(QAbstractItemModel* detailInputs READ detailInputs CONSTANT)
    Q_PROPERTY(QAbstractItemModel* detailOutputs READ detailOutputs CONSTANT)
    Q_PROPERTY(QAbstractItemModel* detailActions READ detailActions CONSTANT)
    Q_PROPERTY(QAbstractItemModel* rawTransactionLines READ rawTransactionLines CONSTANT)
    Q_PROPERTY(QAbstractItemModel* entryDocument READ entryDocument CONSTANT)
    Q_PROPERTY(bool entryDetailsBusy READ entryDetailsBusy NOTIFY entryDetailsChanged)
    Q_PROPERTY(QString entryDetailsError READ entryDetailsError NOTIFY entryDetailsChanged)
    Q_PROPERTY(bool copyPending READ copyPending NOTIFY copyChanged)
    Q_PROPERTY(QString copyError READ copyError NOTIFY copyChanged)
public:
    enum State { Inactive, Idle, Loading, Ready, Failed, Closed };
    Q_ENUM(State)
    explicit ActivityDetailModel(TransactionActivityModel& source, QObject* owner);
    ~ActivityDetailModel() override;
    QString transactionId() const { return m_txid; }
    bool active() const { return m_active_interest && !m_closed; }
    State state() const {
        if (m_closed) return Closed;
        if (!active()) return Inactive;
        if (m_pending) return Loading;
        if (!m_error.isEmpty()) return Failed;
        return m_full && hasCurrentSnapshot() ? Ready : Idle;
    }
    bool pending() const { return m_pending && active(); }
    QString error() const { return m_error; }
    void setTransactionId(const QString& txid);
    void setActive(bool active);
    QVariantMap selectedTransactionDetails() const;
    QAbstractItemModel* detailInputs();
    QAbstractItemModel* detailOutputs();
    QAbstractItemModel* detailActions();
    QAbstractItemModel* rawTransactionLines();
    QAbstractItemModel* entryDocument();
    bool entryDetailsBusy() const { return bool(m_entry_operation) && !m_closed; }
    QString entryDetailsError() const { return m_entry_error; }
    Q_INVOKABLE void reload();
    Q_INVOKABLE quint64 requestEntryDetails(const QString& side, int row);
    bool copyPending() const { return m_copy_handle != 0; }
    QString copyError() const { return m_copy_error; }
    //! Copies this view's raw transaction to the clipboard. Another
    //! transaction or a hidden view clears the copy state.
    Q_INVOKABLE bool copyRawTransaction();
    void close();
Q_SIGNALS:
    void transactionIdChanged();
    void activeChanged();
    void transactionDetailsChanged();
    void entryDetailsChanged();
    void copyChanged();
    void rawTransactionCopied();
private:
    struct Input;
    struct Snapshot { quint64 generation{0}; quint64 transaction_revision{0};
        std::shared_ptr<const activityview::Hold> hold;
        std::weak_ptr<const activityview::Snapshot> source_snapshot; };
    void onSourceSnapshotChanged();
    void refresh(bool preserve_rows = false);
    void clearCopy();
    void finishCopy(quint64 copy_id, bool copied);
    quint64 startCopy();
    void start();
    void startPreview();
    std::shared_ptr<Input> captureInput();
    static Snapshot prepare(const std::shared_ptr<Input>& input);
    void publish();
    void publishPreview();
    void publishEntry();
    bool publishRows(bool quiet = false);
    void clearRows(bool quiet);
    bool hasCurrentSnapshot() const {
        return m_hold && m_hold->snapshot && m_hold->snapshot->selected_txid == m_txid;
    }
    QPointer<TransactionActivityModel> m_source;
    quint64 m_copy_handle{0};
    QString m_copy_error;
    const std::shared_ptr<walletopening::Session> m_opening;
    const std::function<void(std::function<void()>)> m_post;
    std::shared_ptr<execution::AsyncCommand<Snapshot>> m_operation;
    std::shared_ptr<execution::AsyncCommand<Snapshot>> m_preview_operation;
    std::shared_ptr<execution::AsyncCommand<Snapshot>> m_entry_operation;
    std::shared_ptr<const activityview::Hold> m_hold;
    std::weak_ptr<const activityview::Snapshot> m_source_snapshot;
    std::unique_ptr<ActivityValueListModel> m_inputs, m_outputs, m_actions, m_raw, m_document;
    QString m_txid, m_error, m_entry_error;
    quint64 m_generation{0}, m_entry_generation{0}, m_copy_id{0}, m_operation_native_revision{0};
    bool m_closed{false}, m_active_interest{false}, m_pending{false}, m_full{false}, m_had_full{false}, m_again{false}, m_publishing{false}, m_refresh_queued{false};
};
/** A transaction detail page's view of one wallet's activity. The page
 * declares it and binds the transaction and its visibility; the controller
 * owns the detail model for the current source and replaces it when the page
 * moves to another wallet. */
class ActivityDetailController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(TransactionActivityModel* source READ source WRITE setSource NOTIFY sourceChanged)
    Q_PROPERTY(QString transactionId READ transactionId WRITE setTransactionId NOTIFY transactionIdChanged)
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
    Q_PROPERTY(ActivityDetailModel* detail READ detail NOTIFY detailChanged)
public:
    explicit ActivityDetailController(QObject* parent = nullptr) : QObject(parent) {}
    TransactionActivityModel* source() const { return m_source; }
    void setSource(TransactionActivityModel* source);
    QString transactionId() const { return m_txid; }
    void setTransactionId(const QString& txid);
    bool active() const { return m_active; }
    void setActive(bool active);
    ActivityDetailModel* detail() const { return m_detail; }
Q_SIGNALS:
    void sourceChanged();
    void transactionIdChanged();
    void activeChanged();
    void detailChanged();
private:
    QPointer<TransactionActivityModel> m_source;
    QPointer<ActivityDetailModel> m_detail;
    QString m_txid;
    bool m_active{false};
};

#endif // BITCOIN_QML_MODELS_ACTIVITYDETAILMODEL_H
