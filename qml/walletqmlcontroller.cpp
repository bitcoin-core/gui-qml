// Copyright (c) 2024-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/walletqmlcontroller.h>

#include <qml/guithread.h>
#include <qml/models/walletbackupmodel.h>
#include <qml/models/walletqmlmodel.h>
#include <qml/util.h>
#include <qml/walletsession.h>

#include <common/args.h>
#include <common/settings.h>
#include <interfaces/node.h>
#include <key_io.h>
#include <script/descriptor.h>
#include <support/allocators/secure.h>
#include <univalue.h>
#include <util/result.h>
#include <util/time.h>
#include <wallet/imports.h>
#include <wallet/walletutil.h>
#include <util/translation.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <QDir>
#include <QDirIterator>
#include <QDesktopServices>
#include <QFileInfo>
#include <QMetaObject>
#include <QRegularExpression>
#include <QStringList>
#include <QTimer>
#include <QUrl>

struct WalletLoadNotifications {
    std::mutex mutex;
    std::atomic_bool stopping{false};
    std::vector<std::shared_ptr<WalletSession>> sessions;

    std::vector<std::shared_ptr<WalletSession>> takePendingSessions()
    {
        const std::lock_guard lock{mutex};
        return std::exchange(sessions, {});
    }
};

namespace {
struct WalletCommandResult {
    std::shared_ptr<WalletSession> session;
    QString error;
    QString warnings;
    QString resolved_target;
    QString imported_key_scheme;
    bool migration_required{false};
    bool passphrase_required{false};
};

QString NormalizeWalletPathHelper(const QString& path)
{
    if (path.isEmpty()) {
        return {};
    }

    const QUrl url(path);
    QString normalized = url.isLocalFile() ? url.toLocalFile() : path;
    return QFileInfo(normalized).absoluteFilePath();
}

QString JoinWarnings(const std::vector<bilingual_str>& warnings)
{
    QStringList lines;
    for (const auto& warning : warnings) {
        if (!warning.translated.empty()) {
            lines.append(QString::fromStdString(warning.translated));
        }
    }
    return lines.join('\n');
}

bool IsBackupLikeFile(const QFileInfo& file_info)
{
    const QString file_name = file_info.fileName().toLower();
    return file_name.endsWith(".bak") || file_name.endsWith(".legacy.bak");
}

bool ErrorContains(const QString& error, const QString& needle)
{
    return error.contains(needle, Qt::CaseInsensitive);
}

QString InferWalletLoadTarget(interfaces::WalletLoader& loader, const QString& normalized_path)
{
    const QFileInfo selected_path(normalized_path);
    if (!selected_path.exists()) {
        return {};
    }

    const QString wallet_dir_path = QDir::cleanPath(
        QFileInfo(QString::fromStdString(loader.getWalletDir())).absoluteFilePath());
    const QDir wallet_dir(wallet_dir_path);

    auto walletTargetFromDir = [&wallet_dir, &wallet_dir_path](const QString& dir_path) {
        QString clean_dir_path = QDir::cleanPath(dir_path);
        QString relative_path = wallet_dir.relativeFilePath(clean_dir_path);
        if (!relative_path.startsWith("..") && relative_path != ".") {
            return relative_path;
        }
        if (clean_dir_path == wallet_dir_path) {
            return clean_dir_path;
        }
        return clean_dir_path;
    };

    if (selected_path.isDir()) {
        return walletTargetFromDir(selected_path.absoluteFilePath());
    }

    if (!selected_path.isFile() || IsBackupLikeFile(selected_path)) {
        return {};
    }

    QString file_name = selected_path.fileName();
    const QString parent_dir_path = QDir::cleanPath(selected_path.dir().absolutePath());

    if (file_name.compare("wallet.dat", Qt::CaseInsensitive) == 0) {
        const QString relative_parent = wallet_dir.relativeFilePath(parent_dir_path);
        if (!relative_parent.startsWith("..") || parent_dir_path == wallet_dir_path) {
            return walletTargetFromDir(parent_dir_path);
        }
        return {};
    }

    if (parent_dir_path == wallet_dir_path) {
        return file_name;
    }

    return {};
}

QString ResolveManagedWalletReference(interfaces::WalletLoader& loader, const QString& path, QString* wallet_format = nullptr)
{
    if (wallet_format) {
        wallet_format->clear();
    }

    if (path.isEmpty()) {
        return {};
    }

    const QString candidate = QDir::cleanPath(path);
    const auto wallet_dir_entries = loader.listWalletDir();

    for (const auto& [wallet_path, format] : wallet_dir_entries) {
        const QString listed_wallet = QDir::cleanPath(QString::fromStdString(wallet_path));
        if (listed_wallet == candidate) {
            if (wallet_format) {
                *wallet_format = QString::fromStdString(format);
            }
            return listed_wallet;
        }
    }

    const QString normalized_path = NormalizeWalletPathHelper(path);
    if (normalized_path.isEmpty() || !QFileInfo::exists(normalized_path)) {
        return {};
    }

    QString load_target = InferWalletLoadTarget(loader, normalized_path);
    if (load_target.isEmpty()) {
        return {};
    }

    const QString clean_load_target = QDir::cleanPath(load_target);
    for (const auto& [wallet_path, format] : wallet_dir_entries) {
        const QString listed_wallet = QDir::cleanPath(QString::fromStdString(wallet_path));
        if (listed_wallet == clean_load_target) {
            if (wallet_format) {
                *wallet_format = QString::fromStdString(format);
            }
            break;
        }
    }

    return load_target;
}
} // namespace

WalletQmlController::WalletQmlController(NodeSession& session, PreferencesStore& preferences, QObject* parent)
    : QObject(parent)
    , m_session(session)
    , m_preferences(preferences)
    , m_lifecycle_strand(session.pool())
    , m_drain_target(std::make_shared<std::atomic<WalletQmlController*>>(this))
    , m_command_task(m_lifecycle_strand, execution::SingleFlightPolicy::RejectIfBusy)
    , m_signer_task(session.pool(), execution::SingleFlightPolicy::CancelPrevious)
    , m_empty_wallet(new WalletQmlModel(this))
    , m_selected_wallet(m_empty_wallet)
    , m_load_notifications(std::make_shared<WalletLoadNotifications>())
    , m_open_local_path_fn([](const QString& path) {
        return QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    })
{
    m_empty_wallet->setNodeSession(&m_session);
    m_preferences.post([target = m_drain_target](QSettings& settings) {
        QHash<QString, QString> aliases;
        settings.beginGroup(QStringLiteral("walletDisplayNames"));
        for (const QString& key : settings.childKeys()) {
            const QString val = settings.value(key).toString().trimmed();
            if (!val.isEmpty()) aliases.insert(key.trimmed(), val);
        }
        settings.endGroup();
        guithread::PostToGui([target, aliases = std::move(aliases)]() mutable {
            if (auto* self = target->load(std::memory_order_acquire)) {
                self->m_display_names = std::move(aliases);
                for (WalletQmlModel* w : self->m_wallets) self->applyWalletDisplayName(w);
                Q_EMIT self->walletDisplayNamesChanged();
            }
        });
    });
}

WalletQmlController::~WalletQmlController()
{
    m_drain_target->store(nullptr, std::memory_order_release);
    beginShutdown();
    m_retiring_wallets.remove(m_empty_wallet);
    qDeleteAll(m_retiring_wallets);
    m_retiring_wallets.clear();
    delete m_empty_wallet;
}

void WalletQmlController::setSelectedWallet(QString path, QString wallet_format)
{
    if (m_retiring_wallet_names.contains(path)) {
        const QString error = tr("This wallet is still closing.");
        setWalletLoadError(error);
        Q_EMIT walletLoadStateChanged(path, WalletListModel::LoadState::LoadError, error);
        return;
    }
    if (!m_initialized) {
        setWalletLoadError(tr("Wallets are still loading. Try again in a moment."));
        return;
    }

    if (!m_wallets.empty()) {
        for (WalletQmlModel* wallet : m_wallets) {
            if (wallet->name() == path) {
                clearWalletLoadStatus();
                m_selected_wallet = wallet;
                Q_EMIT selectedWalletChanged();
                return;
            }
        }
    }

    startWalletLoad(path, wallet_format);
}

bool WalletQmlController::isWalletOpen(const QString& path)
{
    if (path.trimmed().isEmpty()) {
        return false;
    }

    QMutexLocker locker(&m_wallets_mutex);
    for (WalletQmlModel* wallet : m_wallets) {
        if (wallet->name() == path) {
            return true;
        }
    }
    return false;
}

void WalletQmlController::publishWalletInfo(WalletQmlModel* wallet_model)
{
    if (!wallet_model) return;
    Q_EMIT walletInfoChanged(
        wallet_model->name(),
        wallet_model->balanceSatoshi(),
        static_cast<int>(wallet_model->keySchemeKind()));
}

void WalletQmlController::publishOpenWalletsInfo()
{
    std::vector<WalletQmlModel*> snapshot;
    {
        QMutexLocker locker(&m_wallets_mutex);
        snapshot = m_wallets;
    }
    for (WalletQmlModel* wallet_model : snapshot) {
        publishWalletInfo(wallet_model);
    }
}

void WalletQmlController::subscribeWalletInfo(WalletQmlModel* wallet_model)
{
    if (!wallet_model) return;
    // Sender is the wallet model, so Qt auto-disconnects when the model is
    // destroyed in closeWallet/unloadWallets.
    QObject::connect(wallet_model, &WalletQmlModel::balanceChanged,
                     this, [this, wallet_model]() {
                         publishWalletInfo(wallet_model);
                     });
}

QString WalletQmlController::homePath() const
{
    return QDir::homePath();
}

QString WalletQmlController::walletLocationPath(const WalletQmlModel* wallet) const
{
    if (!wallet || wallet == m_empty_wallet) {
        return {};
    }

    const QString wallet_name{wallet->name().trimmed()};
    if (wallet_name.isEmpty()) {
        return {};
    }

    QFileInfo wallet_path{wallet_name};
    if (!wallet_path.isAbsolute()) {
        const QDir wallet_dir{m_wallet_dir};
        wallet_path = QFileInfo{wallet_dir.filePath(wallet_name)};
    }

    return wallet_path.absoluteFilePath();
}

bool WalletQmlController::openWalletLocation(WalletQmlModel* wallet)
{
    clearWalletLocationOpenError();

    const QString wallet_path{walletLocationPath(wallet)};
    if (wallet_path.isEmpty()) {
        setWalletLocationOpenError(tr("No wallet file is available to view."));
        return false;
    }

    const QFileInfo wallet_location{wallet_path};
    if (!wallet_location.exists()) {
        setWalletLocationOpenError(tr("Wallet file not found: %1").arg(wallet_path));
        return false;
    }

    const QString open_path = wallet_location.isDir()
        ? wallet_location.absoluteFilePath()
        : wallet_location.absolutePath();
    if (!m_open_local_path_fn(open_path)) {
        setWalletLocationOpenError(tr("Could not open wallet file location."));
        return false;
    }

    return true;
}

void WalletQmlController::clearWalletLocationOpenError()
{
    setWalletLocationOpenError({});
}

void WalletQmlController::closeWallet(const QString& path)
{
    if (!m_initialized) {
        setWalletLoadError(tr("Wallets are still loading. Try again in a moment."));
        return;
    }

    clearWalletLoadStatus();
    clearWalletMigrationStatus();

    WalletQmlModel* wallet_to_close{nullptr};

    {
        QMutexLocker locker(&m_wallets_mutex);
        const auto wallet_it = std::find_if(m_wallets.begin(), m_wallets.end(), [&](WalletQmlModel* wallet) {
            return wallet->name() == path;
        });
        if (wallet_it == m_wallets.end()) {
            return;
        }

        wallet_to_close = *wallet_it;
    }

    removeWalletModel(wallet_to_close, true);
}

QString WalletQmlController::walletDisplayName(const QString& path) const
{
    const QString trimmed_path = path.trimmed();
    if (trimmed_path.isEmpty()) {
        return {};
    }

    const auto it = m_display_names.constFind(trimmed_path);
    return (it != m_display_names.constEnd() && !it->isEmpty()) ? *it : trimmed_path;
}

bool WalletQmlController::setWalletDisplayName(const QString& path, const QString& display_name)
{
    const QString trimmed_path = path.trimmed();
    if (trimmed_path.isEmpty()) {
        return false;
    }

    const QString trimmed_name = display_name.trimmed();
    const QString key = walletDisplayNameKey(trimmed_path);
    if (trimmed_name.isEmpty() || trimmed_name == trimmed_path) {
        m_display_names.remove(trimmed_path);
        m_preferences.post([key](QSettings& settings) {
            settings.remove(key);
            settings.sync();
        });
    } else {
        m_display_names.insert(trimmed_path, trimmed_name);
        m_preferences.post([key, trimmed_name](QSettings& settings) {
            settings.setValue(key, trimmed_name);
            settings.sync();
        });
    }

    {
        QMutexLocker locker(&m_wallets_mutex);
        for (WalletQmlModel* wallet : m_wallets) {
            if (wallet->name() == trimmed_path) {
                applyWalletDisplayName(wallet);
            }
        }
    }

    Q_EMIT walletDisplayNamesChanged();
    return true;
}

WalletQmlModel* WalletQmlController::selectedWallet() const
{
    return m_selected_wallet;
}

QList<QObject*> WalletQmlController::openWallets() const
{
    QMutexLocker locker(&m_wallets_mutex);
    return QList<QObject*>(m_wallets.begin(), m_wallets.end());
}

void WalletQmlController::unloadWallets()
{
    beginShutdown();
}

void WalletQmlController::beginShutdown()
{
    if (m_shutting_down) return;
    m_shutting_down = true;
    m_load_notifications->stopping = true;
    m_initialized = false;
    Q_EMIT initializedChanged();
    if (m_selected_wallet != m_empty_wallet) {
        m_selected_wallet = m_empty_wallet;
        Q_EMIT selectedWalletChanged();
    }
    const auto wallets = m_wallets;
    for (auto* wallet : wallets) removeWalletModel(wallet);
    retireWallet(m_empty_wallet, false);
    m_command_task.stop();
    m_signer_task.stop();
    // Release queued load notifications and disconnect the load-wallet handler
    // directly on the elastic pool rather than m_lifecycle_strand: an in-flight
    // migration rollback on m_lifecycle_strand may wait for already-notified
    // wallets to be destroyed before it can finish.
    auto handler = std::make_shared<std::unique_ptr<interfaces::Handler>>(std::move(m_handler_load_wallet));
    if (!m_session.pool().post([handler = std::move(handler), notifications = m_load_notifications, target = m_drain_target]() mutable {
        if (*handler) (*handler)->disconnect();
        handler->reset();
        auto sessions_to_release = notifications->takePendingSessions();
        sessions_to_release.clear();
        guithread::PostToGui([target] {
            if (auto* self = target->load(std::memory_order_acquire)) {
                self->m_notifications_drained = true;
                self->checkShutdownFinished();
            }
        });
    })) {
        m_notifications_drained = true;
    }
    m_lifecycle_strand.close();
    m_lifecycle_strand.whenDrained([target = m_drain_target] {
        guithread::PostToGui([target] {
            if (auto* self = target->load(std::memory_order_acquire)) {
                self->m_controller_drained = true;
                self->checkShutdownFinished();
            }
        });
    });
}

void WalletQmlController::retireWallet(WalletQmlModel* model, bool remove)
{
    if (!model || m_retiring_wallets.contains(model)) return;
    m_retiring_wallets.insert(model);
    const auto name = model->name();
    if (model != m_empty_wallet) m_retiring_wallet_names.insert(name);
    connect(model, &WalletQmlModel::shutdownFinished, this, [this, model, name] {
        m_retiring_wallets.remove(model);
        m_retiring_wallet_names.remove(name);
        if (model != m_empty_wallet) model->deleteLater();
        checkShutdownFinished();
    });
    model->beginShutdown(remove);
}

void WalletQmlController::checkShutdownFinished()
{
    if (m_shutting_down && m_controller_drained && m_notifications_drained && m_retiring_wallets.empty() && !m_shutdown_complete) {
        m_shutdown_complete = true;
        Q_EMIT walletsDrained();
    }
}

void WalletQmlController::registerWalletModel(WalletQmlModel* wallet_model)
{
    if (wallet_model && wallet_model->backup()) {
        wallet_model->backup()->setFileGuard(m_backup_file_guard);
    }
    connect(wallet_model, &WalletQmlModel::walletUnloaded, this, [this, wallet_model]() {
        removeWalletModel(wallet_model);
    }, Qt::QueuedConnection);
}

void WalletQmlController::removeWalletModel(WalletQmlModel* wallet_model, bool remove)
{
    if (!wallet_model || wallet_model == m_empty_wallet) {
        return;
    }

    QString wallet_name;
    WalletQmlModel* next_selected_wallet{nullptr};
    {
        QMutexLocker locker(&m_wallets_mutex);
        const auto wallet_it = std::find(m_wallets.begin(), m_wallets.end(), wallet_model);
        if (wallet_it == m_wallets.end()) {
            return;
        }

        wallet_name = wallet_model->name();
        for (WalletQmlModel* wallet : m_wallets) {
            if (wallet != wallet_model) {
                next_selected_wallet = wallet;
                break;
            }
        }
        m_wallets.erase(wallet_it);
    }

    if (m_selected_wallet == wallet_model) {
        m_selected_wallet = next_selected_wallet ? next_selected_wallet : m_empty_wallet;
        Q_EMIT selectedWalletChanged();
    }
    // Select the next wallet before dropping this one, so views never see a
    // selected wallet that is no longer open.
    Q_EMIT openWalletsChanged();

    Q_EMIT walletLoadStateChanged(wallet_name,
                                  WalletListModel::LoadState::Closed,
                                  QString{});
    setWalletLoaded(next_selected_wallet != nullptr);
    retireWallet(wallet_model, remove);
}

WalletQmlModel* WalletQmlController::addOrSelectWalletModel(std::shared_ptr<WalletSession> session, bool select)
{
    if (!session) {
        return nullptr;
    }

    if (m_shutting_down) {
        session->close(/*remove_wallet=*/false);
        return nullptr;
    }

    const QString loaded_wallet_name = session->walletName();
    WalletQmlModel* existing_wallet{nullptr};
    bool selection_changed{false};
    {
        QMutexLocker locker(&m_wallets_mutex);
        if (!m_wallets.empty()) {
            for (WalletQmlModel* wallet_model : m_wallets) {
                if (wallet_model->name() == loaded_wallet_name) {
                    existing_wallet = wallet_model;
                    if (select || m_selected_wallet == m_empty_wallet) {
                        selection_changed = (m_selected_wallet != wallet_model);
                        m_selected_wallet = wallet_model;
                    }
                    publishWalletInfo(wallet_model);
                    break;
                }
            }
        }
    }
    if (existing_wallet) {
        // Drop the duplicate wallet handle off the GUI thread.
        session->close(/*remove_wallet=*/false);
        applyWalletDisplayName(existing_wallet);
        Q_EMIT walletLoadStateChanged(existing_wallet->name(),
                                      WalletListModel::LoadState::Open,
                                      QString{});
        if (selection_changed || select) {
            Q_EMIT selectedWalletChanged();
        }
        setWalletLoaded(true);
        setNoWalletsFound(false);
        return existing_wallet;
    }

    if (!loaded_wallet_name.isEmpty() && !m_known_wallet_names.contains(loaded_wallet_name)) {
        m_known_wallet_names.append(loaded_wallet_name);
    }

    auto wallet_model = new WalletQmlModel(std::move(session));
    wallet_model->moveToThread(this->thread());
    registerWalletModel(wallet_model);
    const bool should_select = select || m_selected_wallet == m_empty_wallet;
    {
        QMutexLocker locker(&m_wallets_mutex);
        applyWalletDisplayName(wallet_model);
        if (should_select) {
            m_selected_wallet = wallet_model;
        }
        m_wallets.push_back(wallet_model);
    }
    Q_EMIT openWalletsChanged();
    subscribeWalletInfo(wallet_model);
    Q_EMIT walletLoadStateChanged(loaded_wallet_name,
                                  WalletListModel::LoadState::Open,
                                  QString{});
    publishWalletInfo(wallet_model);
    if (should_select) {
        Q_EMIT selectedWalletChanged();
    }
    setWalletLoaded(true);
    setNoWalletsFound(false);
    return wallet_model;
}

void WalletQmlController::createWalletAsync(const QString& name,
                                            SecureString passphrase,
                                            uint64_t wallet_creation_flags,
                                            WalletLoadAction load_action,
                                            bool report_create_error,
                                            WalletSetupFn setup_wallet)
{
    const QString wallet_name = name.trimmed();
    if (setup_wallet) {
        m_deferred_wallet_name = wallet_name;
    }
    setWalletLoadInProgress(true);

    if (!m_session.run(m_command_task, [node_session = &m_session,
                             preferences = &m_preferences, wallet_name, passphrase = std::move(passphrase),
                             wallet_creation_flags, setup_wallet = std::move(setup_wallet)](interfaces::Node& node) mutable {
        WalletCommandResult out;
        std::vector<bilingual_str> warnings;
        auto wallet = node.walletLoader().createWallet(wallet_name.toStdString(), passphrase, wallet_creation_flags, warnings);
        QmlUtil::ClearSecureString(passphrase);
        out.warnings = JoinWarnings(warnings);
        if (!wallet) {
            const auto error = util::ErrorString(wallet);
            out.error = QString::fromStdString(error.translated.empty() ? error.original : error.translated);
            if (out.error.isEmpty()) out.error = tr("Wallet creation failed.");
        } else if (setup_wallet && !(out.error = setup_wallet(**wallet)).isEmpty()) {
            (*wallet)->remove();
            // Core's remove() unloads the wallet from memory but leaves the
            // newly created blank wallet directory on disk (#737). Remove it
            // when possible, or tell the user clearly if it could not be removed.
            const QString wallet_dir_str = QString::fromStdString(node.walletLoader().getWalletDir());
            if (!wallet_dir_str.isEmpty() && !wallet_name.isEmpty()) {
                QDir created_dir(QDir(wallet_dir_str).filePath(wallet_name));
                if (created_dir.exists() && !created_dir.removeRecursively()) {
                    out.error = tr("%1 A blank wallet was left on disk at %2.").arg(out.error, created_dir.absolutePath());
                }
            }
        } else {
            out.session = WalletSession::Create(node_session->pool(), std::move(*wallet), node_session, preferences);
        }
        return out;
    }, [this, wallet_name, load_action, report_create_error](WalletCommandResult out) {
        if (m_deferred_wallet_name == wallet_name) m_deferred_wallet_name.clear();
        setWalletLoadWarnings(out.warnings);
        setWalletLoadInProgress(false);
        if (!out.session) {
            if (report_create_error) setWalletCreateError(out.error);
            else setWalletLoadError(out.error);
            return;
        }
        WalletQmlModel* wallet_model = addOrSelectWalletModel(std::move(out.session));
        if (load_action == WalletLoadAction::Load) Q_EMIT walletLoadSucceeded(wallet_model);
        else if (load_action == WalletLoadAction::Create) Q_EMIT walletCreateSucceeded(wallet_model);
    }, [this, wallet_name, report_create_error](std::exception_ptr) {
        if (m_deferred_wallet_name == wallet_name) m_deferred_wallet_name.clear();
        setWalletLoadInProgress(false);
        if (report_create_error) setWalletCreateError(tr("Wallet creation failed."));
        else setWalletLoadError(tr("Wallet creation failed."));
    })) {
        if (m_deferred_wallet_name == wallet_name) m_deferred_wallet_name.clear();
        setWalletLoadInProgress(false);
    }
}

void WalletQmlController::createSingleSigWallet(const QString &name, const QString &passphrase)
{
    if (m_wallet_load_in_progress) {
        return;
    }
    clearWalletCreateStatus();
    clearWalletLoadStatus();
    clearWalletMigrationStatus();
    if (!m_initialized) {
        setWalletCreateError(tr("Wallets are still loading. Try again in a moment."));
        return;
    }

    const QString name_error = walletNameAvailabilityError(name);
    if (!name_error.isEmpty()) {
        setWalletCreateError(name_error);
        return;
    }

    SecureString secure_passphrase{QmlUtil::SecureStringFromQString(passphrase)};
    createWalletAsync(name.trimmed(),
                      std::move(secure_passphrase),
                      wallet::WALLET_FLAG_DESCRIPTORS,
                      WalletLoadAction::Create,
                      /*report_create_error=*/true);
}

bool WalletQmlController::createExternalSignerWallet(const QString& name)
{
    clearWalletLoadStatus();
    clearWalletMigrationStatus();
    if (!m_initialized) {
        setWalletLoadError(tr("Wallets are still loading. Try again in a moment."));
        return false;
    }

    const QString wallet_name = name.trimmed();
    const QString name_error = walletNameAvailabilityError(wallet_name);
    if (!name_error.isEmpty()) {
        setWalletLoadError(name_error);
        return false;
    }

    if (!m_external_signer_path_configured) {
        setWalletLoadError(tr("Set an external signer path in Wallet settings first."));
        return false;
    }
    if (!m_external_signer_error.isEmpty()) {
        setWalletLoadError(m_external_signer_error);
        return false;
    }
    if (m_external_signer_count == 0) {
        setWalletLoadError(tr("Connect an external signer and try again."));
        return false;
    }
    if (m_external_signer_count > 1) {
        setWalletLoadError(tr("More than one external signer was found. Connect only one device and try again."));
        return false;
    }

    constexpr uint64_t flags = wallet::WALLET_FLAG_DESCRIPTORS |
        wallet::WALLET_FLAG_DISABLE_PRIVATE_KEYS |
        wallet::WALLET_FLAG_EXTERNAL_SIGNER;
    createWalletAsync(wallet_name,
                      SecureString{},
                      flags,
                      WalletLoadAction::Load,
                      /*report_create_error=*/false);
    return true;
}

void WalletQmlController::createWatchOnlyWallet(const QString &name, const QString &xpub)
{
    if (m_wallet_load_in_progress) {
        return;
    }
    clearWalletLoadStatus();
    clearWalletMigrationStatus();
    if (!m_initialized) {
        setWalletLoadError(tr("Wallets are still loading. Try again in a moment."));
        return;
    }

    const std::string xpub_str = xpub.trimmed().toStdString();
    CExtPubKey ext_pubkey = DecodeExtPubKey(xpub_str);
    if (!ext_pubkey.pubkey.IsValid()) {
        setWalletLoadError(tr("Invalid extended public key."));
        return;
    }

    const QString name_error = walletNameAvailabilityError(name);
    if (!name_error.isEmpty()) {
        setWalletLoadError(name_error);
        return;
    }

    const uint64_t creation_flags = wallet::WALLET_FLAG_DISABLE_PRIVATE_KEYS |
                                    wallet::WALLET_FLAG_DESCRIPTORS |
                                    wallet::WALLET_FLAG_BLANK_WALLET;
    std::vector<std::pair<std::string, bool>> descriptors = {
        {"wpkh(" + xpub_str + "/0/*)", /*internal=*/false},
        {"wpkh(" + xpub_str + "/1/*)", /*internal=*/true},
    };

    createWalletAsync(name.trimmed(),
                      SecureString{},
                      creation_flags,
                      WalletLoadAction::Create,
                      /*report_create_error=*/false,
                      [descriptors = std::move(descriptors)](interfaces::Wallet& wallet) {
        std::vector<wallet::ImportDescriptorRequest> requests;
        requests.reserve(descriptors.size());
        for (const auto& [desc_str, internal] : descriptors) {
            const std::string checksum = GetDescriptorChecksum(desc_str);
            if (checksum.empty()) {
                return WalletQmlController::tr("Failed to import descriptors into watch-only wallet.");
            }
            wallet::ImportDescriptorRequest req;
            req.descriptor = desc_str + "#" + checksum;
            req.active = true;
            req.internal = internal;
            req.range = std::pair<int64_t, int64_t>{0, 0};
            req.next_index = 0;
            requests.push_back(std::move(req));
        }

        const auto results = wallet.importDescriptors(requests);
        // A watch-only wallet needs both external and internal descriptors;
        // succeeding with only one would leave a half-created wallet.
        if (results.size() != requests.size() ||
            std::any_of(results.begin(), results.end(), [](const auto& r) { return r.has_error(); })) {
            return WalletQmlController::tr("Failed to import descriptors into watch-only wallet.");
        }
        return QString{};
    });
}

void WalletQmlController::importWallet(const QString& path)
{
    if (!m_initialized) {
        setWalletLoadError(tr("Wallets are still loading. Try again in a moment."));
        return;
    }
    startWalletImport(path);
}

void WalletQmlController::clearWalletCreateStatus()
{
    setWalletCreateError(QString());
}

void WalletQmlController::clearWalletLoadStatus()
{
    setWalletLoadInProgress(false);
    setWalletLoadError(QString());
    setWalletLoadWarnings(QString());
}

void WalletQmlController::migrateWallet(const QString& path, const QString& passphrase)
{
    if (!m_initialized) {
        setWalletMigrationError(tr("Wallets are still loading. Try again in a moment."));
        return;
    }
    startWalletMigration(path, QmlUtil::SecureStringFromQString(passphrase));
}

void WalletQmlController::clearWalletMigrationStatus()
{
    setWalletMigrationInProgress(false);
    setWalletMigrationError(QString());
}

bool WalletQmlController::validateXpub(const QString& xpub) const
{
    CExtPubKey ext_pubkey = DecodeExtPubKey(xpub.trimmed().toStdString());
    return ext_pubkey.pubkey.IsValid();
}

void WalletQmlController::requestOpenWalletSettings(WalletQmlModel* wallet)
{
    if (!wallet) return;
    Q_EMIT openWalletSettingsRequested(wallet);
}

void WalletQmlController::refreshExternalSignerStatus()
{
    if (m_shutting_down) return;
    struct SignerStatusResult {
        bool path_configured{false};
        int signer_count{0};
        QString signer_name;
        QString error;
    };
    m_session.run(m_signer_task, [](interfaces::Node& node) {
        SignerStatusResult out;
        const QString signer_path = QString::fromStdString(
            SettingToString(node.getPersistentSetting("signer")).value_or("")).trimmed();
        out.path_configured = !signer_path.isEmpty();
        if (out.path_configured) {
            node.forceSetting("signer", signer_path.toStdString());
        } else {
            node.forceSetting("signer", common::SettingsValue{});
        }

        try {
            auto signers = node.listExternalSigners();
            out.signer_count = static_cast<int>(signers.size());
            if (out.signer_count == 1) {
                out.signer_name = QString::fromStdString(signers.front()->getName());
            } else if (out.signer_count > 1) {
                out.error = tr("More than one external signer was found. Connect only one device.");
            }
        } catch (const std::runtime_error&) {
            out.error = tr("The signer command did not return valid output. Check that the path is correct.");
        }
        return out;
    }, [this](SignerStatusResult out) {
        setExternalSignerStatus(out.path_configured, out.signer_count, out.signer_name, out.error);
    });
}

void WalletQmlController::requestOpenReceive(WalletQmlModel* wallet)
{
    if (!wallet) return;
    Q_EMIT openReceiveRequested(wallet);
}

void WalletQmlController::requestClosePaymentRequestDetail(WalletQmlModel* wallet)
{
    if (!wallet) return;
    Q_EMIT closePaymentRequestDetailRequested(wallet);
}

QString WalletQmlController::normalizeWalletPath(const QString& path) const
{
    return NormalizeWalletPathHelper(path);
}

bool WalletQmlController::walletPathExists(const QString& path) const
{
    const QString normalized = normalizeWalletPath(path);
    return !normalized.isEmpty() && QFileInfo::exists(normalized);
}

bool WalletQmlController::walletNameExists(const QString& name) const
{
    const QString candidate = name.trimmed();
    if (candidate.isEmpty()) {
        return false;
    }

    for (const QString& real_name : m_known_wallet_names) {
        if (real_name.compare(candidate, Qt::CaseInsensitive) == 0) {
            return true;
        }
        // Reject names that collide with another wallet's stored display alias.
        if (walletDisplayName(real_name).compare(candidate, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }

    QMutexLocker locker(&m_wallets_mutex);
    for (WalletQmlModel* wallet : m_wallets) {
        if (wallet->name().compare(candidate, Qt::CaseInsensitive) == 0) {
            return true;
        }
        if (wallet->displayName().compare(candidate, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }

    return false;
}

QString WalletQmlController::walletNameAvailabilityError(const QString& name) const
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        return tr("Enter a wallet name.");
    }
    if (trimmed.endsWith(QLatin1Char('/')) || trimmed.endsWith(QLatin1Char('\\'))) {
        return tr("Wallet name cannot end with a path separator.");
    }

    if (walletNameExists(trimmed)) {
        return tr("A wallet with this name already exists");
    }

    return {};
}

QString WalletQmlController::walletImportErrorTitle() const
{
    const QString error = m_wallet_load_error.trimmed();
    if (error.isEmpty()) {
        return {};
    }

    if (ErrorContains(error, "legacy wallet") || ErrorContains(error, "migrat")) {
        return tr("This wallet needs to be migrated");
    }
    if (ErrorContains(error, "does not exist")) {
        return tr("We couldn't find that file");
    }
    if (ErrorContains(error, "already exists")) {
        return tr("A wallet with this name already exists");
    }
    if (ErrorContains(error, "verification failed") || ErrorContains(error, "not supported")) {
        return tr("This wallet type is not supported");
    }
    return tr("This wallet couldn't be imported");
}

QString WalletQmlController::walletImportErrorDescription() const
{
    const QString error = m_wallet_load_error.trimmed();
    if (error.isEmpty()) {
        return {};
    }

    if (ErrorContains(error, "legacy wallet") || ErrorContains(error, "migrat")) {
        return tr("The selected backup appears to come from a legacy wallet format. It needs to be migrated before it can be used here.");
    }
    if (ErrorContains(error, "does not exist")) {
        return tr("The selected file is no longer available at that location. Choose the backup file again and retry.");
    }
    if (ErrorContains(error, "already exists")) {
        return tr("Importing this backup would create a wallet that already exists in your wallet directory. Remove or rename the existing wallet first, then try again.");
    }
    if (ErrorContains(error, "verification failed") || ErrorContains(error, "not supported")) {
        return tr("The file looks like a wallet backup, but this application could not verify or open it in a supported format.");
    }
    return tr("The selected file could not be restored as a wallet. Check that it is a valid wallet backup, then try another file.");
}

QString WalletQmlController::walletImportErrorHelpText() const
{
    QString error = m_wallet_load_error.trimmed();
    if (error.isEmpty()) {
        return {};
    }

    if (ErrorContains(error, "legacy wallet") || ErrorContains(error, "migrat")) {
        return tr("If this is a legacy wallet backup, migrate it with the wallet migration tool before importing it here.");
    }
    return error;
}

QString WalletQmlController::inferRestoreWalletName(const QString& normalized_path) const
{
    const QFileInfo selected_path(normalized_path);
    if (!selected_path.exists() || selected_path.isDir()) {
        return {};
    }

    QString wallet_name;
    QString file_name = selected_path.fileName();

    if (file_name.compare("wallet.dat", Qt::CaseInsensitive) == 0) {
        wallet_name = selected_path.dir().dirName();
    } else if (file_name.toLower().endsWith(".legacy.bak")) {
        wallet_name = file_name.left(file_name.size() - QString(".legacy.bak").size());
    } else {
        wallet_name = selected_path.completeBaseName();
    }

    if (wallet_name.isEmpty()) {
        wallet_name = QStringLiteral("restored-wallet");
    }
    return wallet_name;
}

QString WalletQmlController::walletDisplayNameKey(const QString& path) const
{
    return QStringLiteral("walletDisplayNames/%1").arg(path);
}

void WalletQmlController::applyWalletDisplayName(WalletQmlModel* wallet_model) const
{
    if (!wallet_model) {
        return;
    }
    wallet_model->setDisplayName(walletDisplayName(wallet_model->name()));
}
void WalletQmlController::startWalletImport(const QString& path)
{
    const QString normalized_path = normalizeWalletPath(path);
    clearWalletMigrationStatus();
    clearWalletLoadStatus();
    clearLastImportedWalletInfo();

    if (normalized_path.isEmpty()) {
        setWalletLoadError(tr("Choose a wallet backup file."));
        return;
    }

    if (!QFileInfo::exists(normalized_path)) {
        setWalletLoadError(tr("The selected wallet path does not exist."));
        return;
    }

    const QString restore_wallet_name = inferRestoreWalletName(normalized_path);

    setWalletLoadInProgress(true);

    if (!m_session.run(m_command_task, [node_session = &m_session,
                             preferences = &m_preferences, normalized_path, restore_wallet_name](interfaces::Node& node) {
        WalletCommandResult out;
        std::vector<bilingual_str> warnings;
        auto wallet = node.walletLoader().restoreWallet(fs::PathFromString(normalized_path.toStdString()),
            restore_wallet_name.toStdString(), warnings, true);
        out.warnings = JoinWarnings(warnings);
        if (!wallet) {
            out.error = QString::fromStdString(util::ErrorString(wallet).translated);
        } else {
            out.imported_key_scheme = WalletQmlModel::keySchemeDisplayText(WalletQmlModel::keySchemeForWallet(**wallet));
            out.session = WalletSession::Create(node_session->pool(), std::move(*wallet), node_session, preferences);
        }
        return out;
    }, [this](WalletCommandResult out) {
        setWalletLoadInProgress(false);
        setWalletLoadWarnings(out.warnings);
        if (!out.session) {
            setWalletLoadError(out.error.isEmpty() ? tr("Wallet import failed.") : out.error);
            return;
        }
        setLastImportedWalletInfo(out.session->walletName(), out.imported_key_scheme);
        WalletQmlModel* wallet_model = addOrSelectWalletModel(std::move(out.session));
        Q_EMIT walletImportSucceeded(wallet_model);
    }, [this](std::exception_ptr) {
        setWalletLoadInProgress(false);
        setWalletLoadError(tr("Wallet import failed."));
    })) {
        setWalletLoadInProgress(false);
    }
}

void WalletQmlController::consumeWalletNotifications()
{
    if (m_shutting_down) return;
    auto loaded_sessions = m_load_notifications->takePendingSessions();
    for (auto& session : loaded_sessions) handleLoadWallet(std::move(session));
}

void WalletQmlController::handleLoadWallet(std::shared_ptr<WalletSession> session)
{
    // Multi-step create flows (currently watch-only) finish setup from the
    // worker result before publishing the wallet model.
    if (session && !m_deferred_wallet_name.isEmpty() &&
        session->walletName() == m_deferred_wallet_name) {
        session->close(/*remove_wallet=*/false);
        return;
    }
    // External wallet loads (e.g. RPC createwallet/loadwallet) must not steal
    // the active selection from a wallet already selected in the UI.
    addOrSelectWalletModel(std::move(session), /*select=*/false);
}

void WalletQmlController::initialize()
{
    if (m_initialized || m_initializing || m_shutting_down) return;
    // wallet_loader is not set when -disablewallet is passed; bail out.
    if (gArgs.GetBoolArg("-disablewallet", false)) {
        return;
    }
    m_initializing = true;
    struct InitResult {
        std::unique_ptr<interfaces::Handler> load_wallet_handler;
        QString wallet_dir;
        QStringList known_wallet_names;
        std::vector<std::shared_ptr<WalletSession>> initial_sessions;
    };
    const auto target = m_drain_target;
    auto notifications = m_load_notifications;
    const bool posted = m_session.postOn(m_lifecycle_strand,
        [target, notifications,
         node_session = &m_session, preferences = &m_preferences](interfaces::Node& node) mutable {
            if (notifications->stopping) return;
            auto result = std::make_shared<InitResult>();
            result->load_wallet_handler = node.walletLoader().handleLoadWallet(
                [target, notifications, node_session, preferences](std::unique_ptr<interfaces::Wallet> wallet) {
                    if (!wallet) return;
                    if (notifications->stopping) return;
                    auto session = WalletSession::Create(node_session->pool(), std::move(wallet), node_session, preferences);
                    if (!session) return;
                    {
                        std::lock_guard lock(notifications->mutex);
                        if (notifications->stopping) return;
                        notifications->sessions.push_back(std::move(session));
                    }
                    guithread::PostToGui([target] {
                        if (auto* self = target->load(std::memory_order_acquire)) {
                            self->consumeWalletNotifications();
                        }
                    });
                });

            result->wallet_dir = QString::fromStdString(node.walletLoader().getWalletDir());
            for (const auto& [wallet_path, info] : node.walletLoader().listWalletDir()) {
                Q_UNUSED(info);
                result->known_wallet_names.append(QString::fromStdString(wallet_path));
            }
            auto wallets = node.walletLoader().getWallets();
            result->initial_sessions.reserve(wallets.size());
            for (auto& wallet : wallets) {
                if (auto session = WalletSession::Create(node_session->pool(), std::move(wallet), node_session, preferences)) {
                    result->initial_sessions.push_back(std::move(session));
                }
            }

            if (notifications->stopping) {
                if (result->load_wallet_handler) result->load_wallet_handler->disconnect();
                result->load_wallet_handler.reset();
                result->initial_sessions.clear();
                return;
            }

            guithread::PostToGui([target, result = std::move(result), node_session]() mutable {
                auto* self = target->load(std::memory_order_acquire);
                if (!self || self->m_shutting_down) {
                    if (result->load_wallet_handler) {
                        auto handler = std::make_shared<std::unique_ptr<interfaces::Handler>>(std::move(result->load_wallet_handler));
                        node_session->pool().post([handler = std::move(handler)]() mutable {
                            if (*handler) (*handler)->disconnect();
                            handler->reset();
                        });
                    }
                    for (auto& session : result->initial_sessions) {
                        if (session) session->close(/*remove_wallet=*/false);
                    }
                    result->initial_sessions.clear();
                    return;
                }

                self->m_initializing = false;
                self->m_handler_load_wallet = std::move(result->load_wallet_handler);
                self->m_wallet_dir = std::move(result->wallet_dir);
                self->m_known_wallet_names = std::move(result->known_wallet_names);
                if (!self->m_wallet_dir.isEmpty()) {
                    const QString wallet_dir = self->m_wallet_dir;
                    self->m_backup_file_guard->wallet_files = [wallet_dir]() {
                        std::vector<QString> files;
                        QDirIterator it(wallet_dir, {QStringLiteral("wallet.dat")}, QDir::Files, QDirIterator::Subdirectories);
                        while (it.hasNext()) {
                            files.push_back(it.next());
                        }
                        return files;
                    };
                }

                QStringList loaded_wallet_names;
                loaded_wallet_names.reserve(static_cast<qsizetype>(result->initial_sessions.size()));
                for (auto& session : result->initial_sessions) {
                    const QString wallet_name = session->walletName();
                    loaded_wallet_names.append(wallet_name);
                    if (!wallet_name.isEmpty() && !self->m_known_wallet_names.contains(wallet_name)) {
                        self->m_known_wallet_names.append(wallet_name);
                    }
                    auto* wallet_model = new WalletQmlModel(std::move(session));
                    self->registerWalletModel(wallet_model);
                    self->applyWalletDisplayName(wallet_model);
                    self->m_wallets.push_back(wallet_model);
                    self->subscribeWalletInfo(wallet_model);
                }
                for (const QString& wallet_name : loaded_wallet_names) {
                    Q_EMIT self->walletLoadStateChanged(wallet_name,
                                                        WalletListModel::LoadState::Open,
                                                        QString{});
                }
                for (WalletQmlModel* wallet_model : self->m_wallets) {
                    self->publishWalletInfo(wallet_model);
                }
                if (!self->m_wallets.empty()) {
                    self->m_selected_wallet = self->m_wallets.front();
                    Q_EMIT self->openWalletsChanged();
                    self->setWalletLoaded(true);
                    self->setNoWalletsFound(false);
                    Q_EMIT self->selectedWalletChanged();
                }

                self->refreshExternalSignerStatus();
                self->m_initialized = true;
                Q_EMIT self->initializedChanged();
                self->consumeWalletNotifications();
            });
        });
    if (!posted) {
        m_initializing = false;
    }
}

void WalletQmlController::setWalletLoaded(bool loaded)
{
    if (m_is_wallet_loaded != loaded) {
        m_is_wallet_loaded = loaded;
        Q_EMIT isWalletLoadedChanged();
    }
}

void WalletQmlController::setNoWalletsFound(bool no_wallets_found)
{
    if (m_no_wallets_found != no_wallets_found) {
        m_no_wallets_found = no_wallets_found;
        Q_EMIT noWalletsFoundChanged();
    }
}

void WalletQmlController::startWalletLoad(const QString& path, const QString& wallet_format)
{
    clearWalletMigrationStatus();
    clearWalletLoadStatus();

    if (path.trimmed().isEmpty()) {
        setWalletLoadError(tr("Choose a wallet to open."));
        return;
    }

    const QString preset_target = wallet_format.isEmpty() ? QString{} : QDir::cleanPath(path);
    if (wallet_format == "bdb") {
        Q_EMIT walletMigrationRequired(preset_target);
        return;
    }

    setWalletLoadInProgress(true);
    if (!preset_target.isEmpty()) {
        Q_EMIT walletLoadStateChanged(preset_target, WalletListModel::LoadState::Loading, QString{});
    }

    const auto target_guard = m_drain_target;
    if (!m_session.run(m_command_task, [node_session = &m_session,
                             preferences = &m_preferences, path, preset_target, target_guard](interfaces::Node& node) {
        WalletCommandResult out;
        QString load_target = preset_target;
        if (load_target.isEmpty()) {
            QString resolved_format;
            load_target = ResolveManagedWalletReference(node.walletLoader(), path, &resolved_format);
            if (load_target.isEmpty()) {
                out.error = tr("The selected wallet is not available in the wallet directory.");
                return out;
            }
            if (resolved_format == "bdb") {
                out.migration_required = true;
                out.resolved_target = load_target;
                return out;
            }
            guithread::PostToGui([target_guard, load_target] {
                if (auto* self = target_guard->load(std::memory_order_acquire)) {
                    Q_EMIT self->walletLoadStateChanged(load_target, WalletListModel::LoadState::Loading, QString{});
                }
            });
        }
        out.resolved_target = load_target;
        std::vector<bilingual_str> warnings;
        auto wallet = node.walletLoader().loadWallet(load_target.toStdString(), warnings);
        out.warnings = JoinWarnings(warnings);
        if (!wallet) {
            out.error = QString::fromStdString(util::ErrorString(wallet).translated);
        } else {
            out.session = WalletSession::Create(node_session->pool(), std::move(*wallet), node_session, preferences);
        }
        return out;
    }, [this, preset_target](WalletCommandResult out) {
        setWalletLoadInProgress(false);
        setWalletLoadWarnings(out.warnings);
        if (out.migration_required) {
            Q_EMIT walletMigrationRequired(out.resolved_target);
            return;
        }
        if (!out.session) {
            const QString error = out.error.isEmpty() ? tr("Wallet could not be opened.") : out.error;
            setWalletLoadError(error);
            const QString state_target = out.resolved_target.isEmpty() ? preset_target : out.resolved_target;
            if (!state_target.isEmpty()) {
                Q_EMIT walletLoadStateChanged(state_target, WalletListModel::LoadState::LoadError, error);
            }
            return;
        }
        WalletQmlModel* wallet_model = addOrSelectWalletModel(std::move(out.session));
        Q_EMIT walletLoadSucceeded(wallet_model);
    }, [this, preset_target](std::exception_ptr) {
        setWalletLoadInProgress(false);
        const QString error = tr("Wallet could not be opened.");
        setWalletLoadError(error);
        if (!preset_target.isEmpty()) {
            Q_EMIT walletLoadStateChanged(preset_target, WalletListModel::LoadState::LoadError, error);
        }
    })) {
        setWalletLoadInProgress(false);
    }
}

void WalletQmlController::startWalletMigration(const QString& path, SecureString passphrase)
{
    clearWalletLoadStatus();
    clearWalletMigrationStatus();

    if (path.trimmed().isEmpty()) {
        QmlUtil::ClearSecureString(passphrase);
        setWalletMigrationError(tr("Choose a wallet to update."));
        Q_EMIT walletMigrationFailed();
        return;
    }

    setWalletMigrationInProgress(true);

    if (!m_session.run(m_command_task, [node_session = &m_session,
                             preferences = &m_preferences, path, passphrase = std::move(passphrase)](interfaces::Node& node) mutable {
        WalletCommandResult out;
        const QString wallet_reference = ResolveManagedWalletReference(node.walletLoader(), path);
        if (wallet_reference.isEmpty()) {
            QmlUtil::ClearSecureString(passphrase);
            out.error = tr("The selected wallet is not available in the wallet directory.");
            return out;
        }
        if (passphrase.empty() && node.walletLoader().isEncrypted(wallet_reference.toStdString())) {
            out.passphrase_required = true;
            out.resolved_target = wallet_reference;
            return out;
        }
        auto result = node.walletLoader().migrateWallet(wallet_reference.toStdString(), passphrase, /*load_wallet=*/true);
        QmlUtil::ClearSecureString(passphrase);
        if (!result) {
            out.error = QString::fromStdString(util::ErrorString(result).translated);
            if (out.error.isEmpty()) out.error = tr("Wallet update failed.");
        } else if (result->wallet) {
            out.session = WalletSession::Create(node_session->pool(), std::move(result->wallet), node_session, preferences);
        }
        return out;
    }, [this](WalletCommandResult out) {
        setWalletMigrationInProgress(false);
        if (out.passphrase_required) {
            Q_EMIT walletMigrationPassphraseRequired(out.resolved_target);
            return;
        }
        if (!out.error.isEmpty()) {
            setWalletMigrationError(out.error);
            Q_EMIT walletMigrationFailed();
            return;
        }
        addOrSelectWalletModel(std::move(out.session), /*select=*/true);
        clearWalletMigrationStatus();
        Q_EMIT walletMigrationSucceeded();
    }, [this](std::exception_ptr) {
        setWalletMigrationInProgress(false);
        setWalletMigrationError(tr("Wallet update failed."));
        Q_EMIT walletMigrationFailed();
    })) {
        setWalletMigrationInProgress(false);
    }
}

void WalletQmlController::setWalletCreateError(const QString& error)
{
    if (m_wallet_create_error != error) {
        m_wallet_create_error = error;
        Q_EMIT walletCreateErrorChanged();
    }
}

void WalletQmlController::setWalletLoadInProgress(bool in_progress)
{
    if (m_wallet_load_in_progress != in_progress) {
        m_wallet_load_in_progress = in_progress;
        Q_EMIT walletLoadInProgressChanged();
    }
}

void WalletQmlController::setWalletLoadError(const QString& error)
{
    if (m_wallet_load_error != error) {
        m_wallet_load_error = error;
        Q_EMIT walletLoadErrorChanged();
    }
}

void WalletQmlController::setWalletLoadWarnings(const QString& warnings)
{
    if (m_wallet_load_warnings != warnings) {
        m_wallet_load_warnings = warnings;
        Q_EMIT walletLoadWarningsChanged();
    }
}

void WalletQmlController::setWalletMigrationInProgress(bool in_progress)
{
    if (m_wallet_migration_in_progress != in_progress) {
        m_wallet_migration_in_progress = in_progress;
        Q_EMIT walletMigrationInProgressChanged();
    }
}

void WalletQmlController::setWalletMigrationError(const QString& error)
{
    if (m_wallet_migration_error != error) {
        m_wallet_migration_error = error;
        Q_EMIT walletMigrationErrorChanged();
    }
}

void WalletQmlController::setLastImportedWalletInfo(const QString& wallet_name, const QString& key_scheme)
{
    if (m_last_imported_wallet_name == wallet_name &&
        m_last_imported_wallet_key_scheme == key_scheme) {
        return;
    }

    m_last_imported_wallet_name = wallet_name;
    m_last_imported_wallet_key_scheme = key_scheme;
    Q_EMIT lastImportedWalletInfoChanged();
}

void WalletQmlController::clearLastImportedWalletInfo()
{
    setLastImportedWalletInfo(QString(), QString());
}

QString WalletQmlController::makeSuggestedExternalSignerWalletName(const QString& signer_name) const
{
    QString suggested = signer_name.trimmed();
    suggested.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_]")), QStringLiteral("_"));
    suggested.remove(QRegularExpression(QStringLiteral("^_+")));
    while (suggested.contains(QStringLiteral("__"))) {
        suggested.replace(QStringLiteral("__"), QStringLiteral("_"));
    }
    if (suggested.isEmpty()) {
        suggested = QStringLiteral("external_signer");
    }
    return suggested.left(20);
}

void WalletQmlController::setExternalSignerStatus(bool path_configured, int signer_count, const QString& signer_name, const QString& error)
{
    const QString suggested_name = makeSuggestedExternalSignerWalletName(signer_name);
    if (m_external_signer_path_configured == path_configured &&
        m_external_signer_count == signer_count &&
        m_external_signer_name == signer_name &&
        m_external_signer_error == error &&
        m_suggested_external_signer_wallet_name == suggested_name) {
        return;
    }

    m_external_signer_path_configured = path_configured;
    m_external_signer_count = signer_count;
    m_external_signer_name = signer_name;
    m_external_signer_error = error;
    m_suggested_external_signer_wallet_name = suggested_name;
    Q_EMIT externalSignerStatusChanged();
}

void WalletQmlController::setWalletLocationOpenError(const QString& error)
{
    if (m_wallet_location_open_error == error) {
        return;
    }

    m_wallet_location_open_error = error;
    Q_EMIT walletLocationOpenErrorChanged();
}

void WalletQmlController::setOpenLocalPathFnForTesting(OpenLocalPathFn fn)
{
    m_open_local_path_fn = std::move(fn);
}
