// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_MODELS_PAYMENTIMPORTOPERATION_H
#define BITCOIN_QML_MODELS_PAYMENTIMPORTOPERATION_H
#include <qml/paymentimport.h>
#include <QObject>
#include <qml/models/fileexportoperation.h>
#include <qml/models/sendimportinterface.h>
class BitcoinUriModel;
class WalletModel;
class SendRecipient;
class PaymentImportOperation final : public ImportOperation
{
    Q_OBJECT
    Q_PROPERTY(quint64 requestId READ requestId CONSTANT)
    Q_PROPERTY(PaymentImportOperation::State state READ state NOTIFY changed)
    Q_PROPERTY(PaymentImportOperation::SourceKind sourceKind READ sourceKind NOTIFY changed)
    Q_PROPERTY(PaymentImportOperation::Outcome outcome READ outcome NOTIFY changed)
    Q_PROPERTY(bool pending READ pending NOTIFY changed)
    Q_PROPERTY(bool canApply READ canApply NOTIFY changed)
    Q_PROPERTY(bool canReview READ canReview NOTIFY changed)
    Q_PROPERTY(bool canRecheck READ canRecheck NOTIFY changed)
    Q_PROPERTY(quint64 promptId READ promptId NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QString address READ address NOTIFY changed)
    Q_PROPERTY(QString publicLabel READ publicLabel NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(bool hasAmount READ hasAmount NOTIFY changed)
    Q_PROPERTY(qint64 amount READ amount NOTIFY changed)
    Q_PROPERTY(FileSaveOperation* fileExportOperation READ fileExportOperation NOTIFY exportChanged)
public:
    enum class State { Empty, Reading, Analyzing, Inspecting, AwaitingReplacement, Applying, CreatingReview,
        Rechecking, Applied, ReviewOpened, Failed, Closing, Closed };
    Q_ENUM(State)
    enum class SourceKind { UnknownSource, PaymentSource, PsbtSource };
    Q_ENUM(SourceKind)
    enum class Outcome { NoOutcome, AppliedOutcome, ReviewOpenedOutcome, RejectedOutcome, StaleOutcome, UnknownOutcome };
    Q_ENUM(Outcome)
    ~PaymentImportOperation() override;
    // Synchronous start/lifetime boundary. Update is a separate turn.
    void close();
    quint64 requestId() const { return m_identity; }
    State state() const { return static_cast<State>(m_snapshot.phase); }
    SourceKind sourceKind() const { return static_cast<SourceKind>(m_snapshot.kind); }
    Outcome outcome() const;
    bool pending() const override { return m_snapshot.pending; }
    bool applied() const override { return state() == State::Applied; }
    bool reviewOpened() const override { return state() == State::ReviewOpened; }
    bool offersPayment() const override { return state() == State::Inspecting && sourceKind() == SourceKind::PaymentSource && canApply() && !matchesExistingRequest(); }
    bool canApply() const { return !m_closed && m_snapshot.can_apply; }
    bool canReview() const { return !m_closed && m_snapshot.can_review; }
    bool canExport() const { return !m_closed && m_snapshot.can_export; }
    bool canRecheck() const { return m_snapshot.can_recheck; }
    quint64 promptId() const override { return m_snapshot.prompt ? m_snapshot.prompt->id : 0; }
    quint64 resultId() const { return m_snapshot.result ? m_snapshot.result->result : 0; }
    QString resultKey() const override { return resultId() ? QString::number(m_identity) + QLatin1Char(':') + QString::number(resultId()) : QString{}; }
    QString error() const override { return m_transport_error.isEmpty() ? m_snapshot.error : m_transport_error; }
    QString address() const { return m_snapshot.inspection ? m_snapshot.inspection->payment.address : QString{}; }
    QString publicLabel() const { return m_snapshot.inspection ? m_snapshot.inspection->payment.label : QString{}; }
    QString message() const override { return m_snapshot.inspection ? m_snapshot.inspection->payment.message : QString{}; }
    bool hasAmount() const { return m_snapshot.inspection && m_snapshot.inspection->payment.amount.has_value(); }
    qint64 amount() const { return hasAmount() ? *m_snapshot.inspection->payment.amount : 0; }
    bool matchesExistingRequest() const { return m_snapshot.target && m_snapshot.target->matches_request; }
    QString exportId() const;
    FileExportOperation* fileExportOperation() const { return m_export; }
    bool requestSaveOriginal(const QString& export_id, const QString& path);
    void chooseTarget(WalletModel* wallet, SendRecipient* recipient);
    Q_INVOKABLE void retry();
    Q_INVOKABLE void use() override;
    Q_INVOKABLE void apply();
    void openReview();
    Q_INVOKABLE void replace(quint64 prompt) override;
    void keepDraft(quint64 prompt);
    Q_INVOKABLE void recheck();
    Q_INVOKABLE bool requestFile(const QUrl& file) override;
    Q_INVOKABLE void cancel() override;
Q_SIGNALS:
    void exportChanged();
private:
    friend class BitcoinUriModel;
    PaymentImportOperation(quint64 identity, QObject* parent) : ImportOperation(parent), m_identity(identity) {}
    void project(paymentimport::Snapshot snapshot);
    const quint64 m_identity;
    bool m_closed{false}, m_input_started{false};
    QString m_transport_error;
    void command(const std::function<execution::SubmitResult(paymentimport::Service&)>& submit);
    backup::Services m_export_services;
    FileExportOperation* m_export{nullptr};
    paymentimport::Snapshot m_snapshot;
    std::shared_ptr<paymentimport::Service> m_owner;
};
#endif // BITCOIN_QML_MODELS_PAYMENTIMPORTOPERATION_H
