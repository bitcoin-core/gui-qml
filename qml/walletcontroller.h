// Copyright (c) 2024-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_WALLETCONTROLLER_H
#define BITCOIN_QML_WALLETCONTROLLER_H

#include <qml/models/signerdiscoverymodel.h>
#include <qml/models/walletlistmodel.h>
#include <qml/models/walletmodel.h>
#include <qml/models/walletselectionmodel.h>
#include <qml/models/walletvalidationmodel.h>
#include <qml/models/walletcreationmodel.h>
#include <qml/execution.h>
#include <qml/secretinput.h>
#include <qml/guithread.h>
#include <qml/walletcreationcontroller.h>
#include <qml/walletnamescontroller.h>
#include <qml/walletopenoperation.h>
#include <qml/walletmanager.h>

#include <interfaces/handler.h>
#include <interfaces/node.h>
#include <interfaces/wallet.h>
#include <support/allocators/secure.h>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <mutex>
#include <set>
#include <list>

#include <QMutex>
#include <QObject>
#include <QThread>
#include <QSet>
#include <QUrl>

namespace walletlifecycle { class LoadSubscription; struct Update; }


class WalletController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(WalletModel* selectedWallet READ selectedWallet NOTIFY selectedWalletChanged)
    Q_PROPERTY(WalletSelectionModel* selection READ selection CONSTANT)
    //! Wallet display names, the home folder and wallet file locations.
    Q_PROPERTY(WalletNamesController* names READ names CONSTANT)
    //! Creating, restoring and migrating wallets.
    Q_PROPERTY(WalletCreationController* creation READ creation CONSTANT)
    Q_PROPERTY(WalletModel* closeTarget READ closeTarget NOTIFY closeTargetChanged)
    Q_PROPERTY(QAbstractItemModel* openWalletModel READ openWalletModel NOTIFY openWalletsChanged)
    Q_PROPERTY(bool initialized READ initialized NOTIFY initializedChanged)
    Q_PROPERTY(bool isWalletLoaded READ isWalletLoaded NOTIFY isWalletLoadedChanged)
    Q_PROPERTY(bool noWalletsFound READ noWalletsFound NOTIFY noWalletsFoundChanged)
    Q_PROPERTY(bool walletLoadInProgress READ walletLoadInProgress NOTIFY walletLoadInProgressChanged)
    //! The latest wallet open that failed, until dismissed.
    Q_PROPERTY(WalletLifecycleOperation* loadFailure READ loadFailure NOTIFY loadFailureChanged)

public:
    using WalletOperationState = WalletOpenOperation::State;
    WalletSelectionModel* selection() const { return m_selection; }
    WalletNamesController* names() const { return m_names; }
    WalletCreationController* creation() const { return m_creations; }
    using WalletOpenState = WalletOpenOperation::OpenState;
    //! The latest wallet open request, run or refused; null before one.
    WalletOpenOperation* opening() const { return m_opening; }
    //! The latest open that ran; it follows its command until another starts.
    WalletOpenOperation* commandOpening() const { return m_command_opening; }
    //! Why the wallet list itself is unavailable, if it is.
    QString walletListError() const { return m_shutting_down ? QString{} : m_wallet_list_error; }

    struct Services {
        // The application supplies the shared executor for the wallet list queues.
        guithread::Post post; // Enqueue on GUI; never invoke a Native observer inline.
        std::function<void(std::function<void()>)> shutdown;
        std::function<WalletModel::Services(bool detached)> make_wallet_services{};
        std::shared_ptr<execution::Executor> owned_executor{}; // Standalone controller only.
        execution::Executor* executor{nullptr};
        WalletValidationModel::Queues wallet_list_queues{};
    };
    explicit WalletController(interfaces::Node& node, QObject *parent = nullptr);
    WalletController(interfaces::Node& node, Services services, QObject* parent = nullptr);
    WalletController(interfaces::Node& node, walletopening::Session::Preferences preferences, QObject* parent = nullptr);
    WalletController(interfaces::Node& node, walletopening::Session::Preferences preferences,
                        walletopening::FeePolicy fee_policy, QObject* parent = nullptr);
    WalletController(interfaces::Node& node, walletopening::Session::Preferences preferences,
                        walletopening::FeePolicy fee_policy, Services services, QObject* parent = nullptr);
    ~WalletController();
    void setPsbtPolicyRead(psbtpolicy::Read read, psbtpolicy::Read wallet_read = {})
    {
        m_psbt_policy = std::move(read);
        m_wallet_send_policy = std::move(wallet_read);
    }

    Q_INVOKABLE void setSelectedWallet(QString path, QString wallet_format = QString());
    Q_INVOKABLE bool isWalletOpen(const QString& path);
    Q_INVOKABLE void closeWallet(const QString& path);
    Q_INVOKABLE bool selectWallet(WalletModel* wallet);
    Q_INVOKABLE WalletModel* walletForName(const QString& name) const;
    Q_INVOKABLE void requestCloseWallet(WalletModel* wallet);
    WalletModel* closeTarget() const { return m_close_target; }
    Q_INVOKABLE void clearWalletLoadStatus();
    WalletLifecycleOperation* loadFailure() const { return m_load_failure; }
    //! Forgets the shown load failure.
    Q_INVOKABLE void dismissLoadFailure();
    Q_INVOKABLE void requestOpenWalletSettings(WalletModel* wallet);
    Q_INVOKABLE void requestOpenReceive(WalletModel* wallet);
    Q_INVOKABLE void requestClosePaymentRequestDetail(WalletModel* wallet);

    // C++ wallet list work uses the Core queue and delivers its outcome on Utility.
    execution::SubmitResult postNative(std::shared_ptr<execution::Task> task) const;
    WalletModel* selectedWallet() const;
    QAbstractItemModel* openWalletModel() const { return m_shutting_down ? nullptr : m_manager->openWalletModel(); }
    Q_INVOKABLE int rowForWallet(WalletModel* wallet) const {
        // A paired Qt row removal follows selection update. Its old row
        // must not expose a model after the manager committed its cleanup.
        if (!m_manager->containsExact(wallet)) return -1;
        auto* rows = m_manager->openWalletModel();
        return rows ? rows->rowForWallet(wallet) : -1;
    }
    // C++ test/setup compatibility only. Production binds openWalletModel.
    QList<QObject*> openWallets() const;
    void unloadWallets();
    void beginShutdown();
    void close();
    void setCleanupPostForTesting(std::function<void(std::function<void()>)> post);
    bool initialized() const { return m_initialized; }
    bool isWalletLoaded() const { return m_is_wallet_loaded; }
    void setWalletLoaded(bool loaded);
    bool noWalletsFound() const { return m_no_wallets_found; }
    void setNoWalletsFound(bool no_wallets_found);
    bool walletLoadInProgress() const { return m_wallet_load_in_progress || m_creation_guard->creationPending(); }

    std::shared_ptr<backup::FileGuard> backupFileGuard() const { return m_backup_installs; }

Q_SIGNALS:
    void walletsDrained();
    void walletOperationChanged();
    void selectedWalletChanged();
    void closeTargetChanged();
    void openWalletsChanged();
    void initializedChanged();
    void isWalletLoadedChanged();
    void noWalletsFoundChanged();
    void walletLoadStateChanged(const QString& name,
                                WalletListModel::LoadState state,
                                const QString& error);
    void walletLoadInProgressChanged();
    void walletLoadErrorChanged();
    void loadFailureChanged();
    void walletLoadWarningsChanged();
    void walletLoadWarningsOffered(WalletLifecycleOperation* operation);
    void walletInfoChanged(const QString& name,
                           qint64 balance,
                           int keySchemeKind,
                           bool balanceKnown);
    // Each carries the wallet that was opened, or null if it could not be.
    void walletLoadSucceeded(WalletModel* wallet);
    void openWalletSettingsRequested(WalletModel* wallet);
    void openReceiveRequested(WalletModel* wallet);
    void closePaymentRequestDetailRequested(WalletModel* wallet);

public Q_SLOTS:
    void initialize();
    void publishOpenWalletsInfo();

private:
    friend class WalletQmlControllerTests;
    size_t openCutoffCount() const;
    QString currentCommandErrorDescription() const;
    struct CommandBackend {
        std::unique_ptr<interfaces::Wallet> wallet;
        std::shared_ptr<WalletManager::ResultLifetime> lifetime;
        ~CommandBackend() { wallet.reset(); lifetime->release(); }
    };
    struct CommandResult {
        // Metadata can outlive the worker-owned wallet.
        std::weak_ptr<CommandBackend> backend;
        bool has_wallet{false};
        bool open_attempted{false};
        bool recheck_open{false};
        uint64_t notification_sequence{0};
        QString error, warnings, name, key_scheme, reference;
        bool needs_migration{false}, needs_passphrase{false}, effect_succeeded{false}, incomplete{false};
    };
    static void describeCommandWallet(CommandResult& result, interfaces::Wallet& wallet, const QString& fallback, const QString& directory);
    struct CommandStatus {
        std::mutex mutex;
        bool ready{false};
        WalletOperationState state{WalletOperationState::WalletOperationPending};
        // Native state/error remain immutable details. An Open intent can be
        // fulfilled by its independently captured exact load notification.
        std::optional<WalletOperationState> open_intent_state;
        QString name, error_description, open_intent_warning;
    };
    using Command = execution::AsyncCommand<CommandResult>;
    walletcreation::Services commandServices() const;
    bool submitWalletCommand(std::function<CommandResult(std::unique_ptr<interfaces::Wallet>&)> effect,
        std::function<void(const CommandResult&)> done, std::function<void(std::exception_ptr)> failed,
        bool open_intent = false);
    void publishWalletCommand(quint64 id);
    void commitWalletCommandOutcome();
    void offerWalletLoadWarnings(const QString& wallet, const QString& warnings);
    WalletModel* recheckedOpenWallet(const CommandResult& result) const;
    void recordCommandWallet(WalletModel* wallet);
    struct OpenWalletInfo { bool native_failed{false}; walletopening::Opening observed; std::weak_ptr<walletopening::Session> owner; };
    struct OpenIntentResolution { WalletOperationState state; walletopening::Opening opening; };
    static OpenIntentResolution resolveOpenIntent(const OpenWalletInfo& info);
    using OpenState = WalletManager::OpenState;
    using OpenOrigin = WalletManager::OpenOrigin;
    WalletOpenState m_open_state{WalletOpenState::OpenNone};
    QString m_open_error;
    std::shared_ptr<OpenOrigin> newOpenOrigin();
    void updateNotificationContext();
    void closePendingOpen(WalletModel* wallet);
    void openUnavailable(bool closed);
    void flushDeferredUpdates();
    quint64 m_deferred_command_update{0};
    bool m_deferred_notification_update{false};
    std::shared_ptr<WalletManager> m_manager;
    const std::shared_ptr<std::atomic_bool> m_shutdown_gate{std::make_shared<std::atomic_bool>(false)};
    std::shared_ptr<std::atomic_bool> m_names_ready{std::make_shared<std::atomic_bool>(false)};
    std::shared_ptr<Command> m_command;
    std::shared_ptr<CommandBackend> m_command_backend;
    bool m_command_attached{false};
    bool m_command_is_open{false};
    std::shared_ptr<execution::AsyncCommand<OpenIntentResolution>> m_open_resolution;
    QPointer<WalletModel> m_open_resolution_wallet;
    bool m_open_resolution_rejected{false};
    std::shared_ptr<std::shared_ptr<Command>> m_command_owner;
    std::shared_ptr<CommandStatus> m_command_status;
    std::function<void(const CommandResult&)> m_command_done;
    std::function<void(std::exception_ptr)> m_command_failed;
    quint64 m_command_id{0}, m_publishing_command{0}, m_command_selection_revision{0};
    bool m_complete_load_update{false};
    bool commandUpdateCurrent() const { return !m_publishing_command || m_publishing_command == m_command_id; }
    QString m_command_requested_target;
    WalletOperationState m_command_state{WalletOperationState::WalletOperationIdle};
    void consumeWalletNotifications();
    void finishInitialization();
    QString walletDiscoveryError() const;
    void handleLifecycleUpdate(walletlifecycle::Update update);
    WalletModel* attachWalletModel(walletloading::TakeWallet take, const std::optional<QString>& captured_name = {}, std::shared_ptr<OpenOrigin> origin = {}, uint64_t incoming_sequence = 0, walletopening::NativeEvents native_events = {});
    bool registerWalletModel(WalletModel* wallet_model, std::shared_ptr<OpenState> open_state = {});
    void removeWalletModel(WalletModel* wallet_model, bool remove = false);
    bool attachCleanup(WalletModel* model, bool remove);
    void closeWalletState(WalletModel* wallet_model, bool remove);
    std::shared_ptr<walletcreation::StartGuard> m_creation_guard{std::make_shared<walletcreation::StartGuard>()};
    void startWalletLoad(const QString& path, const QString& wallet_format = QString());
    void setWalletLoadInProgress(bool in_progress);
    void setWalletLoadError(const QString& error);
    void setWalletLoadWarnings(const QString& warnings);
    void maybeFinishShutdown();
    void publishWalletInfo(WalletModel* wallet_model);
    void subscribeWalletInfo(WalletModel* wallet_model);
    void initializeWalletInfo(WalletModel* wallet_model);
    void publishWalletInfoTurn(quint64 generation);
    quint64 m_info_generation{0};
    std::optional<WalletModel*> m_info_cursor;

    backup::Services backupServices() const;
    std::shared_ptr<backup::FileGuard> m_backup_installs{std::make_shared<backup::FileGuard>()};
    bool m_starting_command{false};
    quint64 m_start_selection_version{0};
    bool m_initialized{false};
    bool m_initializing{false};
    bool m_initialization_failed{false};
    bool m_projecting_notifications{false};
    bool m_shutting_down{false};
    bool m_shutdown_started{false};
    bool m_shutdown_complete{false};
    interfaces::Node& m_node;
    walletopening::Session::Preferences m_preferences;
    walletopening::FeePolicy m_fee_policy;
    psbtpolicy::Read m_psbt_policy;
    psbtpolicy::Read m_wallet_send_policy;
    psbtfee::Services psbtServices() const
    {
        psbtfee::Services services;
        services.policy = m_psbt_policy;
        services.wallet_policy = m_wallet_send_policy;
        return services;
    }
    Services m_services;
    WalletModel::Services walletServices(bool detached = false) const;
    WalletModel* m_empty_wallet;
    WalletSelectionModel* m_selection{nullptr};
    WalletNamesController* m_names{nullptr};
    WalletCreationController* m_creations{nullptr};
    QPointer<WalletModel> m_result_wallet;
    QMetaObject::Connection m_result_available_connection, m_result_destroyed_connection;
    WalletModel* m_close_target{nullptr};
    std::shared_ptr<walletlifecycle::LoadSubscription> m_load_subscription;
    QPointer<WalletLifecycleOperation> m_load_failure;
    QPointer<WalletOpenOperation> m_opening, m_command_opening, m_previous_command_opening;
    QString m_wallet_list_error;
    WalletOpenState walletOperationOpenState() const;
    QString walletOperationOpenError() const;
    WalletModel* walletOperationResultWallet() const;
    bool canOpenResult() const;
    WalletOperationState walletOperationState() const;
    QString walletOperationName() const;
    QString walletLoadError() const { return m_shutting_down ? QString{} : m_wallet_load_error; }
    QString walletLoadWarnings() const { return m_shutting_down ? QString{} : m_wallet_load_warnings; }
    void startOpening(quint64 id);
    void refuseOpening(const QString& target, const QString& error);
    void setOpening(WalletOpenOperation* opening);
    void setWalletListError(const QString& error);
    //! The open of \p target failed with \p description; QML shows it.
    void reportLoadFailure(const QString& target, quint64 operation, const QString& description);
    std::shared_ptr<QObject> m_notification_bridge;
    bool m_is_wallet_loaded{false};
    bool m_no_wallets_found{false};
    bool m_wallet_load_in_progress{false};
    QString m_wallet_load_error;
    QString m_wallet_load_warnings;
    bool m_manager_drained{false};

};

#endif // BITCOIN_QML_WALLETCONTROLLER_H
