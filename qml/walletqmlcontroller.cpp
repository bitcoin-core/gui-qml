// Copyright (c) 2024-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/walletqmlcontroller.h>
#include <qml/backendexecutor.h>

#include <qml/models/walletqmlmodel.h>
#include <qml/util.h>
#include <qml/viewonlyimport.h>

#include <chain.h>
#include <common/args.h>
#include <common/settings.h>
#include <interfaces/chain.h>
#include <interfaces/handler.h>
#include <interfaces/node.h>
#include <interfaces/wallet.h>
#include <support/allocators/secure.h>
#include <univalue.h>
#include <util/fs.h>
#include <util/result.h>
#include <wallet/context.h>
#include <wallet/imports.h>
#include <wallet/scan.h>
#include <wallet/walletutil.h>
#include <wallet/wallet.h>
#include <util/translation.h>
#include <util/threadnames.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QDesktopServices>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSettings>
#include <QStringList>
#include <QTimer>
#include <QUrl>

struct WalletLoadNotifications {
    std::mutex mutex;
    std::atomic_bool stopping{false};
    std::vector<std::unique_ptr<interfaces::Wallet>> wallets;

    std::vector<std::unique_ptr<interfaces::Wallet>> takePendingWallets()
    {
        const std::lock_guard lock{mutex};
        return std::exchange(wallets, {});
    }
};

namespace {
struct WalletCommandResult {
    std::unique_ptr<interfaces::Wallet> wallet;
    QString error;
    QString warnings;
};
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

// The lowest height from which the node has every block up to the tip, or
// nullopt when it has them all. A pruned node dropped the older ones, and an
// assumeutxo node may not have them yet.
std::optional<int> FirstStoredHeight(interfaces::Chain& chain)
{
    // Like the wallet's check at load, only walk the blocks when some can be missing.
    if (!chain.havePruned() && !chain.hasAssumedValidChain()) return std::nullopt;
    const std::optional<int> tip{chain.getHeight()};
    if (!tip) return std::nullopt;
    int height{*tip};
    while (height > 0 && chain.haveBlockOnDisk(height - 1)) --height;
    if (height == 0) return std::nullopt;
    return height;
}

// The import rescans from the oldest timestamp, so it needs the blocks from then.
bool ScanBlocksMissing(interfaces::Chain& chain, std::optional<int> first_stored, std::optional<int64_t> oldest)
{
    int height{0};
    if (!first_stored || !oldest ||
        !chain.findFirstBlockWithTimeAndHeight(*oldest - TIMESTAMP_WINDOW, 0, interfaces::FoundBlock().height(height))) {
        return false;
    }
    return height < *first_stored;
}

// The oldest birth time whose rescan starts at a stored block, or nullopt for any.
std::optional<int64_t> EarliestScanTime(interfaces::Chain& chain)
{
    const std::optional<int> first{FirstStoredHeight(chain)};
    int64_t max_time{0};
    // One lookup, since getBlockHash() asserts if the chain got shorter in between.
    if (!first || !chain.findFirstBlockWithTimeAndHeight(0, *first - 1, interfaces::FoundBlock().maxTime(max_time))) return std::nullopt;
    // The rescan starts at the first block with a later maximum time than this, less the window.
    return max_time + TIMESTAMP_WINDOW + 1;
}

// remove() only unloads the wallet. Its files are deleted too, so the name can
// be used again. Returns the directory of database files that couldn't be.
std::optional<fs::path> DiscardCreatedWallet(interfaces::WalletLoader& loader, std::unique_ptr<interfaces::Wallet> wallet)
{
    const std::string name{wallet->getWalletName()};
    wallet::WalletContext* context{loader.context()};
    std::shared_ptr<wallet::CWallet> shared{context ? wallet::GetWallet(*context, name) : nullptr};
    wallet->remove();
    wallet.reset();
    if (!shared) return std::nullopt;
    const std::vector<fs::path> files{shared->GetDatabase().Files()};
    // The database closes once the last reference is gone.
    wallet::WaitForDeleteWallet(std::move(shared));
    std::optional<fs::path> left;
    for (const fs::path& file : files) {
        std::error_code error;
        // A file that isn't there, like an unused journal, gives no error.
        if (!fs::remove(file, error) && error) left = file.parent_path();
    }
    std::error_code error;
    // Removed only when empty. Files left in it that are not the database stay.
    if (!name.empty() && !files.empty() && !left) fs::remove(files.front().parent_path(), error);
    return left;
}

QString UndeletedWalletText(const fs::path& directory)
{
    //: %1 is a folder.
    return WalletQmlController::tr("Its wallet files couldn't be deleted, so its name stays taken. Delete them from %1 to use it again.")
        .arg(QString::fromStdString(fs::PathToString(directory)));
}

// A view-only import saves its descriptors before it rescans. The wallet's
// best block is already the tip then, so after a crash it would load without
// the older transactions. This records where the rescan starts until it ends,
// and whether every descriptor was saved.
struct PendingImport {
    int64_t start{0};
    bool installed{false};
};

// The marker belongs to the wallet file, not to its name.
std::string WalletPath(interfaces::WalletLoader& loader, const std::string& wallet_name)
{
    const fs::path path{fs::PathFromString(loader.getWalletDir()) / fs::PathFromString(wallet_name)};
    std::error_code error;
    const fs::path canonical{fs::weakly_canonical(path, error)};
    return fs::PathToString(error ? path : canonical);
}

QString PendingImportKey(const std::string& wallet_path)
{
    return QStringLiteral("pendingViewOnlyImports/%1").arg(QString::fromLatin1(QByteArray::fromStdString(wallet_path).toHex()));
}

bool SetPendingImport(const std::string& wallet_path, std::optional<PendingImport> pending)
{
    QSettings settings;
    const QString key{PendingImportKey(wallet_path)};
    settings.remove(key);
    if (pending) {
        settings.setValue(key + QStringLiteral("/start"), qlonglong(pending->start));
        settings.setValue(key + QStringLiteral("/installed"), pending->installed);
    }
    settings.sync();
    return settings.status() == QSettings::NoError;
}

std::optional<PendingImport> ReadPendingImport(const std::string& wallet_path)
{
    QSettings settings;
    const QString key{PendingImportKey(wallet_path)};
    const QVariant start{settings.value(key + QStringLiteral("/start"))};
    if (!start.isValid()) return std::nullopt;
    return PendingImport{start.toLongLong(), settings.value(key + QStringLiteral("/installed")).toBool()};
}

// What the wallet takes as now for an import: the median time of the tip.
int64_t ChainNow(interfaces::WalletLoader& loader)
{
    wallet::WalletContext* context{loader.context()};
    int64_t time{0};
    if (context && context->chain) {
        interfaces::Chain& chain{*context->chain};
        // One lookup, since getBlockHash() asserts if the chain got shorter in between.
        if (const std::optional<int> height{chain.getHeight()};
            height && chain.findFirstBlockWithTimeAndHeight(0, *height, interfaces::FoundBlock().mtpTime(time))) {
            return time;
        }
    }
    return QDateTime::currentSecsSinceEpoch();
}

ImportRescanResult ResumeImport(interfaces::Node& node, const std::string& wallet_name, int64_t time, RescanControl& control,
                                const std::function<void(int)>& progress)
{
    using Status = ImportRescanResult::Status;
    wallet::WalletContext* context{node.walletLoader().context()};
    const std::shared_ptr<wallet::CWallet> wallet{context ? wallet::GetWallet(*context, wallet_name) : nullptr};
    if (!wallet) return {Status::Stopped};
    wallet::WalletRescanReserver reserver{*wallet};
    // Another rescan of this wallet is running.
    if (!reserver.reserve()) return {Status::Failed};
    if (!control.attach([&wallet] { wallet->Scanner().Abort(); })) return {Status::Stopped};
    // The abort refers to this frame, and Scan can throw.
    const auto detach{qScopeGuard([&control] { control.detach(); })};
    const auto progress_handler{interfaces::MakeSignalHandler(
        wallet->ShowProgress.connect([&progress](const std::string&, int percent) { progress(percent); }))};
    int start_height{0};
    uint256 start_block;
    if (!wallet->chain().findFirstBlockWithTimeAndHeight(time - TIMESTAMP_WINDOW, 0,
                                                         interfaces::FoundBlock().hash(start_block).height(start_height))) {
        return {Status::Done};
    }
    const wallet::ScanResult result{wallet->Scanner().Scan(start_block, start_height, /*max_height=*/{}, reserver, /*save_progress=*/true)};
    if (result.status == wallet::ScanResult::SUCCESS) return {Status::Done};
    if (result.status == wallet::ScanResult::FAILURE) return {Status::Failed};
    int64_t last_time{0};
    const bool checkpoint{result.last_failed_block.IsNull() && !result.last_scanned_block.IsNull() &&
                          wallet->chain().findBlock(result.last_scanned_block, interfaces::FoundBlock().time(last_time))};
    return {Status::Stopped, checkpoint ? std::optional<int64_t>{last_time} : std::nullopt};
}

QString ImportErrorText(const wallet::ImportError& error)
{
    const bilingual_str& message{error.wallet_error.message};
    return QString::fromStdString(message.translated.empty() ? message.original : message.translated);
}
} // namespace

bool RescanControl::attach(std::function<void()> abort)
{
    const std::lock_guard lock{m_mutex};
    if (m_cancelled) return false;
    m_abort = std::move(abort);
    return true;
}

void RescanControl::detach()
{
    const std::lock_guard lock{m_mutex};
    m_abort = nullptr;
}

void RescanControl::cancel()
{
    const std::lock_guard lock{m_mutex};
    m_cancelled = true;
    if (m_abort) m_abort();
}

bool RescanControl::cancelled() const
{
    const std::lock_guard lock{m_mutex};
    return m_cancelled;
}

WalletQmlController::WalletQmlController(interfaces::Node& node, QObject *parent)
    : QObject(parent)
    , m_node(node)
    , m_empty_wallet(new WalletQmlModel(&node, this))
    , m_selected_wallet(m_empty_wallet)
    , m_wallet_command_executor(std::make_shared<BackendExecutor>())
    , m_load_notifications(std::make_shared<WalletLoadNotifications>())
    , m_notification_bridge(new QObject, [](QObject* bridge) {
        if (QThread::currentThread() == bridge->thread()) delete bridge;
        else bridge->deleteLater();
    })
    , m_open_local_path_fn([](const QString& path) {
        return QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    })
    , m_resume_import_fn([&node](const std::string& wallet_name, int64_t time, RescanControl& control,
                                 const std::function<void(int)>& progress) {
        return ResumeImport(node, wallet_name, time, control, progress);
    })
{
    m_empty_wallet->setNode(&m_node);
    m_wallet_command_executor->setObjectName(QStringLiteral("wallet-commands"));
    connect(m_wallet_command_executor.get(), &BackendExecutor::drained, this, [this] {
        m_controller_drained = true;
        checkShutdownFinished();
    });

}

WalletQmlController::~WalletQmlController()
{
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
        const QDir wallet_dir{QString::fromStdString(m_node.walletLoader().getWalletDir())};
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

    if (path.trimmed().isEmpty()) {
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

    QSettings settings;
    const QString display_name = settings.value(walletDisplayNameKey(trimmed_path)).toString().trimmed();
    return display_name.isEmpty() ? trimmed_path : display_name;
}

bool WalletQmlController::setWalletDisplayName(const QString& path, const QString& display_name)
{
    const QString trimmed_path = path.trimmed();
    if (trimmed_path.isEmpty()) {
        return false;
    }

    const QString trimmed_name = display_name.trimmed();
    QSettings settings;
    if (trimmed_name.isEmpty() || trimmed_name == trimmed_path) {
        settings.remove(walletDisplayNameKey(trimmed_path));
    } else {
        settings.setValue(walletDisplayNameKey(trimmed_path), trimmed_name);
    }
    settings.sync();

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
    for (const auto& [name, control] : m_import_rescans) control->cancel();
    if (m_import_rescan_executor) m_import_rescan_executor->shutdown();
    m_notification_cleanup_executor = std::make_unique<BackendExecutor>();
    m_notification_cleanup_executor->setObjectName(QStringLiteral("wallet-notifications"));
    connect(m_notification_cleanup_executor.get(), &BackendExecutor::drained, this, [this] {
        m_notifications_drained = true;
        checkShutdownFinished();
    });
    m_notification_cleanup_executor->submit(this, [notifications = m_load_notifications] {
        auto wallets_to_release = notifications->takePendingWallets();
        wallets_to_release.clear();
    }, [] {});
    m_notification_cleanup_executor->shutdown();
    m_wallet_command_executor->submit(this, [handler = std::move(m_handler_load_wallet)]() mutable {
        if (handler) handler->disconnect();
        handler.reset();
    }, [] {});
    m_wallet_command_executor->shutdown();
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
    if (m_shutting_down && m_controller_drained && m_notifications_drained && m_import_rescans_drained &&
        m_retiring_wallets.empty() && !m_shutdown_complete) {
        m_shutdown_complete = true;
        Q_EMIT walletsDrained();
    }
}

void WalletQmlController::registerWalletModel(WalletQmlModel* wallet_model)
{
    connect(wallet_model, &WalletQmlModel::walletUnloaded, this, [this, wallet_model]() {
        removeWalletModel(wallet_model);
    }, Qt::QueuedConnection);
    resumeInterruptedImport(wallet_model);
}

void WalletQmlController::resumeInterruptedImport(WalletQmlModel* wallet_model)
{
    const QString name{wallet_model->name()};
    // A cancelled job belonged to a model that closed. It still runs, and stops at once.
    if (const auto it{m_import_rescans.find(name)}; it != m_import_rescans.end() && !it->second->cancelled()) return;
    const std::string path{WalletPath(m_node.walletLoader(), name.toStdString())};
    const std::optional<PendingImport> pending{ReadPendingImport(path)};
    if (!pending) return;
    // Rescanning can't add the descriptors that were never saved.
    if (!pending->installed) {
        wallet_model->setHistoryRecovery(QStringLiteral("incomplete"));
        return;
    }
    if (!m_import_rescan_executor) {
        m_import_rescan_executor = std::make_unique<BackendExecutor>();
        m_import_rescan_executor->setObjectName(QStringLiteral("wallet-import-rescan"));
        m_import_rescans_drained = false;
        connect(m_import_rescan_executor.get(), &BackendExecutor::drained, this, [this] {
            m_import_rescans_drained = true;
            checkShutdownFinished();
        });
    }
    auto control{std::make_shared<RescanControl>()};
    m_import_rescans[name] = control;
    wallet_model->setHistoryRecovery(QStringLiteral("running"));
    const QPointer<WalletQmlModel> model{wallet_model};
    auto progress = [bridge = m_notification_bridge, model](int percent) {
        QMetaObject::invokeMethod(bridge.get(), [model, percent] {
            if (model) model->setHistoryRecovery(QStringLiteral("running"), percent < 100 ? percent : -1);
        }, Qt::QueuedConnection);
    };
    const auto finished = [this, name, control, model](bool failed) {
        const auto it{m_import_rescans.find(name)};
        if (it != m_import_rescans.end() && it->second == control) m_import_rescans.erase(it);
        if (model) model->setHistoryRecovery(failed ? QStringLiteral("failed") : QString{});
    };
    m_import_rescan_executor->submit(this, [resume = m_resume_import_fn, name = name.toStdString(), path, start = pending->start,
                                            control, progress = std::move(progress)] {
        using Status = ImportRescanResult::Status;
        const ImportRescanResult result{resume(name, start, *control, progress)};
        if (result.status == Status::Done) {
            SetPendingImport(path, std::nullopt);
        } else if (result.status == Status::Stopped && result.checkpoint && *result.checkpoint > start) {
            // The next rescan starts a window before the last block read.
            SetPendingImport(path, PendingImport{*result.checkpoint, /*installed=*/true});
        }
        // The marker stays otherwise, so the next load tries again.
        return result.status;
    }, [finished](ImportRescanResult::Status status) {
        finished(status != ImportRescanResult::Status::Done);
    }, [finished](std::exception_ptr) {
        finished(/*failed=*/true);
    });
}

void WalletQmlController::retryHistoryRecovery(WalletQmlModel* wallet)
{
    if (!wallet || m_shutting_down || wallet->historyRecovery() != QStringLiteral("failed")) return;
    resumeInterruptedImport(wallet);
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
    if (const auto it{m_import_rescans.find(wallet_name)}; it != m_import_rescans.end()) it->second->cancel();
    retireWallet(wallet_model, remove);
}

WalletQmlModel* WalletQmlController::addOrSelectWalletModel(std::unique_ptr<interfaces::Wallet> wallet)
{
    if (!wallet) {
        return nullptr;
    }

    if (m_shutting_down) {
        retireWallet(new WalletQmlModel(std::move(wallet), &m_node), false);
        return nullptr;
    }

    bool selected_existing_wallet{false};
    {
        QMutexLocker locker(&m_wallets_mutex);
        if (!m_wallets.empty()) {
            const QString name = QString::fromStdString(wallet->getWalletName());
            for (WalletQmlModel* wallet_model : m_wallets) {
                if (wallet_model->name() == name) {
                    m_selected_wallet = wallet_model;
                    selected_existing_wallet = true;
                    publishWalletInfo(wallet_model);
                    break;
                }
            }
        }
    }
    if (selected_existing_wallet) {
        applyWalletDisplayName(m_selected_wallet);
        Q_EMIT walletLoadStateChanged(m_selected_wallet->name(),
                                      WalletListModel::LoadState::Open,
                                      QString{});
        Q_EMIT selectedWalletChanged();
        setWalletLoaded(true);
        setNoWalletsFound(false);
        return m_selected_wallet;
    }

    const QString loaded_wallet_name = QString::fromStdString(wallet->getWalletName());
    auto wallet_model = new WalletQmlModel(std::move(wallet), &m_node);
    wallet_model->moveToThread(this->thread());
    registerWalletModel(wallet_model);
    {
        QMutexLocker locker(&m_wallets_mutex);
        applyWalletDisplayName(wallet_model);
        m_selected_wallet = wallet_model;
        m_wallets.push_back(m_selected_wallet);
    }
    Q_EMIT openWalletsChanged();
    subscribeWalletInfo(wallet_model);
    Q_EMIT walletLoadStateChanged(loaded_wallet_name,
                                  WalletListModel::LoadState::Open,
                                  QString{});
    publishWalletInfo(wallet_model);
    Q_EMIT selectedWalletChanged();
    setWalletLoaded(true);
    setNoWalletsFound(false);
    return wallet_model;
}

void WalletQmlController::createWalletAsync(const QString& name,
                                            SecureString passphrase,
                                            uint64_t wallet_creation_flags,
                                            WalletLoadAction load_action,
                                            bool report_create_error,
                                            WalletSetupFn setup_wallet,
                                            WalletCheckFn check_before_create,
                                            std::shared_ptr<RescanControl> import_control)
{
    const QString wallet_name = name.trimmed();
    if (setup_wallet) {
        m_deferred_wallet_name = wallet_name;
    }
    setWalletLoadInProgress(true);

    m_wallet_command_executor->submit(this, [node = &m_node, wallet_name, passphrase = std::move(passphrase),
                            wallet_creation_flags, setup_wallet = std::move(setup_wallet),
                            check_before_create = std::move(check_before_create)]() mutable {
        WalletCommandResult out;
        if (check_before_create && !(out.error = check_before_create()).isEmpty()) {
            QmlUtil::ClearSecureString(passphrase);
            return out;
        }
        std::vector<bilingual_str> warnings;
        auto wallet = node->walletLoader().createWallet(wallet_name.toStdString(), passphrase, wallet_creation_flags, warnings);
        QmlUtil::ClearSecureString(passphrase);
        out.warnings = JoinWarnings(warnings);
        if (!wallet) {
            const auto error = util::ErrorString(wallet);
            out.error = QString::fromStdString(error.translated.empty() ? error.original : error.translated);
            if (out.error.isEmpty()) out.error = tr("Wallet creation failed.");
            return out;
        }
        const std::string path{WalletPath(node->walletLoader(), wallet_name.toStdString())};
        // A marker left by a wallet deleted outside the app isn't this one's.
        SetPendingImport(path, std::nullopt);
        bool keep_wallet{false};
        if (setup_wallet) {
            try {
                out.error = setup_wallet(**wallet, keep_wallet);
            } catch (const std::exception&) {
                keep_wallet = false;
                out.error = tr("Wallet creation failed.");
            }
        }
        if (out.error.isEmpty()) {
            out.wallet = std::move(*wallet);
        } else if (!keep_wallet) {
            if (const auto left{DiscardCreatedWallet(node->walletLoader(), std::move(*wallet))}) {
                // The marker stays, so the leftover wallet loads with a warning.
                out.error += QLatin1Char(' ') + UndeletedWalletText(*left);
            } else {
                SetPendingImport(path, std::nullopt);
            }
        }
        return out;
    }, [this, wallet_name, load_action, report_create_error, import_control](WalletCommandResult out) {
        if (m_deferred_wallet_name == wallet_name) m_deferred_wallet_name.clear();
        setWalletLoadWarnings(out.warnings);
        setWalletLoadInProgress(false);
        // A cancel can arrive after the worker last checked for one.
        if (out.wallet && import_control && import_control->cancelled()) {
            setWalletLoadError(tr("The import was cancelled, and its wallet was deleted."));
            m_wallet_command_executor->submit(this, [node = &m_node, wallet = std::move(out.wallet), wallet_name]() mutable {
                const auto left{DiscardCreatedWallet(node->walletLoader(), std::move(wallet))};
                if (!left) SetPendingImport(WalletPath(node->walletLoader(), wallet_name.toStdString()), std::nullopt);
                return left ? UndeletedWalletText(*left) : QString{};
            }, [this](const QString& undeleted) {
                if (!undeleted.isEmpty()) setWalletLoadError(tr("The import was cancelled.") + QLatin1Char(' ') + undeleted);
            });
            return;
        }
        if (!out.wallet) {
            if (report_create_error) setWalletCreateError(out.error);
            else setWalletLoadError(out.error);
            return;
        }
        WalletQmlModel* wallet_model = addOrSelectWalletModel(std::move(out.wallet));
        if (load_action == WalletLoadAction::Load) Q_EMIT walletLoadSucceeded(wallet_model);
        else if (load_action == WalletLoadAction::Create) Q_EMIT walletCreateSucceeded(wallet_model);
    }, [this, report_create_error](std::exception_ptr) {
        m_deferred_wallet_name.clear();
        setWalletLoadInProgress(false);
        if (report_create_error) setWalletCreateError(tr("Wallet creation failed."));
        else setWalletLoadError(tr("Wallet creation failed."));
    });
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

    refreshExternalSignerStatus();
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

void WalletQmlController::createWatchOnlyWallet(const QString& name, const QString& import_text, qint64 birth_time,
                                                const QString& address_type)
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

    ViewOnlyImport input{ParseViewOnlyImport(import_text, address_type)};
    if (input.kind == ViewOnlyImport::Kind::Empty) {
        setWalletLoadError(tr("Enter descriptors, or an extended public key (xpub)."));
        return;
    }
    if (!input.error.isEmpty()) {
        setWalletLoadError(input.error);
        return;
    }
    if (input.requests.empty()) {
        setWalletLoadError(tr("Choose the address type of this key."));
        return;
    }
    if (!input.undated.empty()) {
        if (birth_time < 0) {
            setWalletLoadError(tr("Choose when this wallet was created."));
            return;
        }
        for (const size_t index : input.undated) input.requests[index].timestamp = birth_time;
    }

    const QString name_error = walletNameAvailabilityError(name);
    if (!name_error.isEmpty()) {
        setWalletLoadError(name_error);
        return;
    }

    const uint64_t creation_flags = wallet::WALLET_FLAG_DISABLE_PRIVATE_KEYS |
                                    wallet::WALLET_FLAG_DESCRIPTORS |
                                    wallet::WALLET_FLAG_BLANK_WALLET;
    // Only undated requests take the chosen date, so a dated one can need pruned blocks whatever the date.
    std::optional<int64_t> oldest_dated;
    for (size_t i = 0; i < input.requests.size(); ++i) {
        const std::optional<int64_t>& time{input.requests[i].timestamp};
        if (time && std::ranges::find(input.undated, i) == input.undated.end()) oldest_dated = std::min(oldest_dated.value_or(*time), *time);
    }
    const std::optional<int64_t> chosen_date{input.undated.empty() ? std::nullopt : std::optional{birth_time}};
    std::vector<wallet::ImportDescriptorRequest> requests{std::move(input.requests)};
    auto control{std::make_shared<RescanControl>()};
    m_import_control = control;
    setImportProgress(-1);
    createWalletAsync(name.trimmed(),
                      SecureString{},
                      creation_flags,
                      WalletLoadAction::Create,
                      /*report_create_error=*/false,
                      [node = &m_node, requests, control, guard = QPointer{this},
                       bridge = m_notification_bridge](interfaces::Wallet& wallet, bool& keep_wallet) mutable {
        const QString cancelled{WalletQmlController::tr("The import was cancelled, and its wallet was deleted.")};
        if (!control->attach([&wallet] { wallet.abortRescan(); })) return cancelled;
        // The abort refers to this wallet, which is gone once this returns or throws.
        const auto detach{qScopeGuard([&control] { control->detach(); })};
        const std::string path{WalletPath(node->walletLoader(), wallet.getWalletName())};
        // Resolved here, so the marker starts where the wallet's rescan does.
        const int64_t start{ResolveImportTimes(requests, ChainNow(node->walletLoader()))};
        // Without the marker, a crash during the rescan would leave the wallet missing history unnoticed.
        if (!SetPendingImport(path, PendingImport{start, /*installed=*/false})) {
            return WalletQmlController::tr("The app couldn't save its settings, which it needs to finish the import if it closes during it. Check that its settings can be written, then try again.");
        }
        std::vector<wallet::ImportResult> results;
        {
            // The rescan starts after every request is handled, even when some failed.
            bool checked{false};
            const auto progress{wallet.handleShowProgress([&, control, guard, bridge](const std::string&, int percent) {
                if (!std::exchange(checked, true)) {
                    const wallet::CWallet* raw_wallet{wallet.wallet()};
                    if (raw_wallet && DescriptorsSaved(*raw_wallet, requests)) SetPendingImport(path, PendingImport{start, /*installed=*/true});
                }
                // Starting a rescan clears an earlier abort.
                if (control->cancelled()) wallet.abortRescan();
                QMetaObject::invokeMethod(bridge.get(), [guard, percent] {
                    if (guard) guard->setImportProgress(percent < 100 ? percent : -1);
                }, Qt::QueuedConnection);
            })};
            // Imports the descriptors, then rescans from the oldest timestamp.
            results = wallet.importDescriptors(requests);
        }
        if (control->cancelled()) return cancelled;
        for (const wallet::ImportResult& result : results) {
            if (result.has_error()) return ImportErrorText(*result.error);
        }
        // Shutdown stops the rescan early without an error. The next start finishes it.
        if (node->shutdownRequested()) {
            SetPendingImport(path, PendingImport{start, /*installed=*/true});
            keep_wallet = true;
            return WalletQmlController::tr("The import will finish the next time the app starts.");
        }
        SetPendingImport(path, std::nullopt);
        return QString{};
    }, [node = &m_node, oldest_dated, chosen_date, guard = QPointer{this}, bridge = m_notification_bridge] {
        // Checked before the wallet file exists, so another date can be tried with the same name.
        wallet::WalletContext* context{node->walletLoader().context()};
        if (!context || !context->chain) return QString{};
        const std::optional<int> first_stored{FirstStoredHeight(*context->chain)};
        if (ScanBlocksMissing(*context->chain, first_stored, oldest_dated)) {
            return WalletQmlController::tr("This node doesn't have the blocks from when these descriptors were created, so it can't find their older transactions. Import them on a node that has all blocks.");
        }
        if (ScanBlocksMissing(*context->chain, first_stored, chosen_date)) {
            // The node pruned since the form offered this date, so offer the new oldest one.
            QMetaObject::invokeMethod(bridge.get(), [guard] {
                if (guard) guard->refreshImportHistoryStart();
            }, Qt::QueuedConnection);
            return WalletQmlController::tr("This node doesn't have the blocks from when this wallet was created, so it can't find the older transactions. Choose a later date, or import it on a node that has all blocks.");
        }
        return QString{};
    }, control);
}

void WalletQmlController::refreshImportHistoryStart()
{
    m_wallet_command_executor->submit(this, [node = &m_node] {
        wallet::WalletContext* context{node->walletLoader().context()};
        if (!context || !context->chain) return qint64{-1};
        return qint64{EarliestScanTime(*context->chain).value_or(-1)};
    }, [this](qint64 start) {
        if (m_import_history_start == start) return;
        m_import_history_start = start;
        Q_EMIT importHistoryStartChanged();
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

QVariantMap WalletQmlController::describeViewOnlyImport(const QString& import_text, const QString& address_type) const
{
    return DescribeViewOnlyImport(import_text, address_type);
}

void WalletQmlController::cancelViewOnlyImport()
{
    if (m_import_control) m_import_control->cancel();
}

void WalletQmlController::setImportProgress(int progress)
{
    if (m_import_progress == progress) return;
    m_import_progress = progress;
    Q_EMIT importProgressChanged();
}

void WalletQmlController::requestOpenWalletSettings(WalletQmlModel* wallet)
{
    if (!wallet) return;
    Q_EMIT openWalletSettingsRequested(wallet);
}

void WalletQmlController::refreshExternalSignerStatus()
{
    const QString signer_path = QString::fromStdString(
        SettingToString(m_node.getPersistentSetting("signer")).value_or("")).trimmed();
    const bool path_configured = !signer_path.isEmpty();
    if (path_configured) {
        m_node.forceSetting("signer", signer_path.toStdString());
    } else {
        m_node.forceSetting("signer", common::SettingsValue{});
    }
    int signer_count = 0;
    QString signer_name;
    QString error;

    try {
        auto signers = m_node.listExternalSigners();
        signer_count = static_cast<int>(signers.size());
        if (signer_count == 1) {
            signer_name = QString::fromStdString(signers.front()->getName());
        } else if (signer_count > 1) {
            error = tr("More than one external signer was found. Connect only one device.");
        }
    } catch (const std::runtime_error&) {
        error = tr("The signer command did not return valid output. Check that the path is correct.");
    }

    setExternalSignerStatus(path_configured, signer_count, signer_name, error);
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
    if (path.isEmpty()) {
        return {};
    }

    const QUrl url(path);
    QString normalized = url.isLocalFile() ? url.toLocalFile() : path;
    return QFileInfo(normalized).absoluteFilePath();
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

    for (const auto& [wallet_path, info] : m_node.walletLoader().listWalletDir()) {
        Q_UNUSED(info);
        const QString real_name = QString::fromStdString(wallet_path);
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
    const QString error = m_wallet_load_error.trimmed();
    if (error.isEmpty()) {
        return {};
    }

    if (ErrorContains(error, "legacy wallet") || ErrorContains(error, "migrat")) {
        return tr("If this is a legacy wallet backup, migrate it with the wallet migration tool before importing it here.");
    }
    return error;
}

QString WalletQmlController::inferWalletLoadTarget(const QString& normalized_path) const
{
    const QFileInfo selected_path(normalized_path);
    if (!selected_path.exists()) {
        return {};
    }

    const QString wallet_dir_path = QDir::cleanPath(
        QFileInfo(QString::fromStdString(m_node.walletLoader().getWalletDir())).absoluteFilePath());
    const QDir wallet_dir(wallet_dir_path);

    auto walletTargetFromDir = [&wallet_dir, &wallet_dir_path](const QString& dir_path) {
        const QString clean_dir_path = QDir::cleanPath(dir_path);
        const QString relative_path = wallet_dir.relativeFilePath(clean_dir_path);
        // Wallet loader accepts wallet names relative to -walletdir. Use those
        // when possible so nested wallets resolve to "subdir/name". For the
        // top-level wallet directory, keep the absolute path so it remains a
        // valid load target instead of colliding with the "restore" branch.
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

    const QString file_name = selected_path.fileName();
    const QString parent_dir_path = QDir::cleanPath(selected_path.dir().absolutePath());

    if (file_name.compare("wallet.dat", Qt::CaseInsensitive) == 0) {
        // A wallet.dat selected inside wallet storage should be loaded via its
        // containing wallet directory. The file itself may also just be a
        // copied backup, so only treat it as loadable when it already lives
        // inside the configured wallet directory.
        const QString relative_parent = wallet_dir.relativeFilePath(parent_dir_path);
        if (!relative_parent.startsWith("..") || parent_dir_path == wallet_dir_path) {
            return walletTargetFromDir(parent_dir_path);
        }
        return {};
    }

    // Current Bitcoin Core still supports top-level data files in -walletdir
    // for backwards compatibility. Those should be loaded by file name.
    if (parent_dir_path == wallet_dir_path) {
        return file_name;
    }

    return {};
}

QString WalletQmlController::resolveManagedWalletReference(const QString& path, QString* wallet_format) const
{
    if (wallet_format) {
        wallet_format->clear();
    }

    if (path.isEmpty()) {
        return {};
    }

    const QString candidate = QDir::cleanPath(path);
    const auto wallet_dir_entries = m_node.walletLoader().listWalletDir();

    // Wallet selector entries come from listWalletDir(), which reports wallet
    // names relative to -walletdir. Accept those names directly before trying
    // to interpret the value as a filesystem path.
    for (const auto& [wallet_path, format] : wallet_dir_entries) {
        const QString listed_wallet = QDir::cleanPath(QString::fromStdString(wallet_path));
        if (listed_wallet == candidate) {
            if (wallet_format) {
                *wallet_format = QString::fromStdString(format);
            }
            return listed_wallet;
        }
    }

    const QString normalized_path = normalizeWalletPath(path);
    if (normalized_path.isEmpty() || !QFileInfo::exists(normalized_path)) {
        return {};
    }

    const QString load_target = inferWalletLoadTarget(normalized_path);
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

QString WalletQmlController::inferRestoreWalletName(const QString& normalized_path) const
{
    const QFileInfo selected_path(normalized_path);
    if (!selected_path.exists() || selected_path.isDir()) {
        return {};
    }

    QString wallet_name;
    const QString file_name = selected_path.fileName();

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

    m_wallet_command_executor->submit(this, [node = &m_node, normalized_path, restore_wallet_name] {
        WalletCommandResult out;
        // A marker left by a wallet deleted outside the app isn't the restored one's. Cleared
        // before the restore loads the wallet, and only when nothing is there, since restoring
        // over an existing wallet fails and that wallet may still need its marker.
        const std::string target{WalletPath(node->walletLoader(), restore_wallet_name.toStdString())};
        std::error_code exists_error;
        if (!std::filesystem::exists(fs::PathFromString(target), exists_error) && !exists_error) SetPendingImport(target, std::nullopt);
        std::vector<bilingual_str> warnings;
        auto wallet = node->walletLoader().restoreWallet(fs::PathFromString(normalized_path.toStdString()),
            restore_wallet_name.toStdString(), warnings, true);
        out.warnings = JoinWarnings(warnings);
        if (!wallet) out.error = QString::fromStdString(util::ErrorString(wallet).translated);
        else out.wallet = std::move(*wallet);
        return out;
    }, [this](WalletCommandResult out) {
        setWalletLoadInProgress(false);
        setWalletLoadWarnings(out.warnings);
        if (!out.wallet) {
            setWalletLoadError(out.error.isEmpty() ? tr("Wallet import failed.") : out.error);
            return;
        }
        setLastImportedWalletInfo(QString::fromStdString(out.wallet->getWalletName()), describeImportedWalletKeyScheme(*out.wallet));
        WalletQmlModel* wallet_model = addOrSelectWalletModel(std::move(out.wallet));
        Q_EMIT walletImportSucceeded(wallet_model);
    }, [this](std::exception_ptr) {
        setWalletLoadInProgress(false);
        setWalletLoadError(tr("Wallet import failed."));
    });
}

void WalletQmlController::consumeWalletNotifications()
{
    if (m_shutting_down) return;
    auto loaded_wallets = m_load_notifications->takePendingWallets();
    for (auto& wallet : loaded_wallets) handleLoadWallet(std::move(wallet));
}

void WalletQmlController::handleLoadWallet(std::unique_ptr<interfaces::Wallet> wallet)
{
    // Multi-step create flows (currently watch-only) finish setup from the
    // worker result before publishing the wallet model.
    if (wallet && !m_deferred_wallet_name.isEmpty() &&
        QString::fromStdString(wallet->getWalletName()) == m_deferred_wallet_name) {
        return;
    }
    addOrSelectWalletModel(std::move(wallet));
}

void WalletQmlController::initialize()
{
    if (m_initialized || m_shutting_down) return;
    // wallet_loader is not set when -disablewallet is passed; bail out.
    if (gArgs.GetBoolArg("-disablewallet", false)) {
        return;
    }
    const QPointer<WalletQmlController> guard{this};
    m_handler_load_wallet = m_node.walletLoader().handleLoadWallet([guard, bridge = m_notification_bridge, notifications = m_load_notifications](std::unique_ptr<interfaces::Wallet> wallet) {
        {
            std::lock_guard lock(notifications->mutex);
            if (notifications->stopping) return;
            notifications->wallets.push_back(std::move(wallet));
        }
        QMetaObject::invokeMethod(bridge.get(), [guard] {
            if (guard) guard->consumeWalletNotifications();
        }, Qt::QueuedConnection);
    });

    auto wallets = m_node.walletLoader().getWallets();
    QStringList loaded_wallet_names;
    loaded_wallet_names.reserve(static_cast<qsizetype>(wallets.size()));
    for (auto& wallet : wallets) {
        loaded_wallet_names.append(QString::fromStdString(wallet->getWalletName()));
        auto* wallet_model = new WalletQmlModel(std::move(wallet), &m_node);
        registerWalletModel(wallet_model);
        applyWalletDisplayName(wallet_model);
        m_wallets.push_back(wallet_model);
        subscribeWalletInfo(wallet_model);
    }
    for (const QString& wallet_name : loaded_wallet_names) {
        Q_EMIT walletLoadStateChanged(wallet_name,
                                      WalletListModel::LoadState::Open,
                                      QString{});
    }
    for (WalletQmlModel* wallet_model : m_wallets) {
        publishWalletInfo(wallet_model);
    }
    if (!m_wallets.empty()) {
        m_selected_wallet = m_wallets.front();
        Q_EMIT openWalletsChanged();
        setWalletLoaded(true);
        setNoWalletsFound(false);
        Q_EMIT selectedWalletChanged();
    }

    refreshExternalSignerStatus();
    m_initialized = true;
    Q_EMIT initializedChanged();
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

    // Wallet selection can arrive either as a wallet name from listWalletDir()
    // or as a concrete path under -walletdir. Resolve both into the wallet
    // reference expected by loadWallet() and migrateWallet().
    QString load_target_format = wallet_format;
    const QString load_target = load_target_format.isEmpty()
        ? resolveManagedWalletReference(path, &load_target_format)
        : QDir::cleanPath(path);
    if (load_target.isEmpty()) {
        setWalletLoadError(tr("The selected wallet is not available in the wallet directory."));
        return;
    }

    if (load_target_format == "bdb") {
        Q_EMIT walletMigrationRequired(load_target);
        return;
    }

    setWalletLoadInProgress(true);
    Q_EMIT walletLoadStateChanged(load_target, WalletListModel::LoadState::Loading, QString{});

    m_wallet_command_executor->submit(this, [node = &m_node, load_target] {
        WalletCommandResult out;
        std::vector<bilingual_str> warnings;
        auto wallet = node->walletLoader().loadWallet(load_target.toStdString(), warnings);
        out.warnings = JoinWarnings(warnings);
        if (!wallet) out.error = QString::fromStdString(util::ErrorString(wallet).translated);
        else out.wallet = std::move(*wallet);
        return out;
    }, [this, load_target](WalletCommandResult out) {
        setWalletLoadInProgress(false);
        setWalletLoadWarnings(out.warnings);
        if (!out.wallet) {
            const QString error = out.error.isEmpty() ? tr("Wallet could not be opened.") : out.error;
            setWalletLoadError(error);
            Q_EMIT walletLoadStateChanged(load_target, WalletListModel::LoadState::LoadError, error);
            return;
        }
        WalletQmlModel* wallet_model = addOrSelectWalletModel(std::move(out.wallet));
        Q_EMIT walletLoadSucceeded(wallet_model);
    }, [this, load_target](std::exception_ptr) {
        setWalletLoadInProgress(false);
        const QString error = tr("Wallet could not be opened.");
        setWalletLoadError(error);
        Q_EMIT walletLoadStateChanged(load_target, WalletListModel::LoadState::LoadError, error);
    });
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

    const QString wallet_reference = resolveManagedWalletReference(path);
    if (wallet_reference.isEmpty()) {
        QmlUtil::ClearSecureString(passphrase);
        setWalletMigrationError(tr("The selected wallet is not available in the wallet directory."));
        Q_EMIT walletMigrationFailed();
        return;
    }

    if (passphrase.empty() && m_node.walletLoader().isEncrypted(wallet_reference.toStdString())) {
        Q_EMIT walletMigrationPassphraseRequired(wallet_reference);
        return;
    }

    setWalletMigrationInProgress(true);

    m_wallet_command_executor->submit(this, [node = &m_node, wallet_reference, passphrase = std::move(passphrase)]() mutable {
        WalletCommandResult out;
        auto result = node->walletLoader().migrateWallet(wallet_reference.toStdString(), passphrase, /*load_wallet=*/true);
        QmlUtil::ClearSecureString(passphrase);
        if (!result) {
            out.error = QString::fromStdString(util::ErrorString(result).translated);
            if (out.error.isEmpty()) out.error = tr("Wallet update failed.");
        } else out.wallet = std::move(result->wallet);
        return out;
    }, [this](WalletCommandResult out) {
        setWalletMigrationInProgress(false);
        if (!out.error.isEmpty()) {
            setWalletMigrationError(out.error);
            Q_EMIT walletMigrationFailed();
            return;
        }
        handleLoadWallet(std::move(out.wallet));
        clearWalletMigrationStatus();
        Q_EMIT walletMigrationSucceeded();
    }, [this](std::exception_ptr) {
        setWalletMigrationInProgress(false);
        setWalletMigrationError(tr("Wallet update failed."));
        Q_EMIT walletMigrationFailed();
    });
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

QString WalletQmlController::describeImportedWalletKeyScheme(interfaces::Wallet& imported_wallet) const
{
    return WalletQmlModel::keySchemeDisplayText(WalletQmlModel::keySchemeForWallet(imported_wallet));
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

void WalletQmlController::setResumeImportFnForTesting(ResumeImportFn fn)
{
    m_resume_import_fn = std::move(fn);
}
