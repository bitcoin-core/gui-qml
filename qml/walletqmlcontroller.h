// Copyright (c) 2024-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_WALLETQMLCONTROLLER_H
#define BITCOIN_QML_WALLETQMLCONTROLLER_H

#include <qml/models/walletlistmodel.h>
#include <qml/models/walletqmlmodel.h>
#include <qml/backendexecutor.h>

#include <interfaces/handler.h>
#include <interfaces/node.h>
#include <interfaces/wallet.h>
#include <support/allocators/secure.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include <QMutex>
#include <QObject>
#include <QThread>
#include <QSet>
#include <QVariantMap>

struct WalletLoadNotifications;

//! Lets the GUI thread stop a wallet rescan that runs on a worker.
class RescanControl
{
public:
    //! Sets how to stop the rescan. False once cancelled.
    bool attach(std::function<void()> abort);
    void detach();
    void cancel();
    bool cancelled() const;

private:
    mutable std::mutex m_mutex;
    std::function<void()> m_abort;
    bool m_cancelled{false};
};

//! How a rescan that finishes an interrupted import ended.
struct ImportRescanResult {
    enum class Status { Done, Stopped, Failed };
    Status status{Status::Stopped};
    //! For a stopped rescan, the time of the last block it read, if none failed before it.
    std::optional<int64_t> checkpoint{};
};

class WalletQmlController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(WalletQmlModel* selectedWallet READ selectedWallet NOTIFY selectedWalletChanged)
    Q_PROPERTY(QList<QObject*> openWallets READ openWallets NOTIFY openWalletsChanged)
    Q_PROPERTY(bool initialized READ initialized NOTIFY initializedChanged)
    Q_PROPERTY(bool isWalletLoaded READ isWalletLoaded NOTIFY isWalletLoadedChanged)
    Q_PROPERTY(bool noWalletsFound READ noWalletsFound NOTIFY noWalletsFoundChanged)
    Q_PROPERTY(bool walletLoadInProgress READ walletLoadInProgress NOTIFY walletLoadInProgressChanged)
    Q_PROPERTY(QString walletLoadError READ walletLoadError NOTIFY walletLoadErrorChanged)
    Q_PROPERTY(QString walletLoadWarnings READ walletLoadWarnings NOTIFY walletLoadWarningsChanged)
    Q_PROPERTY(QString walletImportErrorTitle READ walletImportErrorTitle NOTIFY walletLoadErrorChanged)
    Q_PROPERTY(QString walletImportErrorDescription READ walletImportErrorDescription NOTIFY walletLoadErrorChanged)
    Q_PROPERTY(QString walletImportErrorHelpText READ walletImportErrorHelpText NOTIFY walletLoadErrorChanged)
    Q_PROPERTY(QString walletCreateError READ walletCreateError NOTIFY walletCreateErrorChanged)
    Q_PROPERTY(bool walletMigrationInProgress READ walletMigrationInProgress NOTIFY walletMigrationInProgressChanged)
    Q_PROPERTY(QString walletMigrationError READ walletMigrationError NOTIFY walletMigrationErrorChanged)
    Q_PROPERTY(QString lastImportedWalletName READ lastImportedWalletName NOTIFY lastImportedWalletInfoChanged)
    Q_PROPERTY(QString lastImportedWalletKeyScheme READ lastImportedWalletKeyScheme NOTIFY lastImportedWalletInfoChanged)
    Q_PROPERTY(bool canCreateExternalSignerWallet READ canCreateExternalSignerWallet NOTIFY externalSignerStatusChanged)
    Q_PROPERTY(QString externalSignerName READ externalSignerName NOTIFY externalSignerStatusChanged)
    Q_PROPERTY(QString externalSignerError READ externalSignerError NOTIFY externalSignerStatusChanged)
    Q_PROPERTY(QString suggestedExternalSignerWalletName READ suggestedExternalSignerWalletName NOTIFY externalSignerStatusChanged)
    Q_PROPERTY(QString walletLocationOpenError READ walletLocationOpenError NOTIFY walletLocationOpenErrorChanged)
    //! How much of its rescan a view-only import has done, in percent, or -1.
    Q_PROPERTY(int importProgress READ importProgress NOTIFY importProgressChanged)
    //! The oldest birth time, in seconds, whose transactions this node can find, or -1 for any.
    Q_PROPERTY(qint64 importHistoryStart READ importHistoryStart NOTIFY importHistoryStartChanged)

public:
    using OpenLocalPathFn = std::function<bool(const QString&)>;
    //! Rescans a loaded wallet from time (seconds), reporting progress in percent.
    using ResumeImportFn = std::function<ImportRescanResult(const std::string& wallet_name, int64_t time, RescanControl& control,
                                                            const std::function<void(int)>& progress)>;

    explicit WalletQmlController(interfaces::Node& node, QObject *parent = nullptr);
    ~WalletQmlController();

    Q_INVOKABLE void setSelectedWallet(QString path, QString wallet_format = QString());
    Q_INVOKABLE bool isWalletOpen(const QString& path);
    Q_INVOKABLE void closeWallet(const QString& path);
    Q_INVOKABLE QString walletDisplayName(const QString& path) const;
    Q_INVOKABLE bool setWalletDisplayName(const QString& path, const QString& display_name);
    Q_INVOKABLE void createSingleSigWallet(const QString &name, const QString &passphrase);
    Q_INVOKABLE bool createExternalSignerWallet(const QString& name);
    //! birth_time is when undated descriptors were created, in seconds, or -1 if unknown.
    //! address_type ("bech32", ...) is for a key that does not say its own.
    Q_INVOKABLE void createWatchOnlyWallet(const QString& name, const QString& import_text, qint64 birth_time = -1,
                                           const QString& address_type = {});
    Q_INVOKABLE void importWallet(const QString& path);
    Q_INVOKABLE void clearWalletCreateStatus();
    Q_INVOKABLE void clearWalletLoadStatus();
    Q_INVOKABLE void migrateWallet(const QString& path, const QString& passphrase = QString());
    Q_INVOKABLE void clearWalletMigrationStatus();
    Q_INVOKABLE QVariantMap describeViewOnlyImport(const QString& import_text, const QString& address_type = {}) const;
    //! Stops a view-only import. Its wallet is deleted.
    Q_INVOKABLE void cancelViewOnlyImport();
    //! Updates importHistoryStart, which changes as the node prunes or syncs.
    Q_INVOKABLE void refreshImportHistoryStart();
    Q_INVOKABLE QString normalizeWalletPath(const QString& path) const;
    Q_INVOKABLE bool walletPathExists(const QString& path) const;
    Q_INVOKABLE QString homePath() const;
    Q_INVOKABLE QString walletNameAvailabilityError(const QString& name) const;
    Q_INVOKABLE bool openWalletLocation(WalletQmlModel* wallet);
    Q_INVOKABLE void clearWalletLocationOpenError();
    Q_INVOKABLE void requestOpenWalletSettings(WalletQmlModel* wallet);
    Q_INVOKABLE void refreshExternalSignerStatus();
    Q_INVOKABLE void requestOpenReceive(WalletQmlModel* wallet);
    Q_INVOKABLE void requestClosePaymentRequestDetail(WalletQmlModel* wallet);
    //! Starts again the rescan that finishes an interrupted import, after it failed.
    Q_INVOKABLE void retryHistoryRecovery(WalletQmlModel* wallet);

    WalletQmlModel* selectedWallet() const;
    QList<QObject*> openWallets() const;
    void unloadWallets();
    void beginShutdown();
    bool initialized() const { return m_initialized; }
    bool isWalletLoaded() const { return m_is_wallet_loaded; }
    void setWalletLoaded(bool loaded);
    bool noWalletsFound() const { return m_no_wallets_found; }
    void setNoWalletsFound(bool no_wallets_found);
    bool walletLoadInProgress() const { return m_wallet_load_in_progress; }
    QString walletLoadError() const { return m_wallet_load_error; }
    QString walletLoadWarnings() const { return m_wallet_load_warnings; }
    QString walletImportErrorTitle() const;
    QString walletImportErrorDescription() const;
    QString walletImportErrorHelpText() const;
    QString walletCreateError() const { return m_wallet_create_error; }
    bool walletMigrationInProgress() const { return m_wallet_migration_in_progress; }
    QString walletMigrationError() const { return m_wallet_migration_error; }
    QString lastImportedWalletName() const { return m_last_imported_wallet_name; }
    QString lastImportedWalletKeyScheme() const { return m_last_imported_wallet_key_scheme; }
    bool canCreateExternalSignerWallet() const { return m_external_signer_path_configured && m_external_signer_count == 1; }
    QString externalSignerName() const { return m_external_signer_name; }
    QString externalSignerError() const { return m_external_signer_error; }
    QString suggestedExternalSignerWalletName() const { return m_suggested_external_signer_wallet_name; }
    QString walletLocationOpenError() const { return m_wallet_location_open_error; }
    int importProgress() const { return m_import_progress; }
    qint64 importHistoryStart() const { return m_import_history_start; }
    void setOpenLocalPathFnForTesting(OpenLocalPathFn fn);
    void setResumeImportFnForTesting(ResumeImportFn fn);

Q_SIGNALS:
    void walletsDrained();
    void selectedWalletChanged();
    void openWalletsChanged();
    void initializedChanged();
    void isWalletLoadedChanged();
    void noWalletsFoundChanged();
    void walletLoadStateChanged(const QString& name,
                                WalletListModel::LoadState state,
                                const QString& error);
    void walletLoadInProgressChanged();
    void walletLoadErrorChanged();
    void walletLoadWarningsChanged();
    void walletCreateErrorChanged();
    void walletInfoChanged(const QString& name,
                           qint64 balance,
                           int keySchemeKind);
    // Each carries the wallet that was opened, or null if it could not be.
    void walletLoadSucceeded(WalletQmlModel* wallet);
    void walletImportSucceeded(WalletQmlModel* wallet);
    void walletCreateSucceeded(WalletQmlModel* wallet);
    void walletMigrationInProgressChanged();
    void walletMigrationErrorChanged();
    void walletMigrationRequired(const QString& path);
    void walletMigrationPassphraseRequired(const QString& path);
    void walletMigrationSucceeded();
    void walletMigrationFailed();
    void lastImportedWalletInfoChanged();
    void openWalletSettingsRequested(WalletQmlModel* wallet);
    void externalSignerStatusChanged();
    void walletDisplayNamesChanged();
    void openReceiveRequested(WalletQmlModel* wallet);
    void closePaymentRequestDetailRequested(WalletQmlModel* wallet);
    void walletLocationOpenErrorChanged();
    void importProgressChanged();
    void importHistoryStartChanged();

public Q_SLOTS:
    void initialize();
    void publishOpenWalletsInfo();

private:
    enum class WalletLoadAction {
        Load,
        Create,
    };

    void handleLoadWallet(std::unique_ptr<interfaces::Wallet> wallet);
    void consumeWalletNotifications();
    WalletQmlModel* addOrSelectWalletModel(std::unique_ptr<interfaces::Wallet> wallet);
    void registerWalletModel(WalletQmlModel* wallet_model);
    void resumeInterruptedImport(WalletQmlModel* wallet_model);
    void removeWalletModel(WalletQmlModel* wallet_model, bool remove = false);
    void retireWallet(WalletQmlModel* wallet_model, bool remove);
    void checkShutdownFinished();
    //! An error discards the new wallet, unless keep_wallet is set.
    using WalletSetupFn = std::function<QString(interfaces::Wallet& wallet, bool& keep_wallet)>;
    //! Runs on the worker before the wallet is created. An error stops creation.
    using WalletCheckFn = std::function<QString()>;
    void createWalletAsync(const QString& name,
                           SecureString passphrase,
                           uint64_t wallet_creation_flags,
                           WalletLoadAction load_action,
                           bool report_create_error,
                           WalletSetupFn setup_wallet = {},
                           WalletCheckFn check_before_create = {},
                           //! A cancel that wins after setup discards the wallet instead of publishing it.
                           std::shared_ptr<RescanControl> import_control = {});
    void startWalletImport(const QString& path);
    void startWalletLoad(const QString& path, const QString& wallet_format = QString());
    void startWalletMigration(const QString& path, SecureString passphrase);
    QString resolveManagedWalletReference(const QString& path, QString* wallet_format = nullptr) const;
    QString inferWalletLoadTarget(const QString& normalized_path) const;
    QString inferRestoreWalletName(const QString& normalized_path) const;
    QString walletDisplayNameKey(const QString& path) const;
    void applyWalletDisplayName(WalletQmlModel* wallet_model) const;
    bool walletNameExists(const QString& name) const;
    QString describeImportedWalletKeyScheme(interfaces::Wallet& wallet) const;
    QString walletLocationPath(const WalletQmlModel* wallet) const;
    void setWalletCreateError(const QString& error);
    void setWalletLoadInProgress(bool in_progress);
    void setWalletLoadError(const QString& error);
    void setWalletLoadWarnings(const QString& warnings);
    void setWalletMigrationInProgress(bool in_progress);
    void setWalletMigrationError(const QString& error);
    void setLastImportedWalletInfo(const QString& wallet_name, const QString& key_scheme);
    void clearLastImportedWalletInfo();
    QString makeSuggestedExternalSignerWalletName(const QString& signer_name) const;
    void setExternalSignerStatus(bool path_configured, int signer_count, const QString& signer_name, const QString& error);
    void publishWalletInfo(WalletQmlModel* wallet_model);
    void subscribeWalletInfo(WalletQmlModel* wallet_model);
    void setWalletLocationOpenError(const QString& error);
    void setImportProgress(int progress);

    bool m_initialized{false};
    bool m_shutting_down{false};
    bool m_controller_drained{false};
    bool m_notifications_drained{false};
    bool m_import_rescans_drained{true};
    bool m_shutdown_complete{false};
    QSet<WalletQmlModel*> m_retiring_wallets;
    QSet<QString> m_retiring_wallet_names;
    interfaces::Node& m_node;
    WalletQmlModel* m_empty_wallet;
    WalletQmlModel* m_selected_wallet;
    std::shared_ptr<BackendExecutor> m_wallet_command_executor;
    std::unique_ptr<BackendExecutor> m_notification_cleanup_executor;
    mutable QMutex m_wallets_mutex;
    std::vector<WalletQmlModel*> m_wallets;
    std::unique_ptr<interfaces::Handler> m_handler_load_wallet;
    std::shared_ptr<WalletLoadNotifications> m_load_notifications;
    std::shared_ptr<QObject> m_notification_bridge;
    bool m_is_wallet_loaded{false};
    bool m_no_wallets_found{false};
    bool m_wallet_load_in_progress{false};
    QString m_wallet_load_error;
    QString m_wallet_load_warnings;
    QString m_wallet_create_error;
    bool m_wallet_migration_in_progress{false};
    QString m_wallet_migration_error;
    QString m_last_imported_wallet_name;
    QString m_last_imported_wallet_key_scheme;
    bool m_external_signer_path_configured{false};
    int m_external_signer_count{0};
    QString m_external_signer_name;
    QString m_external_signer_error;
    QString m_suggested_external_signer_wallet_name;
    QString m_wallet_location_open_error;
    OpenLocalPathFn m_open_local_path_fn;
    ResumeImportFn m_resume_import_fn;
    //! Rescans that finish a view-only import a crash interrupted, by wallet name.
    std::map<QString, std::shared_ptr<RescanControl>> m_import_rescans;
    std::unique_ptr<BackendExecutor> m_import_rescan_executor;
    std::shared_ptr<RescanControl> m_import_control;
    int m_import_progress{-1};
    qint64 m_import_history_start{-1};

    // Suppress the global wallet-loaded notification while a multi-step create
    // flow (watch-only) finishes setup. The worker result publishes the wallet
    // through addOrSelectWalletModel() after setup completes.
    QString m_deferred_wallet_name;

};

#endif // BITCOIN_QML_WALLETQMLCONTROLLER_H
