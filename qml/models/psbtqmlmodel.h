// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_PSBTQMLMODEL_H
#define BITCOIN_QML_MODELS_PSBTQMLMODEL_H

#include <qml/psbtwork.h>
#include <qml/snapshotquery.h>
#include <qml/walletopening.h>
#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>
#include <mutex>

namespace psbtdocument { class Store; }
namespace interfaces { class Node; }

class PsbtQmlModel : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool loaded READ loaded NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QStringList summary READ summary NOTIFY changed)
    Q_PROPERTY(bool canSign READ canSign NOTIFY changed)
    Q_PROPERTY(bool canBroadcast READ canBroadcast NOTIFY changed)
    Q_PROPERTY(bool complete READ complete NOTIFY changed)
    Q_PROPERTY(QString matchedTxid READ matchedTxid NOTIFY changed)
    Q_PROPERTY(Phase phase READ phase NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool submitted READ submitted NOTIFY changed)
public:
    enum class Phase { Idle, Pending, Ready, Failed, NeedsUnlock, Uncertain, Stale, Closed, Unverified };
    Q_ENUM(Phase)
    enum class NodeReadiness { Unknown, NoKnownObstacle, Blocked };
    Q_ENUM(NodeReadiness)
    // A raw Wallet argument records the expected context only. Wallet work is
    // rejected until composition supplies the retained opening below. Node must
    // outlive this model's queued work (the app-wide Node service).
    explicit PsbtQmlModel(bool wallet_expected, interfaces::Node* node, QObject* parent = nullptr);
    ~PsbtQmlModel() override;
    void configureSession(std::shared_ptr<walletopening::Session> opening, psbtfee::Services services);
    void setFeeServices(psbtfee::Services services);
    void setNode(interfaces::Node* node);
    void close();
    void detachWallet();
    bool loaded() const { return bool(m_snapshot && m_snapshot->document); }
    QString status() const { return m_status; }
    QString error() const;
    QStringList summary() const { return m_summary_window; }
    int summaryCount() const { return m_snapshot ? m_snapshot->summary_count : 0; }
    int summaryOffset() const { return m_summary_offset; }
    bool summaryPending() const { return m_summary_pending; }
    QString summaryError() const { return m_summary_error; }
    bool canSign() const { return !busy() && !m_closed && m_phase != Phase::Uncertain && !m_signing_blocked && m_snapshot && m_snapshot->can_sign; }
    bool canBroadcast() const { return !busy() && !m_closed && m_snapshot && m_snapshot->can_broadcast && !m_broadcast_blocked; }
    NodeReadiness nodeReadiness() const { return m_snapshot ? static_cast<NodeReadiness>(m_snapshot->node_state) : NodeReadiness::Unknown; }
    bool complete() const { return m_snapshot && m_snapshot->complete; }
    bool signaturesVerified() const { return m_snapshot && m_snapshot->signature_state == psbtwork::SignatureState::Verified; }
    int unsignedInputCount() const { return m_snapshot ? m_snapshot->unsigned_inputs : 0; }
    int couldSignInputCount() const { return m_snapshot ? m_snapshot->could_sign : 0; }
    QString matchedTxid() const { return m_matched_txid; }
    Phase phase() const { return m_phase; }
    bool busy() const { return bool(m_active); }
    quint64 operationId() const { return m_operation_id; }
    quint64 documentGeneration() const { return m_generation; }
    QString submittedTxid() const;
    bool submitted() const;
    quint64 requestLoadFromFile(const QString& path);
    QString unverifiedResultId() const;
    quint64 requestSign();
    quint64 requestSignWithPassphrase(const QString& passphrase);
    quint64 requestBroadcast();
    quint64 requestCopyToClipboard();
    void requestSummaryWindow(int offset, int count = 128);
    Q_INVOKABLE void clear();
    void sign() { requestSign(); }
    void broadcast() { requestBroadcast(); }
    void refreshState(const QString& status_override = {});
    void retryUpdate();
    const PartiallySignedTransaction* psbt() const { return m_snapshot ? m_snapshot->document.get() : nullptr; }
    std::shared_ptr<const PartiallySignedTransaction> document() const
    {
        if (!m_snapshot || !m_snapshot->document) return {};
        if (m_snapshot_hold) return {m_snapshot_hold, m_snapshot->document.get()};
        return m_snapshot->document;
    }
    void setError(const QString& error);
    void setMatchedTxid(const QString& txid);
    // Worker/test-setup utilities. Model commands never call these on GUI.
    static QString LocalFilePath(const QString& path);
    static QString LoadPsbtFromFile(const QString& path, PartiallySignedTransaction& psbt);
    static QByteArray SerializePsbtRaw(const PartiallySignedTransaction& psbt);
    static QString PsbtErrorText(common::PSBTError error);
    static bool IsMultisigPsbtInput(const PartiallySignedTransaction& psbt, std::size_t index);
Q_SIGNALS:
    void changed();
    void finished(quint64 operation_id, quint64 document_generation);
private:
    quint64 start(psbtwork::Request request);
    void publish(quint64 operation, quint64 generation);
    void releaseSnapshot();
    void releaseQuarantine();
    void closeDocumentOwner();
    void closeSummaryQuery();
    void ensureServices();
    void prepareSummaryPaging();
    void ensureSummaryQuery();
    void publishSummaryPage(quint64 generation, quint64 epoch);
    struct SummaryRequestState;
    using Operation = execution::AsyncCommand<psbtwork::Result>;
    struct ActionStatus {
        std::mutex mutex;
        bool ready{false}, submitted{false};
        QString path, txid, error;
        void record(const psbtwork::Result& result) {
            std::lock_guard lock{mutex};
            ready = true; submitted = result.submitted;
            path = result.path; txid = result.txid; error = result.error;
        }
    };
    std::shared_ptr<ActionStatus> m_action_status, m_submission_status;
    std::shared_ptr<walletopening::Session> m_opening;
    psbtfee::Services m_services;
    std::shared_ptr<QObject> m_bridge;
    struct OwnedQueues;
    std::unique_ptr<OwnedQueues> m_owned_queues;
    interfaces::Node* m_node{nullptr};
    bool m_wallet_expected{false}, m_closed{false};
    std::shared_ptr<Operation> m_active;
    std::shared_ptr<void> m_active_hold, m_snapshot_hold, m_quarantine_hold;
    std::shared_ptr<const PartiallySignedTransaction> m_quarantined_document;
    quint64 m_quarantined_operation{0}, m_quarantined_generation{0};
    std::shared_ptr<const psbtwork::Snapshot> m_snapshot;
    std::shared_ptr<SummaryRequestState> m_summary_request_state;
    std::shared_ptr<execution::SnapshotQuery<psbtwork::SummaryPage>> m_summary_query;
    std::shared_ptr<psbtdocument::Store> m_document_owner;
    quint64 m_operation_id{0}, m_generation{0}, m_active_generation{0};
    quint64 m_summary_epoch{0}, m_summary_request_id{0};
    psbtwork::Kind m_active_kind{psbtwork::Kind::Inspect};
    Phase m_phase{Phase::Idle};
    QString m_status, m_error, m_matched_txid, m_submitted_txid;
    QString m_summary_error;
    QStringList m_summary_window;
    int m_summary_offset{0}, m_summary_size{128};
    bool m_summary_pending{false};
    bool m_submitted{false}, m_broadcast_blocked{false}, m_signing_blocked{false};
};
#endif // BITCOIN_QML_MODELS_PSBTQMLMODEL_H
