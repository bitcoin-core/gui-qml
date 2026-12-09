// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_MODELS_WALLETLIFECYCLEOPERATION_H
#define BITCOIN_QML_MODELS_WALLETLIFECYCLEOPERATION_H
#include <qml/walletcreation.h>
#include <qml/walletrestoration.h>
#include <qml/walletlifecycleoperationinterface.h>
#include <QAbstractListModel>
#include <QObject>
#include <QPointer>
#include <QQmlListProperty>
class WalletModel;
Q_MOC_INCLUDE("qml/models/walletmodel.h")
class WalletCreationModel;
class WalletLifecycleOperation;
class WalletLifecycleOperationPrompt final : public QObject {
    Q_OBJECT
    Q_PROPERTY(Kind kind READ kind CONSTANT)
    Q_PROPERTY(QString title READ title NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(WalletLifecycleOperationError error READ error NOTIFY changed)
public:
    enum Kind { Confirmation, Passphrase }; Q_ENUM(Kind)
    enum Response { Decline, Confirm }; Q_ENUM(Response)
    WalletLifecycleOperationPrompt(WalletLifecycleOperation* operation, QString id, Kind kind);
    QString promptId() const;
    QString operationId() const;
    Kind kind() const;
    QString title() const;
    QString message() const;
    bool busy() const;
    WalletLifecycleOperationError error() const;
    Q_INVOKABLE WalletActionResult confirm() { return answer(m_id, Confirm); }
    Q_INVOKABLE WalletActionResult submit(const QString& secret) { return submitSecret(m_id, secret); }
    Q_INVOKABLE WalletActionResult decline() { return dismiss(m_id); }
    //! Answers prompt \p prompt; refused unless it is this prompt.
    WalletActionResult answer(const QString& prompt, Response response);
    WalletActionResult submitSecret(const QString& prompt, const QString& secret);
    WalletActionResult dismiss(const QString& prompt);
    void refresh();
Q_SIGNALS:
    void changed();
private:
    WalletLifecycleOperation* const m_operation;
    WalletLifecycleOperationError m_submission_error;
    const QString m_id;
    const Kind m_kind;
    bool m_submitting{false};
};
class WalletLifecycleOperationText final : public QAbstractListModel {
    Q_OBJECT
public:
    WalletLifecycleOperationText(bool warning, QObject* parent);
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;
    void bind(std::shared_ptr<walletcreation::OperationService> owner);
    void refresh();
private:
    QString text() const;
    const bool m_warning;
    std::shared_ptr<walletcreation::OperationService> m_owner;
};
class WalletLifecycleOperation final : public QObject, public WalletLifecycleOperationInterface {
    Q_OBJECT
    Q_INTERFACES(WalletLifecycleOperationInterface)
    Q_PROPERTY(OperationKind kind READ kind CONSTANT)
    Q_PROPERTY(Kind creationKind READ qmlCreationKind CONSTANT)
    Q_PROPERTY(QString submittedName READ submittedName CONSTANT)
    Q_PROPERTY(QString targetWalletId READ targetWalletId NOTIFY changed)
    Q_PROPERTY(Phase phase READ phase NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool terminal READ terminal NOTIFY changed)
    Q_PROPERTY(bool outcomeKnown READ outcomeKnown NOTIFY changed)
    Q_PROPERTY(bool accepted READ accepted CONSTANT)
    Q_PROPERTY(WalletLifecycleOperationError error READ error NOTIFY changed)
    Q_PROPERTY(WalletLifecycleOperationResult result READ result NOTIFY changed)
    Q_PROPERTY(WalletModel* resultWallet READ resultWallet NOTIFY changed)
    Q_PROPERTY(QQmlListProperty<WalletModel> resultWallets READ resultWallets NOTIFY changed)
    Q_PROPERTY(bool canOpenResult READ canOpenResult NOTIFY changed)
    Q_PROPERTY(bool canRecheck READ canRecheck NOTIFY changed)
    Q_PROPERTY(bool encrypted READ encrypted CONSTANT)
    Q_PROPERTY(QString keyScheme READ keyScheme NOTIFY changed)
    Q_PROPERTY(QAbstractItemModel* errorDetails READ errorDetails CONSTANT)
    Q_PROPERTY(QAbstractItemModel* warningDetails READ warningDetails CONSTANT)
    Q_PROPERTY(WalletLifecycleOperationPrompt* prompt READ prompt NOTIFY changed)
    Q_PROPERTY(QQmlListProperty<WalletLifecycleOperationPrompt> prompts READ prompts NOTIFY promptsChanged)
    Q_PROPERTY(WalletLifecycleOperationPrompt* confirmationPrompt READ confirmationPrompt NOTIFY promptsChanged)
    Q_PROPERTY(WalletLifecycleOperationPrompt* passphrasePrompt READ passphrasePrompt NOTIFY promptsChanged)
    Q_PROPERTY(QString errorTitle READ errorTitle NOTIFY changed)
    Q_PROPERTY(QString errorDescription READ errorDescription NOTIFY changed)
    Q_PROPERTY(QUrl source READ source CONSTANT)
public:
    enum OperationKind { Create, Restore, Migrate, Open };
    Q_ENUM(OperationKind)
    OperationKind kind() const { return m_kind; }
    enum Kind { Software, WatchOnly, ExternalSigner };
    Q_ENUM(Kind)
    Kind qmlCreationKind() const { return static_cast<Kind>(m_request.kind); }
    enum Phase { Requested, Validating, Creating, SettingUp, Opening, Succeeded, Failed, Partial, Uncertain, Rejected, Cancelled, AwaitingConfirmation, AwaitingPassphrase };
    Q_ENUM(Phase)
    struct Services {
        walletcreation::Services native;
        std::shared_ptr<walletloading::WalletListUpdater> publisher;
        QPointer<QObject> parent_view;
    };
    static WalletLifecycleOperation* Make(Services services, walletcreation::Request request);
    static WalletLifecycleOperation* Make(Services services, walletrestoration::Request request);
    static WalletLifecycleOperation* OpenNotice(Services services, quint64 id, QString target, QString warnings, std::shared_ptr<const void> lifetime, WalletModel* wallet);
    //! A finished open of \p target that failed with \p error.
    static WalletLifecycleOperation* OpenFailure(Services services, quint64 id, QString target, const QString& error);
    ~WalletLifecycleOperation() override;
    QString operationId() const override { return QString::number(m_request.id); }
    quint64 sequence() const { return m_request.id; }
    walletcreation::Kind creationKind() const { return m_request.kind; }
    QString submittedName() const { return m_request.submitted_name; }
    quint64 editorVersion() const { return m_request.editor_revision; }
    QString targetWalletId() const { return m_snapshot.target_id; }
    Phase phase() const { return static_cast<Phase>(m_snapshot.phase); }
    bool busy() const override { return m_command_pending || walletcreation::Busy(m_snapshot.phase); }
    bool terminal() const override { return !m_command_pending && walletcreation::Terminal(m_snapshot.phase); }
    bool outcomeKnown() const { return m_snapshot.outcome_known; }
    bool accepted() const { return m_accepted; }
    WalletLifecycleOperationError error() const { return m_snapshot.error; }
    WalletLifecycleOperationResult result() const { return m_snapshot.result; }
    WalletModel* resultWallet() const;
    QQmlListProperty<WalletModel> resultWallets();
    bool canOpenResult() const;
    bool canCancel() const { return phase() == Requested || phase() == Validating || phase() == AwaitingConfirmation || phase() == AwaitingPassphrase; }
    bool canRetry() const { return false; }
    bool canRecheck() const;
    bool canAcknowledge() const { return terminal() && !m_acknowledged; }
    bool encrypted() const { return m_request.kind == walletcreation::Kind::Software && m_request.encrypt; }
    QString keyScheme() const { return m_snapshot.key_scheme; }
    QAbstractItemModel* errorDetails() { return &m_errors; }
    QAbstractItemModel* warningDetails() { return &m_warnings; }
    WalletLifecycleOperationPrompt* prompt() { return phase() == AwaitingConfirmation || phase() == AwaitingPassphrase ? m_prompt : nullptr; }
    QQmlListProperty<WalletLifecycleOperationPrompt> prompts();
    WalletLifecycleOperationPrompt* confirmationPrompt() { return m_confirmation_prompt; }
    WalletLifecycleOperationPrompt* passphrasePrompt() { return m_passphrase_prompt; }
    QString errorTitle() const { return m_snapshot.error_title; }
    QString errorDescription() const { return m_snapshot.error_description; }
    QUrl source() const { return QUrl{m_source}; }
    QString errorText() const;
    QString warningText() const;
    void close();
    bool hasPrompt() const override { return phase() == AwaitingConfirmation || phase() == AwaitingPassphrase; }
    const QObject* activePrompt() const override;
    WalletActionResult dismiss() override { return terminal() ? acknowledge(m_snapshot.result.result_id) : cancel(); }
    QMetaObject::Connection observe(QObject* context, std::function<void()> changed) override { return connect(this, &WalletLifecycleOperation::changed, context, std::move(changed)); }

    Q_INVOKABLE WalletActionResult cancel();
    Q_INVOKABLE WalletActionResult retry();
    Q_INVOKABLE WalletActionResult recheck();
    WalletActionResult acknowledge(const QString& result_id);
Q_SIGNALS:
    void changed();
    void promptsChanged();
    void finished(const QString& operation_id, const QString& result_id);
    void commandRejected(const QString& command_id, const WalletLifecycleOperationError& error);
    void activated(WalletLifecycleOperation* operation);
private:
    friend class WalletQmlControllerTests;
    friend class WalletCreationModel;
    friend class WalletController;
    friend class WalletCreationController;
    friend class WalletLifecycleOperationPrompt;
    WalletLifecycleOperation(Services services, walletcreation::Request request);
    WalletLifecycleOperation(Services services, walletrestoration::Request request);
    explicit WalletLifecycleOperation(Services services);
    WalletActionResult answerPrompt(const QString& prompt, const QString& secret, bool passphrase);
    void start();
    std::shared_ptr<walletloading::LoadWatcher> loadWatcher() const { return m_reservation ? m_reservation->load_watcher : nullptr; }
    void publish();
    WalletActionResult reject(const char* command, const QString& message);
    Services m_services;
    OperationKind m_kind{Create};
    QString m_source, m_last_rejected;
    quint64 m_command_revision{0};
    walletcreation::Request m_request; // Credentials move to the Native owner before exposure.
    std::shared_ptr<walletcreation::OperationService> m_owner;
    walletcreation::Snapshot m_snapshot;
    std::shared_ptr<walletloading::WalletListReservation> m_reservation;
    QPointer<WalletModel> m_result_wallet;
    std::vector<QPointer<WalletModel>> m_result_wallets;
    QMetaObject::Connection m_available, m_destroyed;
    WalletLifecycleOperationText m_errors{false, this}, m_warnings{true, this};
    WalletLifecycleOperationPrompt* m_prompt{nullptr};
    WalletLifecycleOperationPrompt* m_confirmation_prompt{nullptr};
    WalletLifecycleOperationPrompt* m_passphrase_prompt{nullptr};
    std::vector<WalletLifecycleOperationPrompt*> m_prompts;
    bool m_command_pending{false};
    bool m_closed{false}, m_accepted{false}, m_finished{false}, m_acknowledged{false}, m_publishing{false}, m_update_in_flight{false}, m_rechecked{false};
};
#endif // BITCOIN_QML_MODELS_WALLETLIFECYCLEOPERATION_H
