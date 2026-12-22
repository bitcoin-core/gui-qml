// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <QtTest/QtTest>

#include <chainparams.h>
#include <common/args.h>
#include <common/settings.h>
#include <interfaces/handler.h>
#include <interfaces/wallet.h>
#include <outputtype.h>
#include <qml/walletqmlcontroller.h>
#include <scheduler.h>
#include <test/mocks/mocknode.h>
#include <util/translation.h>
#include <wallet/context.h>
#include <wallet/db.h>
#include <wallet/imports.h>
#include <wallet/types.h>
#include <wallet/wallet.h>
#include <wallet/walletutil.h>
#include <util/fs.h>

#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QFileInfo>
#include <QByteArray>
#include <QPointer>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSettings>
#include <QTemporaryDir>
#include <atomic>
#include <mutex>
#include <stdexcept>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

#ifndef BITCOINQML_NO_TEST_MAIN
const TranslateFn G_TRANSLATION_FUN{nullptr};
#endif

namespace {

class DrainingWalletController : public WalletQmlController
{
public:
    explicit DrainingWalletController(interfaces::Node& node) : WalletQmlController(node)
    {
        connect(this, &WalletQmlController::walletsDrained, this, [this] { m_drained = true; });
    }
    ~DrainingWalletController()
    {
        disconnect(this, nullptr, nullptr, nullptr);
        QSignalSpy drained{this, &WalletQmlController::walletsDrained};
        beginShutdown();
        if (!m_drained && drained.empty()) QVERIFY(drained.wait(10000));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
private:
    bool m_drained{false};
};

constexpr auto NOT_INITIALIZED_ERROR{"Wallets are still loading. Try again in a moment."};

std::unique_ptr<interfaces::Handler> MakeNoopHandler()
{
    return interfaces::MakeCleanupHandler([] {});
}

class FakeExternalSigner : public interfaces::ExternalSigner
{
public:
    explicit FakeExternalSigner(std::string name) : m_name(std::move(name)) {}
    std::string getName() override { return m_name; }

private:
    std::string m_name;
};

std::vector<std::unique_ptr<interfaces::ExternalSigner>> MakeSigners(std::initializer_list<const char*> names)
{
    std::vector<std::unique_ptr<interfaces::ExternalSigner>> signers;
    signers.reserve(names.size());
    for (const char* name : names) {
        signers.emplace_back(std::make_unique<FakeExternalSigner>(name));
    }
    return signers;
}

class FakeWalletLoader : public interfaces::WalletLoader
{
public:
    int create_wallet_calls{0};
    int migrate_wallet_calls{0};
    int is_encrypted_calls{0};
    int handle_load_wallet_calls{0};
    int get_wallets_calls{0};
    int list_wallet_dir_calls{0};
    int load_wallet_calls{0};
    std::string wallet_dir;

    std::function<util::Result<std::unique_ptr<interfaces::Wallet>>(const std::string&, const SecureString&, uint64_t, std::vector<bilingual_str>&)>
        create_wallet_fn = [](const std::string&, const SecureString&, uint64_t, std::vector<bilingual_str>&) {
            return util::Error{Untranslated("Unexpected createWallet call")};
        };
    std::function<util::Result<std::unique_ptr<interfaces::Wallet>>(const std::string&, std::vector<bilingual_str>&)>
        load_wallet_fn = [](const std::string&, std::vector<bilingual_str>&) {
            return util::Error{Untranslated("Unexpected loadWallet call")};
        };
    std::function<util::Result<interfaces::WalletMigrationResult>(const std::string&, const SecureString&, bool)>
        migrate_wallet_fn = [](const std::string&, const SecureString&, bool) {
            return util::Error{Untranslated("Unexpected migrateWallet call")};
        };
    std::function<util::Result<std::unique_ptr<interfaces::Wallet>>()>
        restore_wallet_fn = [] { return util::Error{Untranslated("Unexpected restoreWallet call")}; };
    std::function<bool(const std::string&)> is_encrypted_fn = [](const std::string&) {
        return false;
    };
    std::function<std::vector<std::unique_ptr<interfaces::Wallet>>()> get_wallets_fn = [] {
        return std::vector<std::unique_ptr<interfaces::Wallet>>{};
    };
    std::vector<std::pair<std::string, std::string>> wallet_dir_entries;
    LoadWalletFn captured_load_wallet_fn;
    wallet::WalletContext* wallet_context{nullptr};

    void registerRpcs() override {}
    bool verify() override { return true; }
    bool load() override { return true; }
    void start(CScheduler&) override {}
    void stop() override {}
    void setMockTime(int64_t) override {}
    void schedulerMockForward(std::chrono::seconds) override {}
    util::Result<std::unique_ptr<interfaces::Wallet>> createWallet(
        const std::string& name,
        const SecureString& passphrase,
        uint64_t wallet_creation_flags,
        std::vector<bilingual_str>& warnings) override
    {
        ++create_wallet_calls;
        return create_wallet_fn(name, passphrase, wallet_creation_flags, warnings);
    }
    util::Result<std::unique_ptr<interfaces::Wallet>> loadWallet(const std::string& name, std::vector<bilingual_str>& warnings) override
    {
        ++load_wallet_calls;
        return load_wallet_fn(name, warnings);
    }
    std::string getWalletDir() override { return wallet_dir; }
    util::Result<std::unique_ptr<interfaces::Wallet>> restoreWallet(const fs::path&, const std::string&, std::vector<bilingual_str>&, bool) override
    {
        return restore_wallet_fn();
    }
    util::Result<interfaces::WalletMigrationResult> migrateWallet(const std::string& name, const SecureString& passphrase, bool load_wallet) override
    {
        ++migrate_wallet_calls;
        return migrate_wallet_fn(name, passphrase, load_wallet);
    }
    bool isEncrypted(const std::string& name) override
    {
        ++is_encrypted_calls;
        return is_encrypted_fn(name);
    }
    std::vector<std::pair<std::string, std::string>> listWalletDir() override
    {
        ++list_wallet_dir_calls;
        return wallet_dir_entries;
    }
    std::vector<std::unique_ptr<interfaces::Wallet>> getWallets() override
    {
        ++get_wallets_calls;
        return get_wallets_fn();
    }
    std::unique_ptr<interfaces::Handler> handleLoadWallet(LoadWalletFn fn) override
    {
        ++handle_load_wallet_calls;
        captured_load_wallet_fn = std::move(fn);
        return MakeNoopHandler();
    }
    wallet::WalletContext* context() override { return wallet_context; }
};

class FakeWallet : public interfaces::Wallet
{
public:
    struct State {
        std::atomic<int> remove_calls{0};
        std::atomic<CAmount> balance{0};
        std::mutex mutex;
        interfaces::Wallet::UnloadFn unload_fn;
        void setUnload(interfaces::Wallet::UnloadFn fn) { std::lock_guard lock(mutex); unload_fn = std::move(fn); }
        bool hasUnload() { std::lock_guard lock(mutex); return bool(unload_fn); }
        void notifyUnload() { interfaces::Wallet::UnloadFn fn; { std::lock_guard lock(mutex); fn = unload_fn; } if (fn) fn(); }
        std::atomic<bool> import_succeeds{false};
        std::vector<wallet::ImportDescriptorRequest> imported;
        std::function<void()> on_import;
        std::atomic<int> abort_calls{0};
    };

    explicit FakeWallet(std::string wallet_name, State* state)
        : m_wallet_name(std::move(wallet_name)), m_state(state) {}

    bool private_keys_disabled{false};
    bool external_signer{false};

    bool encryptWallet(const SecureString&) override { return true; }
    bool isCrypted() override { return false; }
    bool lock() override { return true; }
    util::Expected<void, wallet::WalletError> unlock(const SecureString&) override { return {}; }
    bool isLocked() override { return false; }
    util::Expected<void, wallet::WalletError> changeWalletPassphrase(const SecureString&, const SecureString&) override { return {}; }
    void abortRescan() override
    {
        if (m_state) ++m_state->abort_calls;
    }
    bool backupWallet(const std::string&) override { return true; }
    std::string getWalletName() override { return m_wallet_name; }
    util::Result<CTxDestination> getNewDestination(const OutputType, const std::string&) override
    {
        return CTxDestination{CNoDestination{}};
    }
    bool getPubKey(const CScript&, const CKeyID&, CPubKey&) override { return false; }
    util::Expected<CExtPubKey, wallet::WalletError> addHDKey(const std::optional<CExtKey>& key) override { return util::Unexpected{wallet::WalletError{wallet::WalletErrorCode::GenericError, Untranslated("not implemented")}}; }
    SigningResult signMessage(const std::string&, const PKHash&, std::string&) override
    {
        return SigningResult::PRIVATE_KEY_NOT_AVAILABLE;
    }
    bool isSpendable(const CTxDestination&) override { return false; }
    bool setAddressBook(const CTxDestination&, const std::string&, const std::optional<wallet::AddressPurpose>&) override { return true; }
    bool delAddressBook(const CTxDestination&) override { return true; }
    bool getAddress(const CTxDestination&, std::string*, wallet::AddressPurpose*) override { return false; }
    std::vector<interfaces::WalletAddress> getAddresses() override { return {}; }
    std::vector<std::string> getAddressReceiveRequests() override { return {}; }
    bool setAddressReceiveRequest(const CTxDestination&, const std::string&, const std::string&) override { return true; }
    util::Result<void> displayAddress(const CTxDestination&) override { return {}; }
    bool lockCoin(const COutPoint&, const bool) override { return true; }
    bool unlockCoin(const COutPoint&) override { return true; }
    bool isLockedCoin(const COutPoint&) override { return false; }
    void listLockedCoins(std::vector<COutPoint>& outputs) override { outputs.clear(); }
    util::Result<wallet::CreatedTransactionResult> createTransaction(const std::vector<wallet::CRecipient>&,
                                                    const wallet::CCoinControl&,
                                                    bool,
                                                    std::optional<unsigned int>) override
    {
        return util::Error{Untranslated("Unexpected createTransaction call")};
    }
    void commitTransaction(CTransactionRef, const std::vector<std::string>&) override {}
    bool transactionCanBeAbandoned(const Txid&) override { return false; }
    bool abandonTransaction(const Txid&) override { return false; }
    bool transactionCanBeBroadcast(const Txid&) override { return false; }
    util::Expected<void, wallet::WalletError> rebroadcastTransaction(const Txid&) override { return util::Unexpected{wallet::WalletError{wallet::WalletErrorCode::GenericError, Untranslated("not implemented")}}; }
    bool transactionCanBeBumped(const Txid&) override { return false; }
    bool createBumpTransaction(const Txid&, const wallet::CCoinControl&, std::vector<bilingual_str>&, CAmount&, CAmount&, CMutableTransaction&) override
    {
        return false;
    }
    bool signBumpTransaction(CMutableTransaction&) override { return false; }
    bool commitBumpTransaction(const Txid&, CMutableTransaction&&, std::vector<bilingual_str>&, Txid&) override { return false; }
    CTransactionRef getTx(const Txid&) override { return {}; }
    interfaces::WalletTx getWalletTx(const Txid&) override { return {}; }
    std::set<interfaces::WalletTx> getWalletTxs() override { return {}; }
    bool tryGetTxStatus(const Txid&, interfaces::WalletTxStatus&, int&, int64_t&) override { return false; }
    interfaces::WalletTx getWalletTxDetails(const Txid&, interfaces::WalletTxStatus&, std::vector<std::string>&, std::vector<std::string>&, bool&, int&) override { return {}; }
    std::optional<common::PSBTError> fillPSBT(const common::PSBTFillOptions&, size_t*, PartiallySignedTransaction&, bool&) override
    {
        return std::nullopt;
    }
    std::vector<wallet::ImportResult> importDescriptors(std::vector<wallet::ImportDescriptorRequest>& requests) override
    {
        if (!m_state || !m_state->import_succeeds) return {wallet::ImportResult{wallet::WalletErrorCode::GenericError, "not implemented", /*warnings=*/{}, /*general_error=*/true}};
        if (m_state->on_import) m_state->on_import();
        std::lock_guard lock(m_state->mutex);
        m_state->imported = requests;
        return std::vector<wallet::ImportResult>(requests.size());
    }
    interfaces::WalletBalances getBalances() override { return {}; }
    bool tryGetBalances(interfaces::WalletBalances&, uint256&) override { return false; }
    CAmount getBalance() override { return m_state ? m_state->balance.load() : 0; }
    CAmount getAvailableBalance(const wallet::CCoinControl&) override { return 0; }
    bool txinIsMine(const CTxIn&) override { return false; }
    bool txoutIsMine(const CTxOut&) override { return false; }
    CAmount getDebit(const CTxIn&) override { return 0; }
    CAmount getCredit(const CTxOut&) override { return 0; }
    CoinsList listCoins() override { return {}; }
    std::vector<interfaces::WalletTxOut> getCoins(const std::vector<COutPoint>&) override { return {}; }
    CAmount getRequiredFee(unsigned int) override { return 0; }
    CAmount getMinimumFee(unsigned int, const wallet::CCoinControl&, std::optional<int>*, FeeReason*) override { return 0; }
    unsigned int getConfirmTarget() override { return 6; }
    bool hdEnabled() override { return true; }
    bool canGetAddresses() override { return true; }
    bool privateKeysDisabled() override { return private_keys_disabled; }
    bool taprootEnabled() override { return true; }
    bool hasExternalSigner() override { return external_signer; }
    OutputType getDefaultAddressType() override { return OutputType::BECH32; }
    CAmount getMaxTxFee() override { return COIN; }
    void remove() override
    {
        if (m_state) {
            ++m_state->remove_calls;
        }
    }
    std::unique_ptr<interfaces::Handler> handleUnload(UnloadFn fn) override
    {
        if (m_state) {
            m_state->setUnload(std::move(fn));
            return interfaces::MakeCleanupHandler([state = m_state] {
                state->setUnload({});
            });
        }
        return MakeNoopHandler();
    }
    std::unique_ptr<interfaces::Handler> handleShowProgress(ShowProgressFn) override { return MakeNoopHandler(); }
    std::unique_ptr<interfaces::Handler> handleStatusChanged(StatusChangedFn) override { return MakeNoopHandler(); }
    std::unique_ptr<interfaces::Handler> handleAddressBookChanged(AddressBookChangedFn) override { return MakeNoopHandler(); }
    std::unique_ptr<interfaces::Handler> handleTransactionChanged(TransactionChangedFn) override { return MakeNoopHandler(); }
    std::unique_ptr<interfaces::Handler> handleCanGetAddressesChanged(CanGetAddressesChangedFn) override { return MakeNoopHandler(); }
    util::Result<std::string> exportWatchOnlyWallet(const fs::path&) override { return util::Error{Untranslated("not implemented")}; }

private:
    std::string m_wallet_name;
    State* m_state;
};

// Backed by a wallet with a database on disk, loaded in a wallet context.
class ContextWallet : public FakeWallet
{
public:
    ContextWallet(wallet::WalletContext& context, std::shared_ptr<wallet::CWallet> wallet, State* state)
        : FakeWallet(wallet->GetName(), state), m_context(context), m_wallet(std::move(wallet)) {}
    // RemoveWallet without a chain.
    void remove() override
    {
        FakeWallet::remove();
        LOCK(m_context.wallets_mutex);
        std::erase(m_context.wallets, m_wallet);
    }

private:
    wallet::WalletContext& m_context;
    std::shared_ptr<wallet::CWallet> m_wallet;
};

void ConfigureExpectedControllerInitialization(MockNode& node, FakeWalletLoader& loader)
{
    node.wallet_loader_fn = [&loader]() -> interfaces::WalletLoader& { return loader; };
    node.get_persistent_setting_fn = [](const std::string&) { return common::SettingsValue{}; };
    node.force_setting_fn = [](const std::string&, const common::SettingsValue&) {};
    node.list_external_signers_fn = [] { return std::vector<std::unique_ptr<interfaces::ExternalSigner>>{}; };
    node.shutdown_requested_fn = [] { return false; };
    node.ExpectAtLeast(node.calls.walletLoader, 2);
    node.ExpectAtLeast(node.calls.getPersistentSetting, 1);
    node.get_dust_relay_fee_fn = [] { return CFeeRate{3000}; };
    node.ExpectExactly(node.calls.forceSetting, 1);
    node.ExpectExactly(node.calls.listExternalSigners, 1);
}

// Where the controller keeps an interrupted import, by the wallet's canonical path.
QString PendingImportKey(const QString& wallet_name, const std::string& wallet_dir = {})
{
    std::error_code error;
    const fs::path path{fs::weakly_canonical(fs::PathFromString(wallet_dir) / fs::PathFromString(wallet_name.toStdString()), error)};
    return QStringLiteral("pendingViewOnlyImports/%1").arg(QString::fromLatin1(QByteArray::fromStdString(fs::PathToString(path)).toHex()));
}

QVariant PendingImportTime(const QString& wallet_name, const std::string& wallet_dir = {})
{
    return QSettings{}.value(PendingImportKey(wallet_name, wallet_dir) + "/start");
}

bool PendingImportInstalled(const QString& wallet_name)
{
    return QSettings{}.value(PendingImportKey(wallet_name) + "/installed").toBool();
}

auto SeedPendingImport(const QString& wallet_name, int64_t start, bool installed = true, const std::string& wallet_dir = {})
{
    QSettings settings;
    settings.setValue(PendingImportKey(wallet_name, wallet_dir) + "/start", qlonglong(start));
    settings.setValue(PendingImportKey(wallet_name, wallet_dir) + "/installed", installed);
    return qScopeGuard([key = PendingImportKey(wallet_name, wallet_dir)] { QSettings{}.remove(key); });
}

std::vector<std::unique_ptr<interfaces::Wallet>> OneWallet(const std::string& name, FakeWallet::State& state)
{
    std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
    wallets.emplace_back(std::make_unique<FakeWallet>(name, &state));
    return wallets;
}

QString HistoryRecovery(WalletQmlController& controller)
{
    const QList<QObject*> wallets{controller.openWallets()};
    return wallets.isEmpty() ? QString{} : wallets.front()->property("historyRecovery").toString();
}

const QString VALID_XPUB{
    "xpub661MyMwAqRbcFtXgS5sYJABqqG9YLmC4Q1Rdap9gSE8NqtwybGhePY2gZ29ESFjqJoCu1Rupje8YtGqsefD265TMg7usUDFdp6W1EGMcet8"};
} // namespace

class WalletQmlControllerTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void shutdownDrainsWalletQueueAndPlaceholder();
    void shutdownRetiresQueuedLoadNotificationOffGui();
    void shutdownReleasesNotificationsBeforeMigrationRollback();
    void shutdownWaitsForNotificationRetirement();
    void walletCommandCompletionDuringShutdown_data();
    void walletCommandCompletionDuringShutdown();
    void describeViewOnlyImportReportsInput();
    void createWatchOnlyInvalidXpubSetsError();
    void createWatchOnlyNeedsBirthTimeForUndatedInput();
    void createWatchOnlyImportsFromBirthTime();
    void createWatchOnlyCleansUpWhenDescriptorImportFails();
    void createWatchOnlyKeepsWalletWhenShutdownInterruptsImport();
    void createWatchOnlyDeletesTheFilesOfAFailedImport();
    void createWatchOnlyStopsWhenItCantSaveTheMarker();
    void createWatchOnlyCleansUpWhenImportThrows();
    void createWatchOnlyReportsFilesItCouldntDelete();
    void createdWalletDropsAStaleImportMarker();
    void restoredWalletDropsAStaleImportMarker();
    void reopenedWalletRecoversWhileItsCancelledJobWaits();
    void interruptedImportResumesWhenTheWalletLoads();
    void cancelledImportDiscardsItsWallet();
    void cancelAfterTheLastCheckStillDiscards();
    void interruptedImportStaysPendingWhenItsWalletCloses();
    void interruptedImportContinuesFromWhereItStopped();
    void interruptedImportFailureCanBeRetried();
    void interruptedInstallIsReportedNotRescanned();
    void interruptedImportBelongsToItsWalletDirectory();
    void externalSignerCreationRequiresConfiguredPath();
    void externalSignerCreationRequiresExactlyOneSigner();
    void externalSignerSuggestionUsesSignerName();
    void initializedControllerSignalsMigrationForLegacyWallet();
    void createWalletBeforeInitializationReturnsFalseAndSetsError();
    void importWalletBeforeInitializationSetsLoadError();
    void migrateWalletBeforeInitializationSetsMigrationError();
    void selectWalletBeforeInitializationSetsLoadError();
    void initializedControllerPropagatesCreateErrors();
    void initializedControllerForwardsMigrationPassphrase();
    void initializedControllerForwardsUtf8CreatePassphrase();
    void initializedControllerEmitsWalletCreateSucceeded();
    void initializedControllerDoesNotCompleteCreateForUnrelatedLoadNotification();
    void initializedControllerDoesNotCompleteLoadForUnrelatedLoadNotification();
    void initializedControllerReportsCreateWarnings();
    void initializedControllerIgnoresDuplicateCreateWhileInProgress();
    void watchOnlyCreateBeforeInitializationSetsLoadError();
    void watchOnlyCreateWhileWalletLoadInProgressIsIgnored();
    void watchOnlyCreateFailureAfterCreateDoesNotPublishWallet();
    void initializedControllerRequestsPassphraseBeforeEncryptedMigration();
    void initializedControllerMigratesUnencryptedWalletWithoutPassphrase();
    void initializedControllerClosesSelectedWalletAndSelectsRemainingLoadedWallet();
    void initializedControllerClosesNonSelectedWalletWithoutChangingSelection();
    void reopeningRetiringWalletReportsLoadErrorAndSucceedsAfterDrain();
    void initializedControllerEmitsWalletLoadStateChanged();
    void initializedControllerHandlesExternalWalletUnload();
    void initializedControllerUnloadWalletsClearsSelectionAndOpenWallets();
    void initializedControllerEmitsLoadingThenLoadErrorOnFailedLoad();
    void publishOpenWalletsInfoEmitsWalletInfoChangedForEachOpenWallet();
    void walletNameAvailabilityErrorRejectsEmptyAndWhitespace();
    void walletNameAvailabilityErrorRejectsExistingNameWithSurroundingWhitespace();
    void walletNameAvailabilityErrorReturnsEmptyForAvailableName();
    void openWalletLocationOpensWalletDirectory();
    void openWalletLocationReportsOpenFailure();
    void openWalletLocationReportsMissingWalletPath();
    void openWalletLocationReportsMissingWallet();
};

void WalletQmlControllerTests::initTestCase()
{
    SelectParams(ChainType::MAIN);
}

void WalletQmlControllerTests::shutdownDrainsWalletQueueAndPlaceholder()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);
    DrainingWalletController controller(node);
    controller.initialize();
    QSemaphore entered, release;
    const auto empty_executor = controller.selectedWallet()->backendExecutor();
    const auto gui_thread = QThread::currentThread();
    std::atomic_bool off_gui{false};
    empty_executor->submit(&controller, [&] {
        off_gui = QThread::currentThread() != gui_thread;
        entered.release();
        release.acquire();
    }, [] {});
    struct Release { QSemaphore& semaphore; ~Release() { semaphore.release(); } } release_on_exit{release};
    QTRY_VERIFY(entered.available() > 0);
    QSignalSpy drained{&controller, &WalletQmlController::walletsDrained};
    controller.beginShutdown();
    bool heartbeat{false};
    QTimer::singleShot(0, &controller, [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat);
    QVERIFY(off_gui.load());
    QVERIFY(drained.empty());
    release.release();
    QTRY_COMPARE(drained.size(), 1);
    QVERIFY(empty_executor->isDrained());
}

void WalletQmlControllerTests::shutdownRetiresQueuedLoadNotificationOffGui()
{
    FakeWallet::State state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);
    DrainingWalletController controller(node);
    controller.initialize();
    struct Probe { std::atomic_bool destroyed{false}, off_gui{false}; };
    const auto probe = std::make_shared<Probe>();
    struct RetiringWallet : FakeWallet {
        std::shared_ptr<Probe> probe;
        QThread* gui;
        RetiringWallet(State* state, std::shared_ptr<Probe> result)
            : FakeWallet("late-wallet", state), probe(std::move(result)), gui(QThread::currentThread()) {}
        ~RetiringWallet() override { probe->off_gui = QThread::currentThread() != gui; probe->destroyed = true; }
    };
    QVERIFY(loader.captured_load_wallet_fn);
    loader.captured_load_wallet_fn(std::make_unique<RetiringWallet>(&state, probe));
    QSignalSpy drained{&controller, &WalletQmlController::walletsDrained};
    controller.beginShutdown();
    QTRY_COMPARE(drained.size(), 1);
    QVERIFY(probe->destroyed.load());
    QVERIFY(probe->off_gui.load());
    QVERIFY(!controller.isWalletOpen("late-wallet"));
}

void WalletQmlControllerTests::shutdownReleasesNotificationsBeforeMigrationRollback()
{
    FakeWallet::State state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);
    loader.wallet_dir_entries = {{"legacy_wallet", "bdb"}};
    DrainingWalletController controller(node);
    controller.initialize();
    struct MigrationRollbackProbe {
        QSemaphore notification_queued, rollback_can_finish;
        std::atomic_bool destroyed{false}, off_gui{false}, rollback_finished{false};
    };
    const auto probe = std::make_shared<MigrationRollbackProbe>();
    const auto gui_thread = QThread::currentThread();
    struct RollbackBlockingWallet : FakeWallet {
        std::shared_ptr<MigrationRollbackProbe> probe;
        QThread* gui_thread;
        RollbackBlockingWallet(State* state, std::shared_ptr<MigrationRollbackProbe> probe, QThread* gui_thread)
            : FakeWallet("legacy_wallet_watchonly", state), probe(std::move(probe)), gui_thread(gui_thread) {}
        ~RollbackBlockingWallet() override {
            probe->off_gui = QThread::currentThread() != gui_thread;
            probe->destroyed = true;
            probe->rollback_can_finish.release();
        }
    };
    loader.migrate_wallet_fn = [&, probe, gui_thread](const std::string&, const SecureString&, bool) -> util::Result<interfaces::WalletMigrationResult> {
        loader.captured_load_wallet_fn(std::make_unique<RollbackBlockingWallet>(&state, probe, gui_thread));
        probe->notification_queued.release();
        probe->rollback_can_finish.acquire();
        probe->rollback_finished = true;
        return util::Error{Untranslated("Later migrated wallet failed to load")};
    };
    const auto release_on_failure = qScopeGuard([probe] { probe->rollback_can_finish.release(); });
    controller.migrateWallet("legacy_wallet", "");
    const bool notification_queued_without_gui_dispatch{probe->notification_queued.tryAcquire(1, 5000)};
    QVERIFY(notification_queued_without_gui_dispatch);
    QSignalSpy drained{&controller, &WalletQmlController::walletsDrained};
    controller.beginShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(drained.size(), 1, 5000);
    QVERIFY(probe->destroyed.load());
    QVERIFY(probe->off_gui.load());
    QVERIFY(probe->rollback_finished.load());
    QVERIFY(!controller.isWalletOpen("legacy_wallet_watchonly"));
}

void WalletQmlControllerTests::shutdownWaitsForNotificationRetirement()
{
    FakeWallet::State state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);
    DrainingWalletController controller(node);
    controller.initialize();
    struct Probe { QSemaphore entered, release; std::atomic_bool destroyed{false}; };
    const auto probe = std::make_shared<Probe>();
    struct NotificationWallet : FakeWallet {
        std::shared_ptr<Probe> probe;
        NotificationWallet(State* state, std::shared_ptr<Probe> probe)
            : FakeWallet("late-wallet", state), probe(std::move(probe)) {}
        ~NotificationWallet() override {
            probe->entered.release();
            probe->release.acquire();
            probe->destroyed = true;
        }
    };
    const auto release_on_failure = qScopeGuard([probe] { probe->release.release(); });
    loader.captured_load_wallet_fn(std::make_unique<NotificationWallet>(&state, probe));
    QSignalSpy drained{&controller, &WalletQmlController::walletsDrained};
    controller.beginShutdown();
    QTRY_VERIFY(probe->entered.available() > 0);
    bool heartbeat{false};
    QTimer::singleShot(50, &controller, [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat);
    QVERIFY(drained.empty());
    QVERIFY(!probe->destroyed.load());
    probe->release.release();
    QTRY_COMPARE_WITH_TIMEOUT(drained.size(), 1, 5000);
    QVERIFY(probe->destroyed.load());
}

void WalletQmlControllerTests::walletCommandCompletionDuringShutdown_data()
{
    QTest::addColumn<QString>("operation");
    QTest::addColumn<bool>("throws");
    for (const auto* operation : {"create", "load", "import", "migrate"}) {
        for (bool throws : {false, true}) {
            const QByteArray tag = QByteArray{operation} + (throws ? "-exception" : "-success");
            QTest::newRow(tag.constData()) << QString::fromLatin1(operation) << throws;
        }
    }
}

void WalletQmlControllerTests::walletCommandCompletionDuringShutdown()
{
    QFETCH(QString, operation);
    QFETCH(bool, throws);
    FakeWallet::State state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);
    if (operation == "migrate") loader.wallet_dir_entries = {{"late-wallet", "bdb"}};
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QFile backup(directory.filePath("late-wallet.bak"));
    QVERIFY(backup.open(QIODevice::WriteOnly));
    backup.close();
    struct Probe {
        QSemaphore entered, release;
        std::atomic_bool destroyed{false}, off_gui{false};
    };
    auto probe = std::make_shared<Probe>();
    struct ResultWallet : FakeWallet {
        std::shared_ptr<Probe> probe;
        QThread* gui;
        ResultWallet(State* state, std::shared_ptr<Probe> probe, QThread* gui)
            : FakeWallet("late-wallet", state), probe(std::move(probe)), gui(gui) {}
        ~ResultWallet() override {
            probe->off_gui = QThread::currentThread() != gui;
            probe->destroyed = true;
        }
    };
    const auto gui_thread = QThread::currentThread();
    const auto complete = [&]() -> std::unique_ptr<interfaces::Wallet> {
        probe->entered.release();
        probe->release.acquire();
        if (throws) throw std::runtime_error{"wallet command failed"};
        return std::make_unique<ResultWallet>(&state, probe, gui_thread);
    };
    loader.create_wallet_fn = [&](const auto&, const auto&, uint64_t, auto&) { return complete(); };
    loader.load_wallet_fn = [&](const auto&, auto&) { return complete(); };
    loader.restore_wallet_fn = [&] { return complete(); };
    loader.migrate_wallet_fn = [&](const auto&, const auto&, bool) {
        interfaces::WalletMigrationResult result;
        result.wallet = complete();
        return result;
    };
    DrainingWalletController controller(node);
    controller.initialize();
    const auto release_on_failure = qScopeGuard([probe] { probe->release.release(); });
    QSignalSpy created{&controller, &WalletQmlController::walletCreateSucceeded};
    QSignalSpy loaded{&controller, &WalletQmlController::walletLoadSucceeded};
    QSignalSpy imported{&controller, &WalletQmlController::walletImportSucceeded};
    QSignalSpy migrated{&controller, &WalletQmlController::walletMigrationSucceeded};
    QSignalSpy migration_failed{&controller, &WalletQmlController::walletMigrationFailed};
    if (operation == "create") controller.createSingleSigWallet("late-wallet", "");
    else if (operation == "load") controller.setSelectedWallet("late-wallet", "sqlite");
    else if (operation == "import") controller.importWallet(backup.fileName());
    else controller.migrateWallet("late-wallet", "");
    QTRY_VERIFY_WITH_TIMEOUT(probe->entered.available() > 0, 5000);
    QSignalSpy drained{&controller, &WalletQmlController::walletsDrained};
    controller.beginShutdown();
    controller.beginShutdown();
    bool heartbeat{false};
    QTimer::singleShot(0, &controller, [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat);
    QVERIFY(drained.empty());
    probe->release.release();
    QTRY_COMPARE_WITH_TIMEOUT(drained.size(), 1, 5000);
    QCOMPARE(probe->destroyed.load(), !throws);
    QCOMPARE(probe->off_gui.load(), !throws);
    QVERIFY(!controller.isWalletOpen("late-wallet"));
    QCOMPARE(created.size() + loaded.size() + imported.size() + migrated.size() + migration_failed.size(), 0);
    QVERIFY(controller.walletCreateError().isEmpty());
    QVERIFY(controller.walletLoadError().isEmpty());
    QVERIFY(controller.walletMigrationError().isEmpty());
}

void WalletQmlControllerTests::describeViewOnlyImportReportsInput()
{
    MockNode node;
    DrainingWalletController controller(node);

    const QVariantMap key{controller.describeViewOnlyImport("  " + VALID_XPUB + "  ")};
    QCOMPARE(key.value("status").toString(), QString{"valid"});
    QCOMPARE(key.value("kind").toString(), QString{"extendedKey"});
    QVERIFY(key.value("needsBirthDate").toBool());
    QVERIFY(key.value("needsAddressType").toBool());
    QCOMPARE(controller.describeViewOnlyImport("").value("status").toString(), QString{"empty"});
    QCOMPARE(controller.describeViewOnlyImport("not-an-xpub").value("status").toString(), QString{"invalid"});
}

void WalletQmlControllerTests::createWatchOnlyInvalidXpubSetsError()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QSignalSpy error_spy(&controller, &WalletQmlController::walletLoadErrorChanged);
    controller.createWatchOnlyWallet("test_wallet", "garbage", 0);

    QCOMPARE(controller.walletLoadError(), QString{"Enter descriptors, or an extended public key (xpub)."});
    QVERIFY(!controller.isWalletLoaded());
    QCOMPARE(error_spy.count(), 1);
}

void WalletQmlControllerTests::createWatchOnlyNeedsBirthTimeForUndatedInput()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    controller.createWatchOnlyWallet("watch_wallet", VALID_XPUB);
    QCOMPARE(controller.walletLoadError(), QString{"Choose the address type of this key."});

    controller.createWatchOnlyWallet("watch_wallet", VALID_XPUB, -1, "bech32");
    QCOMPARE(controller.walletLoadError(), QString{"Choose when this wallet was created."});
    QCOMPARE(loader.create_wallet_calls, 0);
    QVERIFY(!controller.walletLoadInProgress());
}

void WalletQmlControllerTests::createWatchOnlyImportsFromBirthTime()
{
    FakeWallet::State wallet_state;
    wallet_state.import_succeeds = true;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    uint64_t create_flags{0};
    loader.create_wallet_fn = [&](const std::string& name,
                                  const SecureString&,
                                  uint64_t flags,
                                  std::vector<bilingual_str>&) {
        create_flags = flags;
        return util::Result<std::unique_ptr<interfaces::Wallet>>{
            std::make_unique<FakeWallet>(name, &wallet_state)};
    };

    QVariant pending_during_import;
    bool installed_during_import{true};
    wallet_state.on_import = [&] {
        pending_during_import = PendingImportTime("watch_wallet");
        installed_during_import = PendingImportInstalled("watch_wallet");
    };

    QSignalSpy create_spy(&controller, &WalletQmlController::walletCreateSucceeded);
    controller.createWatchOnlyWallet("watch_wallet", VALID_XPUB, 1'700'000'000, "bech32");

    QTRY_COMPARE_WITH_TIMEOUT(create_spy.count(), 1, 5000);
    QCOMPARE(pending_during_import.toLongLong(), 1'700'000'000);
    // No rescan has started.
    QVERIFY(!installed_during_import);
    QVERIFY(!PendingImportTime("watch_wallet").isValid());
    QVERIFY(create_flags & wallet::WALLET_FLAG_DISABLE_PRIVATE_KEYS);
    std::lock_guard lock(wallet_state.mutex);
    QCOMPARE(wallet_state.imported.size(), size_t{1});
    const wallet::ImportDescriptorRequest& request{wallet_state.imported.front()};
    QVERIFY(QString::fromStdString(request.descriptor).startsWith("wpkh(" + VALID_XPUB + "/<0;1>/*)#"));
    QCOMPARE(request.timestamp, std::optional<int64_t>{1'700'000'000});
    QVERIFY(request.active);
    QVERIFY(!request.internal.has_value());
}

void WalletQmlControllerTests::createWatchOnlyCleansUpWhenDescriptorImportFails()
{
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();
    QVERIFY(loader.captured_load_wallet_fn);

    loader.create_wallet_fn = [&](const std::string& name,
                                  const SecureString&,
                                  uint64_t,
                                  std::vector<bilingual_str>&) {
        // Mimic the real WalletLoader: NotifyWalletLoaded fires synchronously
        // with the new wallet before createWallet returns. The controller's
        // defer-adoption intercept should stash this wallet instead of
        // publishing a model for it.
        loader.captured_load_wallet_fn(std::make_unique<FakeWallet>(name, &wallet_state));
        return util::Result<std::unique_ptr<interfaces::Wallet>>{
            std::make_unique<FakeWallet>(name, &wallet_state)};
    };

    QSignalSpy create_spy(&controller, &WalletQmlController::walletCreateSucceeded);
    QSignalSpy error_spy(&controller, &WalletQmlController::walletLoadErrorChanged);

    // FakeWallet's import fails by default, so the controller must reject the
    // half-created wallet, call remove() on it, and surface a load error
    // without registering a model.
    controller.createWatchOnlyWallet("watch_wallet", VALID_XPUB, 0, "bech32");

    QTRY_COMPARE_WITH_TIMEOUT(error_spy.count(), 1, 5000);
    QVERIFY(!controller.walletLoadError().isEmpty());
    QCOMPARE(wallet_state.remove_calls.load(), 1);
    QCOMPARE(create_spy.count(), 0);
    QVERIFY(!controller.isWalletLoaded());
    QVERIFY(!controller.walletLoadInProgress());
}

void WalletQmlControllerTests::createWatchOnlyKeepsWalletWhenShutdownInterruptsImport()
{
    FakeWallet::State wallet_state;
    wallet_state.import_succeeds = true;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    std::atomic_bool shutdown{false};
    node.shutdown_requested_fn = [&] { return shutdown.load(); };
    loader.create_wallet_fn = [&](const std::string& name,
                                  const SecureString&,
                                  uint64_t,
                                  std::vector<bilingual_str>&) {
        return util::Result<std::unique_ptr<interfaces::Wallet>>{
            std::make_unique<FakeWallet>(name, &wallet_state)};
    };
    // The rescan returns without an error when shutdown interrupts it.
    wallet_state.on_import = [&] { shutdown = true; };

    QSignalSpy create_spy(&controller, &WalletQmlController::walletCreateSucceeded);
    QSignalSpy error_spy(&controller, &WalletQmlController::walletLoadErrorChanged);
    controller.createWatchOnlyWallet("watch_wallet", VALID_XPUB, 0, "bech32");

    QTRY_COMPARE_WITH_TIMEOUT(error_spy.count(), 1, 5000);
    const auto cleanup{qScopeGuard([] { QSettings{}.remove(PendingImportKey("watch_wallet")); })};
    // Recovery finishes it on the next start.
    QVERIFY(controller.walletLoadError().contains("next time"));
    QCOMPARE(wallet_state.remove_calls.load(), 0);
    QCOMPARE(PendingImportTime("watch_wallet").toLongLong(), 0);
    QVERIFY(PendingImportInstalled("watch_wallet"));
    QCOMPARE(create_spy.count(), 0);
    QVERIFY(!controller.isWalletLoaded());
}

void WalletQmlControllerTests::createWatchOnlyDeletesTheFilesOfAFailedImport()
{
    QTemporaryDir wallet_dir;
    QVERIFY(wallet_dir.isValid());
    ArgsManager args;
    wallet::WalletContext context;
    context.args = &args;
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.wallet_context = &context;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    const QString path{wallet_dir.filePath("watch_wallet")};
    loader.create_wallet_fn = [&](const std::string& name,
                                  const SecureString&,
                                  uint64_t flags,
                                  std::vector<bilingual_str>& warnings) -> util::Result<std::unique_ptr<interfaces::Wallet>> {
        wallet::DatabaseOptions options;
        options.require_create = true;
        wallet::DatabaseStatus status;
        bilingual_str error;
        auto database{wallet::MakeDatabase(fs::PathFromString(path.toStdString()), options, status, error)};
        if (!database) return util::Error{error};
        auto created{wallet::CWallet::CreateNew(context, name, std::move(database), flags, /*born_encrypted=*/false, error, warnings)};
        if (!created) return util::Error{error};
        wallet::AddWallet(context, created);
        return std::unique_ptr<interfaces::Wallet>{std::make_unique<ContextWallet>(context, created, &wallet_state)};
    };

    QSignalSpy create_spy(&controller, &WalletQmlController::walletCreateSucceeded);
    QSignalSpy error_spy(&controller, &WalletQmlController::walletLoadErrorChanged);
    controller.createWatchOnlyWallet("watch_wallet", VALID_XPUB, 0, "bech32");
    QTRY_COMPARE_WITH_TIMEOUT(error_spy.count(), 1, 5000);
    QVERIFY(!controller.walletLoadError().isEmpty());
    QCOMPARE(wallet_state.remove_calls.load(), 1);
    QVERIFY(!QFileInfo::exists(path));
    QVERIFY(wallet::GetWallets(context).empty());
    QVERIFY(!PendingImportTime("watch_wallet").isValid());

    // The name and its directory are free again.
    wallet_state.import_succeeds = true;
    controller.createWatchOnlyWallet("watch_wallet", VALID_XPUB, 0, "bech32");
    QTRY_COMPARE_WITH_TIMEOUT(create_spy.count(), 1, 5000);
    QVERIFY(QFileInfo::exists(path));
}

void WalletQmlControllerTests::createWatchOnlyStopsWhenItCantSaveTheMarker()
{
    QTemporaryDir settings_dir;
    QVERIFY(settings_dir.isValid());
    QVERIFY(QFile::setPermissions(settings_dir.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner));
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, settings_dir.path());
    const auto restore{qScopeGuard([&] {
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope,
                           QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation));
        QFile::setPermissions(settings_dir.path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    })};
    {
        QSettings probe;
        probe.setValue("probe", 1);
        probe.sync();
        if (probe.status() == QSettings::NoError) QSKIP("The read-only settings directory is still writable.");
    }

    FakeWallet::State wallet_state;
    wallet_state.import_succeeds = true;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();
    loader.create_wallet_fn = [&](const std::string& name, const SecureString&, uint64_t, std::vector<bilingual_str>&) {
        return util::Result<std::unique_ptr<interfaces::Wallet>>{std::make_unique<FakeWallet>(name, &wallet_state)};
    };
    std::atomic_bool imported{false};
    wallet_state.on_import = [&] { imported = true; };

    QSignalSpy error_spy(&controller, &WalletQmlController::walletLoadErrorChanged);
    controller.createWatchOnlyWallet("watch_wallet", VALID_XPUB, 0, "bech32");
    QTRY_COMPARE_WITH_TIMEOUT(error_spy.count(), 1, 5000);
    QVERIFY(controller.walletLoadError().contains("couldn't save its settings"));
    QVERIFY(!imported);
    QCOMPARE(wallet_state.remove_calls.load(), 1);
}

void WalletQmlControllerTests::createWatchOnlyCleansUpWhenImportThrows()
{
    FakeWallet::State wallet_state;
    wallet_state.import_succeeds = true;
    // Like a failed cache write while the descriptors are set up.
    wallet_state.on_import = [] { throw std::runtime_error{"Could not top up scriptPubKeys"}; };
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();
    loader.create_wallet_fn = [&](const std::string& name, const SecureString&, uint64_t, std::vector<bilingual_str>&) {
        return util::Result<std::unique_ptr<interfaces::Wallet>>{std::make_unique<FakeWallet>(name, &wallet_state)};
    };

    QSignalSpy create_spy(&controller, &WalletQmlController::walletCreateSucceeded);
    QSignalSpy error_spy(&controller, &WalletQmlController::walletLoadErrorChanged);
    controller.createWatchOnlyWallet("watch_wallet", VALID_XPUB, 0, "bech32");
    QTRY_COMPARE_WITH_TIMEOUT(error_spy.count(), 1, 5000);
    QCOMPARE(controller.walletLoadError(), QStringLiteral("Wallet creation failed."));
    QCOMPARE(wallet_state.remove_calls.load(), 1);
    QCOMPARE(create_spy.count(), 0);
    QVERIFY(!controller.walletLoadInProgress());
    QVERIFY(!PendingImportTime("watch_wallet").isValid());
}

void WalletQmlControllerTests::createWatchOnlyReportsFilesItCouldntDelete()
{
#ifdef Q_OS_UNIX
    if (geteuid() == 0) QSKIP("Root can delete files from a read-only directory.");
#else
    QSKIP("The fixture needs POSIX directory permissions to keep files from being deleted.");
#endif
    QTemporaryDir wallet_dir;
    QVERIFY(wallet_dir.isValid());
    ArgsManager args;
    wallet::WalletContext context;
    context.args = &args;
    FakeWallet::State wallet_state;
    wallet_state.import_succeeds = true;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.wallet_context = &context;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    const QString path{wallet_dir.filePath("watch_wallet")};
    const auto restore{qScopeGuard([&] {
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        QSettings{}.remove(PendingImportKey("watch_wallet"));
    })};
    loader.create_wallet_fn = [&](const std::string& name,
                                  const SecureString&,
                                  uint64_t flags,
                                  std::vector<bilingual_str>& warnings) -> util::Result<std::unique_ptr<interfaces::Wallet>> {
        wallet::DatabaseOptions options;
        options.require_create = true;
        wallet::DatabaseStatus status;
        bilingual_str error;
        auto database{wallet::MakeDatabase(fs::PathFromString(path.toStdString()), options, status, error)};
        if (!database) return util::Error{error};
        auto created{wallet::CWallet::CreateNew(context, name, std::move(database), flags, /*born_encrypted=*/false, error, warnings)};
        if (!created) return util::Error{error};
        wallet::AddWallet(context, created);
        return std::unique_ptr<interfaces::Wallet>{std::make_unique<ContextWallet>(context, created, &wallet_state)};
    };
    wallet_state.on_import = [&] {
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        throw std::runtime_error{"Could not top up scriptPubKeys"};
    };

    QSignalSpy error_spy(&controller, &WalletQmlController::walletLoadErrorChanged);
    controller.createWatchOnlyWallet("watch_wallet", VALID_XPUB, 0, "bech32");
    QTRY_COMPARE_WITH_TIMEOUT(error_spy.count(), 1, 5000);
    QVERIFY2(controller.walletLoadError().contains("couldn't be deleted"), qPrintable(controller.walletLoadError()));
    QVERIFY(controller.walletLoadError().contains(path));
    QCOMPARE(wallet_state.remove_calls.load(), 1);
    QVERIFY(QFileInfo::exists(path + "/wallet.dat"));
    // It loads with a warning, rather than as a finished import.
    QVERIFY(PendingImportTime("watch_wallet").isValid());
    QVERIFY(!PendingImportInstalled("watch_wallet"));
}

void WalletQmlControllerTests::createdWalletDropsAStaleImportMarker()
{
    // Left by a wallet of the same name deleted outside the app.
    const auto cleanup{SeedPendingImport("created_wallet", 1'600'000'000, /*installed=*/false)};
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();
    loader.create_wallet_fn = [&](const std::string& name, const SecureString&, uint64_t, std::vector<bilingual_str>&) {
        return util::Result<std::unique_ptr<interfaces::Wallet>>{std::make_unique<FakeWallet>(name, &wallet_state)};
    };

    QSignalSpy create_spy(&controller, &WalletQmlController::walletCreateSucceeded);
    controller.createSingleSigWallet("created_wallet", "");
    QTRY_COMPARE_WITH_TIMEOUT(create_spy.count(), 1, 5000);
    QCOMPARE(HistoryRecovery(controller), QString{});
    QVERIFY(!PendingImportTime("created_wallet").isValid());
}

void WalletQmlControllerTests::restoredWalletDropsAStaleImportMarker()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QFile backup(directory.filePath("restored_wallet.bak"));
    QVERIFY(backup.open(QIODevice::WriteOnly));
    backup.close();
    const std::string wallet_dir{directory.filePath("wallets").toStdString()};
    QVERIFY(QDir{}.mkpath(QString::fromStdString(wallet_dir)));
    // Left by a wallet of the same name deleted outside the app.
    const auto cleanup{SeedPendingImport("restored_wallet", 1'600'000'000, /*installed=*/false, wallet_dir)};
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.wallet_dir = wallet_dir;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();
    // Restoring over a wallet that is still there fails, and keeps that wallet's marker.
    QVERIFY(QDir{}.mkpath(QString::fromStdString(wallet_dir) + "/restored_wallet"));
    loader.restore_wallet_fn = [] { return util::Error{Untranslated("Database already exists.")}; };
    controller.importWallet(backup.fileName());
    QTRY_VERIFY_WITH_TIMEOUT(!controller.walletLoadError().isEmpty(), 5000);
    QVERIFY(PendingImportTime("restored_wallet", wallet_dir).isValid());

    QVERIFY(QDir{QString::fromStdString(wallet_dir) + "/restored_wallet"}.removeRecursively());
    bool marker_at_restore{true};
    loader.restore_wallet_fn = [&]() -> util::Result<std::unique_ptr<interfaces::Wallet>> {
        marker_at_restore = PendingImportTime("restored_wallet", wallet_dir).isValid();
        return std::unique_ptr<interfaces::Wallet>{std::make_unique<FakeWallet>("restored_wallet", &wallet_state)};
    };
    QSignalSpy import_spy(&controller, &WalletQmlController::walletImportSucceeded);
    controller.importWallet(backup.fileName());
    QTRY_COMPARE_WITH_TIMEOUT(import_spy.count(), 1, 5000);
    // Gone before the restore loads the wallet, which looks for the marker.
    QVERIFY(!marker_at_restore);
    QCOMPARE(HistoryRecovery(controller), QString{});
}

void WalletQmlControllerTests::reopenedWalletRecoversWhileItsCancelledJobWaits()
{
    const auto cleanup_first{SeedPendingImport("first_wallet", 1'600'000'000)};
    const auto cleanup_second{SeedPendingImport("second_wallet", 1'600'000'000)};
    FakeWallet::State first_state;
    FakeWallet::State second_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.get_wallets_fn = [&] {
        std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
        wallets.emplace_back(std::make_unique<FakeWallet>("first_wallet", &first_state));
        wallets.emplace_back(std::make_unique<FakeWallet>("second_wallet", &second_state));
        return wallets;
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    QSemaphore first_started;
    QSemaphore first_release;
    std::atomic<int> second_scans{0};
    controller.setResumeImportFnForTesting([&](const std::string& name, int64_t, RescanControl& control, const std::function<void(int)>&) {
        if (name == "first_wallet") {
            first_started.release();
            first_release.tryAcquire(1, 10000);
            return ImportRescanResult{ImportRescanResult::Status::Done};
        }
        if (!control.attach([] {})) return ImportRescanResult{};
        control.detach();
        ++second_scans;
        return ImportRescanResult{ImportRescanResult::Status::Done};
    });
    const auto release_first{qScopeGuard([&] { first_release.release(); })};
    controller.initialize();
    QVERIFY(first_started.tryAcquire(1, 5000));

    QPointer<QObject> closed;
    for (QObject* wallet : controller.openWallets()) {
        if (wallet->property("name").toString() == "second_wallet") closed = wallet;
    }
    QVERIFY(closed);
    // The second job waits behind the first, so closing only cancels it.
    controller.closeWallet("second_wallet");
    QTRY_VERIFY_WITH_TIMEOUT(!closed, 5000);
    loader.captured_load_wallet_fn(std::make_unique<FakeWallet>("second_wallet", &second_state));
    QTRY_VERIFY_WITH_TIMEOUT(controller.isWalletOpen("second_wallet"), 5000);
    const auto second_recovery = [&] {
        for (QObject* wallet : controller.openWallets()) {
            if (wallet->property("name").toString() == "second_wallet") return wallet->property("historyRecovery").toString();
        }
        return QStringLiteral("closed");
    };
    QCOMPARE(second_recovery(), QStringLiteral("running"));

    first_release.release();
    QTRY_COMPARE_WITH_TIMEOUT(second_scans.load(), 1, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(second_recovery(), QString{}, 5000);
    QVERIFY(!PendingImportTime("second_wallet").isValid());
}

void WalletQmlControllerTests::cancelledImportDiscardsItsWallet()
{
    FakeWallet::State wallet_state;
    wallet_state.import_succeeds = true;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();
    loader.create_wallet_fn = [&](const std::string& name, const SecureString&, uint64_t, std::vector<bilingual_str>&) {
        return util::Result<std::unique_ptr<interfaces::Wallet>>{std::make_unique<FakeWallet>(name, &wallet_state)};
    };
    QSemaphore importing;
    // Like a rescan, it runs until it is aborted.
    wallet_state.on_import = [&] {
        importing.release();
        while (wallet_state.abort_calls == 0) QThread::msleep(5);
    };

    QSignalSpy create_spy(&controller, &WalletQmlController::walletCreateSucceeded);
    QSignalSpy error_spy(&controller, &WalletQmlController::walletLoadErrorChanged);
    controller.createWatchOnlyWallet("watch_wallet", VALID_XPUB, 0, "bech32");
    QVERIFY(importing.tryAcquire(1, 5000));
    controller.cancelViewOnlyImport();

    QTRY_COMPARE_WITH_TIMEOUT(error_spy.count(), 1, 5000);
    QVERIFY(controller.walletLoadError().contains("cancelled"));
    QCOMPARE(wallet_state.remove_calls.load(), 1);
    QCOMPARE(create_spy.count(), 0);
    QVERIFY(!PendingImportTime("watch_wallet").isValid());
}

void WalletQmlControllerTests::cancelAfterTheLastCheckStillDiscards()
{
    FakeWallet::State wallet_state;
    wallet_state.import_succeeds = true;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();
    loader.create_wallet_fn = [&](const std::string& name, const SecureString&, uint64_t, std::vector<bilingual_str>&) {
        return util::Result<std::unique_ptr<interfaces::Wallet>>{std::make_unique<FakeWallet>(name, &wallet_state)};
    };
    // The worker asks about shutdown after its last cancel check.
    QSemaphore checked;
    node.shutdown_requested_fn = [&] {
        checked.release();
        return false;
    };

    QSignalSpy create_spy(&controller, &WalletQmlController::walletCreateSucceeded);
    QSignalSpy error_spy(&controller, &WalletQmlController::walletLoadErrorChanged);
    controller.createWatchOnlyWallet("watch_wallet", VALID_XPUB, 0, "bech32");
    QVERIFY(checked.tryAcquire(1, 5000));
    controller.cancelViewOnlyImport();

    QTRY_COMPARE_WITH_TIMEOUT(wallet_state.remove_calls.load(), 1, 5000);
    QCOMPARE(create_spy.count(), 0);
    QVERIFY(controller.walletLoadError().contains("cancelled"));
    QVERIFY(!controller.isWalletLoaded());
}

void WalletQmlControllerTests::interruptedImportResumesWhenTheWalletLoads()
{
    const auto cleanup{SeedPendingImport("pending_wallet", 1'600'000'000)};
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.get_wallets_fn = [&] {
        std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
        wallets.emplace_back(std::make_unique<FakeWallet>("pending_wallet", &wallet_state));
        wallets.emplace_back(std::make_unique<FakeWallet>("other_wallet", &wallet_state));
        return wallets;
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    std::mutex mutex;
    std::vector<std::pair<std::string, int64_t>> resumed;
    QSemaphore finish;
    controller.setResumeImportFnForTesting([&](const std::string& name, int64_t time, RescanControl&, const std::function<void(int)>& progress) {
        {
            std::lock_guard lock{mutex};
            resumed.emplace_back(name, time);
        }
        progress(30);
        finish.tryAcquire(1, 5000);
        return ImportRescanResult{ImportRescanResult::Status::Done};
    });
    controller.initialize();

    QCOMPARE(HistoryRecovery(controller), QString{"running"});
    QTRY_COMPARE_WITH_TIMEOUT(controller.openWallets().front()->property("historyRecoveryProgress").toInt(), 30, 5000);
    finish.release();
    QTRY_VERIFY_WITH_TIMEOUT(!PendingImportTime("pending_wallet").isValid(), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(HistoryRecovery(controller), QString{}, 5000);
    std::lock_guard lock{mutex};
    QCOMPARE(resumed.size(), size_t{1});
    QCOMPARE(resumed.front().first, std::string{"pending_wallet"});
    QCOMPARE(resumed.front().second, int64_t{1'600'000'000});
}

void WalletQmlControllerTests::interruptedImportStaysPendingWhenItsWalletCloses()
{
    const auto cleanup{SeedPendingImport("pending_wallet", 1'600'000'000)};
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.get_wallets_fn = [&] { return OneWallet("pending_wallet", wallet_state); };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    QSemaphore started;
    std::atomic_bool aborted{false};
    controller.setResumeImportFnForTesting([&](const std::string&, int64_t, RescanControl& control, const std::function<void(int)>&) {
        if (!control.attach([&] { aborted = true; })) return ImportRescanResult{};
        started.release();
        // Like a rescan, it runs until it is aborted.
        while (!aborted) QThread::msleep(5);
        control.detach();
        return ImportRescanResult{};
    });
    controller.initialize();
    QVERIFY(started.tryAcquire(1, 5000));

    controller.closeWallet("pending_wallet");
    QTRY_COMPARE_WITH_TIMEOUT(wallet_state.remove_calls.load(), 1, 5000);
    QVERIFY(aborted);
    QCOMPARE(PendingImportTime("pending_wallet").toLongLong(), 1'600'000'000);
}

void WalletQmlControllerTests::interruptedImportContinuesFromWhereItStopped()
{
    const auto cleanup{SeedPendingImport("pending_wallet", 1'600'000'000)};
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.get_wallets_fn = [&] { return OneWallet("pending_wallet", wallet_state); };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    std::atomic<int> calls{0};
    controller.setResumeImportFnForTesting([&](const std::string&, int64_t time, RescanControl&, const std::function<void(int)>&) {
        // A stop before the start, as block times allow, keeps the start.
        return ImportRescanResult{ImportRescanResult::Status::Stopped, ++calls == 1 ? 1'650'000'000 : time - 100};
    });
    controller.initialize();

    QTRY_COMPARE_WITH_TIMEOUT(PendingImportTime("pending_wallet").toLongLong(), 1'650'000'000, 5000);
    QVERIFY(PendingImportInstalled("pending_wallet"));
}

void WalletQmlControllerTests::interruptedImportFailureCanBeRetried()
{
    const auto cleanup{SeedPendingImport("pending_wallet", 1'600'000'000)};
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.get_wallets_fn = [&] { return OneWallet("pending_wallet", wallet_state); };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    std::atomic<int> calls{0};
    controller.setResumeImportFnForTesting([&](const std::string&, int64_t, RescanControl& control, const std::function<void(int)>&) {
        if (++calls == 1) {
            control.attach([] {});
            // Like a failed database write during the rescan.
            throw std::runtime_error{"write failed"};
        }
        return ImportRescanResult{ImportRescanResult::Status::Done};
    });
    controller.initialize();

    QTRY_COMPARE_WITH_TIMEOUT(HistoryRecovery(controller), QString{"failed"}, 5000);
    QCOMPARE(PendingImportTime("pending_wallet").toLongLong(), 1'600'000'000);
    controller.retryHistoryRecovery(qobject_cast<WalletQmlModel*>(controller.openWallets().front()));
    QTRY_COMPARE_WITH_TIMEOUT(HistoryRecovery(controller), QString{}, 5000);
    QCOMPARE(calls.load(), 2);
    QVERIFY(!PendingImportTime("pending_wallet").isValid());
}

void WalletQmlControllerTests::interruptedInstallIsReportedNotRescanned()
{
    const auto cleanup{SeedPendingImport("pending_wallet", 1'600'000'000, /*installed=*/false)};
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.get_wallets_fn = [&] { return OneWallet("pending_wallet", wallet_state); };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    std::atomic<int> calls{0};
    controller.setResumeImportFnForTesting([&](const std::string&, int64_t, RescanControl&, const std::function<void(int)>&) {
        ++calls;
        return ImportRescanResult{ImportRescanResult::Status::Done};
    });
    controller.initialize();

    QCOMPARE(HistoryRecovery(controller), QString{"incomplete"});
    QCOMPARE(calls.load(), 0);
    QVERIFY(PendingImportTime("pending_wallet").isValid());
}

void WalletQmlControllerTests::interruptedImportBelongsToItsWalletDirectory()
{
    QTemporaryDir other_dir;
    QVERIFY(other_dir.isValid());
    const auto cleanup{SeedPendingImport("pending_wallet", 1'600'000'000, /*installed=*/true, other_dir.path().toStdString())};
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.get_wallets_fn = [&] { return OneWallet("pending_wallet", wallet_state); };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    std::atomic<int> calls{0};
    controller.setResumeImportFnForTesting([&](const std::string&, int64_t, RescanControl&, const std::function<void(int)>&) {
        ++calls;
        return ImportRescanResult{ImportRescanResult::Status::Done};
    });
    controller.initialize();

    QCOMPARE(HistoryRecovery(controller), QString{});
    QCOMPARE(calls.load(), 0);
    QVERIFY(PendingImportTime("pending_wallet", other_dir.path().toStdString()).isValid());
}

void WalletQmlControllerTests::externalSignerCreationRequiresConfiguredPath()
{
    MockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    node.get_persistent_setting_fn = [](const std::string&) { return common::SettingsValue{}; };
    node.list_external_signers_fn = [] { return MakeSigners({"Ledger Nano X"}); };
    node.ExpectExactly(node.calls.listExternalSigners, 1);

    DrainingWalletController controller(node);
    controller.refreshExternalSignerStatus();

    QVERIFY(!controller.canCreateExternalSignerWallet());
    QCOMPARE(controller.externalSignerName(), QString("Ledger Nano X"));
    QCOMPARE(controller.suggestedExternalSignerWalletName(), QString("Ledger_Nano_X"));
}

void WalletQmlControllerTests::externalSignerCreationRequiresExactlyOneSigner()
{
    MockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    node.get_persistent_setting_fn = [](const std::string& name) {
        return name == "signer" ? common::SettingsValue{std::string{"/usr/bin/hwi"}} : common::SettingsValue{};
    };
    node.list_external_signers_fn = [] { return MakeSigners({"Signer A", "Signer B"}); };
    node.ExpectExactly(node.calls.listExternalSigners, 1);

    DrainingWalletController controller(node);
    controller.refreshExternalSignerStatus();

    QVERIFY(!controller.canCreateExternalSignerWallet());
    QVERIFY(controller.externalSignerName().isEmpty());
    QCOMPARE(controller.externalSignerError(), QString("More than one external signer was found. Connect only one device."));
}

void WalletQmlControllerTests::externalSignerSuggestionUsesSignerName()
{
    MockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    node.get_persistent_setting_fn = [](const std::string& name) {
        return name == "signer" ? common::SettingsValue{std::string{"/usr/bin/hwi"}} : common::SettingsValue{};
    };
    node.list_external_signers_fn = [] { return MakeSigners({"Coldcard Mk4"}); };
    node.ExpectExactly(node.calls.listExternalSigners, 1);

    DrainingWalletController controller(node);
    controller.refreshExternalSignerStatus();

    QVERIFY(controller.canCreateExternalSignerWallet());
    QCOMPARE(controller.externalSignerName(), QString("Coldcard Mk4"));
    QCOMPARE(controller.suggestedExternalSignerWalletName(), QString("Coldcard_Mk4"));
}

void WalletQmlControllerTests::initializedControllerSignalsMigrationForLegacyWallet()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.wallet_dir_entries = {{"legacy_wallet", "bdb"}};
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QSignalSpy migration_spy(&controller, &WalletQmlController::walletMigrationRequired);

    controller.setSelectedWallet("legacy_wallet", "bdb");
    QCOMPARE(migration_spy.count(), 1);
    QCOMPARE(migration_spy.takeFirst().at(0).toString(), QString{"legacy_wallet"});
    QCOMPARE(loader.load_wallet_calls, 0);
    QVERIFY(!controller.walletLoadInProgress());
    QVERIFY(controller.walletLoadError().isEmpty());
}

void WalletQmlControllerTests::createWalletBeforeInitializationReturnsFalseAndSetsError()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    DrainingWalletController controller(node);

    controller.createSingleSigWallet("test_wallet", "secret");
    QCOMPARE(controller.walletCreateError(), QString{NOT_INITIALIZED_ERROR});
    QVERIFY(!controller.isWalletLoaded());
    QVERIFY(!controller.walletLoadInProgress());
}

void WalletQmlControllerTests::importWalletBeforeInitializationSetsLoadError()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    DrainingWalletController controller(node);

    controller.importWallet("/tmp/test_wallet.dat");
    QCOMPARE(controller.walletLoadError(), QString{NOT_INITIALIZED_ERROR});
}

void WalletQmlControllerTests::migrateWalletBeforeInitializationSetsMigrationError()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    DrainingWalletController controller(node);

    controller.migrateWallet("legacy_wallet", "secret");
    QCOMPARE(controller.walletMigrationError(), QString{NOT_INITIALIZED_ERROR});
}

void WalletQmlControllerTests::selectWalletBeforeInitializationSetsLoadError()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    DrainingWalletController controller(node);

    controller.setSelectedWallet("test_wallet");
    QCOMPARE(controller.walletLoadError(), QString{NOT_INITIALIZED_ERROR});
}

void WalletQmlControllerTests::initializedControllerPropagatesCreateErrors()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QVERIFY(controller.initialized());

    bool saw_expected_passphrase{false};
    bool saw_expected_flags{false};
    loader.create_wallet_fn = [&](const std::string&,
                                  const SecureString& passphrase,
                                  uint64_t wallet_creation_flags,
                                  std::vector<bilingual_str>&) {
        saw_expected_passphrase = (passphrase == SecureString{"secret"});
        saw_expected_flags = (wallet_creation_flags == wallet::WALLET_FLAG_DESCRIPTORS);
        return util::Result<std::unique_ptr<interfaces::Wallet>>{
            util::Error{Untranslated("Wallet creation failed.")}};
    };

    QSignalSpy error_spy(&controller, &WalletQmlController::walletCreateErrorChanged);
    controller.createSingleSigWallet("test_wallet", "secret");
    QVERIFY(error_spy.wait(5000));
    QVERIFY(saw_expected_passphrase);
    QVERIFY(saw_expected_flags);
    QCOMPARE(loader.create_wallet_calls, 1);
    QCOMPARE(controller.walletCreateError(), QString{"Wallet creation failed."});
    QVERIFY(!controller.isWalletLoaded());
    QVERIFY(!controller.walletLoadInProgress());
}

void WalletQmlControllerTests::initializedControllerForwardsMigrationPassphrase()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.wallet_dir_entries = {{"legacy_wallet", "bdb"}};
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QSignalSpy failed_spy(&controller, &WalletQmlController::walletMigrationFailed);

    bool saw_expected_name{false};
    bool saw_expected_passphrase{false};
    loader.migrate_wallet_fn = [&](const std::string& name, const SecureString& passphrase, bool) {
        saw_expected_name = (name == "legacy_wallet");
        saw_expected_passphrase = (passphrase == SecureString{"secret"});
        return util::Result<interfaces::WalletMigrationResult>{
            util::Error{Untranslated("Migration failed.")}};
    };

    controller.migrateWallet("legacy_wallet", "secret");
    QVERIFY(failed_spy.wait(5000));
    QVERIFY(saw_expected_name);
    QVERIFY(saw_expected_passphrase);
    QCOMPARE(loader.migrate_wallet_calls, 1);
    QCOMPARE(controller.walletMigrationError(), QString{"Migration failed."});
    QVERIFY(!controller.walletMigrationInProgress());
}

void WalletQmlControllerTests::initializedControllerForwardsUtf8CreatePassphrase()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    const QString passphrase{QString::fromUtf8("pässwörd-₿")};
    const std::string expected_passphrase{passphrase.toUtf8().toStdString()};

    bool saw_expected_passphrase{false};
    loader.create_wallet_fn = [&](const std::string&,
                                  const SecureString& passphrase,
                                  uint64_t,
                                  std::vector<bilingual_str>&) {
        saw_expected_passphrase = (std::string{passphrase.begin(), passphrase.end()} == expected_passphrase);
        return util::Result<std::unique_ptr<interfaces::Wallet>>{
            util::Error{Untranslated("Wallet creation failed.")}};
    };

    QSignalSpy error_spy(&controller, &WalletQmlController::walletCreateErrorChanged);
    controller.createSingleSigWallet("test_wallet", passphrase);
    QVERIFY(error_spy.wait(5000));
    QVERIFY(saw_expected_passphrase);
    QCOMPARE(loader.create_wallet_calls, 1);
    QCOMPARE(controller.walletCreateError(), QString{"Wallet creation failed."});
}

void WalletQmlControllerTests::initializedControllerEmitsWalletCreateSucceeded()
{
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();
    QVERIFY(loader.captured_load_wallet_fn);

    loader.create_wallet_fn = [&](const std::string& name,
                                  const SecureString&,
                                  uint64_t,
                                  std::vector<bilingual_str>&) {
        return util::Result<std::unique_ptr<interfaces::Wallet>>{
            std::make_unique<FakeWallet>(name, &wallet_state)};
    };

    QSignalSpy create_spy(&controller, &WalletQmlController::walletCreateSucceeded);
    QSignalSpy create_calls_spy(&controller, &WalletQmlController::walletLoadInProgressChanged);
    controller.createSingleSigWallet("created_wallet", "");

    QTRY_COMPARE_WITH_TIMEOUT(create_spy.count(), 1, 5000);
    QVERIFY(controller.isWalletLoaded());
    QVERIFY(!controller.walletLoadInProgress());
    QCOMPARE(controller.walletCreateError(), QString{});
    auto* created_model = create_spy.at(0).at(0).value<WalletQmlModel*>();
    QVERIFY(created_model);
    QCOMPARE(created_model->name(), QString{"created_wallet"});
    QVERIFY(controller.openWallets().contains(created_model));
}

void WalletQmlControllerTests::initializedControllerDoesNotCompleteCreateForUnrelatedLoadNotification()
{
    FakeWallet::State created_state;
    FakeWallet::State unrelated_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();
    QVERIFY(loader.captured_load_wallet_fn);

    QSemaphore create_started;
    QSemaphore allow_create_return;
    loader.create_wallet_fn = [&](const std::string& name,
                                  const SecureString&,
                                  uint64_t,
                                  std::vector<bilingual_str>&) {
        create_started.release();
        allow_create_return.acquire();
        return util::Result<std::unique_ptr<interfaces::Wallet>>{
            std::make_unique<FakeWallet>(name, &created_state)};
    };

    QSignalSpy create_spy(&controller, &WalletQmlController::walletCreateSucceeded);

    controller.createSingleSigWallet("created_wallet", "");
    QVERIFY(create_started.tryAcquire(1, 5000));
    QVERIFY(controller.walletLoadInProgress());

    loader.captured_load_wallet_fn(std::make_unique<FakeWallet>("unrelated_wallet", &unrelated_state));
    QCoreApplication::processEvents();

    QCOMPARE(create_spy.count(), 0);
    QVERIFY(controller.walletLoadInProgress());

    allow_create_return.release();
    QTRY_COMPARE_WITH_TIMEOUT(create_spy.count(), 1, 5000);
    QVERIFY(!controller.walletLoadInProgress());
    QCOMPARE(controller.selectedWallet()->name(), QString{"created_wallet"});
}

void WalletQmlControllerTests::initializedControllerDoesNotCompleteLoadForUnrelatedLoadNotification()
{
    FakeWallet::State loaded_state;
    FakeWallet::State unrelated_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.wallet_dir_entries = {{"target_wallet", "sqlite"}};
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();
    QVERIFY(loader.captured_load_wallet_fn);

    QSemaphore load_started;
    QSemaphore allow_load_return;
    loader.load_wallet_fn = [&](const std::string& name,
                                std::vector<bilingual_str>&) {
        load_started.release();
        allow_load_return.acquire();
        return util::Result<std::unique_ptr<interfaces::Wallet>>{
            std::make_unique<FakeWallet>(name, &loaded_state)};
    };

    QSignalSpy load_spy(&controller, &WalletQmlController::walletLoadSucceeded);

    controller.setSelectedWallet("target_wallet", "sqlite");
    QVERIFY(load_started.tryAcquire(1, 5000));
    QVERIFY(controller.walletLoadInProgress());

    loader.captured_load_wallet_fn(std::make_unique<FakeWallet>("unrelated_wallet", &unrelated_state));
    QCoreApplication::processEvents();

    QCOMPARE(load_spy.count(), 0);
    QVERIFY(controller.walletLoadInProgress());

    allow_load_return.release();
    QTRY_COMPARE_WITH_TIMEOUT(load_spy.count(), 1, 5000);
    QVERIFY(!controller.walletLoadInProgress());
    QCOMPARE(controller.selectedWallet()->name(), QString{"target_wallet"});
}

void WalletQmlControllerTests::initializedControllerReportsCreateWarnings()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    loader.create_wallet_fn = [](const std::string&,
                                 const SecureString&,
                                 uint64_t,
                                 std::vector<bilingual_str>& warnings) {
        warnings.push_back(Untranslated("Disk space is low."));
        return util::Result<std::unique_ptr<interfaces::Wallet>>{
            util::Error{Untranslated("Wallet creation failed.")}};
    };

    QSignalSpy warnings_spy(&controller, &WalletQmlController::walletLoadWarningsChanged);
    controller.createSingleSigWallet("test_wallet", "secret");
    QVERIFY(warnings_spy.wait(5000));
    QCOMPARE(controller.walletLoadWarnings(), QString{"Disk space is low."});
    QCOMPARE(controller.walletCreateError(), QString{"Wallet creation failed."});
}

void WalletQmlControllerTests::initializedControllerIgnoresDuplicateCreateWhileInProgress()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    loader.create_wallet_fn = [](const std::string&,
                                 const SecureString&,
                                 uint64_t,
                                 std::vector<bilingual_str>&) {
        return util::Result<std::unique_ptr<interfaces::Wallet>>{
            util::Error{Untranslated("Wallet creation failed.")}};
    };

    QSignalSpy error_spy(&controller, &WalletQmlController::walletCreateErrorChanged);
    controller.createSingleSigWallet("test_wallet", "secret");
    // Second call while the first is in flight must be dropped without
    // touching the loader. The flag is set synchronously before the worker
    // posts, so this check happens before the first call completes.
    controller.createSingleSigWallet("test_wallet", "secret");
    QVERIFY(error_spy.wait(5000));
    QCOMPARE(loader.create_wallet_calls, 1);
}

void WalletQmlControllerTests::watchOnlyCreateBeforeInitializationSetsLoadError()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    DrainingWalletController controller(node);

    controller.createWatchOnlyWallet("watch_only", VALID_XPUB, 0, "bech32");

    QCOMPARE(controller.walletLoadError(), QString{NOT_INITIALIZED_ERROR});
    QVERIFY(!controller.walletLoadInProgress());
}

void WalletQmlControllerTests::watchOnlyCreateWhileWalletLoadInProgressIsIgnored()
{
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QSemaphore create_started;
    QSemaphore allow_create_return;
    loader.create_wallet_fn = [&](const std::string& name,
                                  const SecureString&,
                                  uint64_t,
                                  std::vector<bilingual_str>&) {
        create_started.release();
        allow_create_return.acquire();
        return util::Result<std::unique_ptr<interfaces::Wallet>>{
            std::make_unique<FakeWallet>(name, &wallet_state)};
    };

    controller.createSingleSigWallet("regular_wallet", "");
    QVERIFY(create_started.tryAcquire(1, 5000));
    QVERIFY(controller.walletLoadInProgress());

    controller.createWatchOnlyWallet("watch_only", VALID_XPUB, 0, "bech32");

    QCOMPARE(loader.create_wallet_calls, 1);
    QVERIFY(controller.walletLoadInProgress());

    allow_create_return.release();
    QTRY_VERIFY_WITH_TIMEOUT(!controller.walletLoadInProgress(), 5000);
}

void WalletQmlControllerTests::watchOnlyCreateFailureAfterCreateDoesNotPublishWallet()
{
    FakeWallet::State returned_state;
    FakeWallet::State notified_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();
    QVERIFY(loader.captured_load_wallet_fn);

    loader.create_wallet_fn = [&](const std::string& name,
                                  const SecureString&,
                                  uint64_t,
                                  std::vector<bilingual_str>&) {
        loader.captured_load_wallet_fn(std::make_unique<FakeWallet>(name, &notified_state));
        return util::Result<std::unique_ptr<interfaces::Wallet>>{
            std::make_unique<FakeWallet>(name, &returned_state)};
    };

    QSignalSpy create_spy(&controller, &WalletQmlController::walletCreateSucceeded);
    QSignalSpy error_spy(&controller, &WalletQmlController::walletLoadErrorChanged);

    controller.createWatchOnlyWallet("watch_only", VALID_XPUB, 0, "bech32");

    QTRY_COMPARE_WITH_TIMEOUT(error_spy.count(), 1, 5000);
    QCOMPARE(create_spy.count(), 0);
    QVERIFY(!controller.isWalletLoaded());
    QVERIFY(!controller.walletLoadInProgress());
    QVERIFY(!controller.walletLoadError().isEmpty());
    QCOMPARE(controller.selectedWallet()->name(), QString{});
    QCOMPARE(returned_state.remove_calls.load(), 1);
}

void WalletQmlControllerTests::initializedControllerRequestsPassphraseBeforeEncryptedMigration()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.wallet_dir_entries = {{"legacy_wallet", "bdb"}};
    loader.is_encrypted_fn = [](const std::string& name) {
        return name == "legacy_wallet";
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QSignalSpy passphrase_spy(&controller, &WalletQmlController::walletMigrationPassphraseRequired);

    controller.migrateWallet("legacy_wallet", "");
    QCOMPARE(passphrase_spy.count(), 1);
    QCOMPARE(passphrase_spy.takeFirst().at(0).toString(), QString{"legacy_wallet"});
    QCOMPARE(loader.is_encrypted_calls, 1);
    QCOMPARE(loader.migrate_wallet_calls, 0);
    QVERIFY(!controller.walletMigrationInProgress());
    QVERIFY(controller.walletMigrationError().isEmpty());
}

void WalletQmlControllerTests::initializedControllerMigratesUnencryptedWalletWithoutPassphrase()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.wallet_dir_entries = {{"legacy_wallet", "bdb"}};
    loader.is_encrypted_fn = [](const std::string&) {
        return false;
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QSignalSpy failed_spy(&controller, &WalletQmlController::walletMigrationFailed);

    bool saw_empty_passphrase{false};
    loader.migrate_wallet_fn = [&](const std::string& name, const SecureString& passphrase, bool) {
        saw_empty_passphrase = (name == "legacy_wallet" && passphrase.empty());
        return util::Result<interfaces::WalletMigrationResult>{
            util::Error{Untranslated("Migration failed.")}};
    };

    controller.migrateWallet("legacy_wallet", "");
    QVERIFY(failed_spy.wait(5000));
    QVERIFY(saw_empty_passphrase);
    QCOMPARE(loader.is_encrypted_calls, 1);
    QCOMPARE(loader.migrate_wallet_calls, 1);
    QCOMPARE(controller.walletMigrationError(), QString{"Migration failed."});
    QVERIFY(!controller.walletMigrationInProgress());
}

void WalletQmlControllerTests::initializedControllerClosesSelectedWalletAndSelectsRemainingLoadedWallet()
{
    FakeWallet::State alpha_state;
    FakeWallet::State beta_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.get_wallets_fn = [&]() {
        std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
        wallets.emplace_back(std::make_unique<FakeWallet>("alpha_wallet", &alpha_state));
        wallets.emplace_back(std::make_unique<FakeWallet>("beta_wallet", &beta_state));
        return wallets;
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QCOMPARE(controller.selectedWallet()->name(), QString{"alpha_wallet"});
    QVERIFY(controller.isWalletLoaded());
    QVERIFY(controller.isWalletOpen("alpha_wallet"));
    QVERIFY(controller.isWalletOpen("beta_wallet"));
    QCOMPARE(controller.openWallets().size(), 2);
    WalletQmlModel* beta_model = qobject_cast<WalletQmlModel*>(controller.openWallets().at(1));
    QVERIFY(beta_model);

    QSignalSpy selected_spy(&controller, &WalletQmlController::selectedWalletChanged);
    QSignalSpy load_state_spy(&controller, &WalletQmlController::walletLoadStateChanged);
    QStringList signal_order;
    QObject::connect(&controller, &WalletQmlController::selectedWalletChanged, [&]() {
        signal_order.append("selectedWalletChanged");
    });
    QObject::connect(&controller, &WalletQmlController::walletLoadStateChanged, [&]() {
        signal_order.append("walletLoadStateChanged");
    });
    // Views are keyed by the open wallets, so the next wallet must be
    // selected before the closed one leaves the list.
    QObject::connect(&controller, &WalletQmlController::openWalletsChanged, [&]() {
        signal_order.append("openWalletsChanged");
        QCOMPARE(controller.selectedWallet(), beta_model);
    });

    controller.closeWallet("alpha_wallet");

    QTRY_COMPARE(alpha_state.remove_calls.load(), 1);
    QCOMPARE(beta_state.remove_calls.load(), 0);
    QCOMPARE(selected_spy.count(), 1);
    QCOMPARE(load_state_spy.count(), 1);
    QCOMPARE(load_state_spy.at(0).at(0).toString(), QString{"alpha_wallet"});
    QCOMPARE(load_state_spy.at(0).at(1).toBool(), false);
    QCOMPARE(signal_order, QStringList({"selectedWalletChanged", "openWalletsChanged", "walletLoadStateChanged"}));
    QCOMPARE(controller.selectedWallet()->name(), QString{"beta_wallet"});
    QCOMPARE(controller.openWallets(), QList<QObject*>({beta_model}));
    QVERIFY(controller.isWalletLoaded());
    QVERIFY(!controller.isWalletOpen("alpha_wallet"));
    QVERIFY(controller.isWalletOpen("beta_wallet"));
}

void WalletQmlControllerTests::initializedControllerClosesNonSelectedWalletWithoutChangingSelection()
{
    FakeWallet::State alpha_state;
    FakeWallet::State beta_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.get_wallets_fn = [&]() {
        std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
        wallets.emplace_back(std::make_unique<FakeWallet>("alpha_wallet", &alpha_state));
        wallets.emplace_back(std::make_unique<FakeWallet>("beta_wallet", &beta_state));
        return wallets;
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QSignalSpy selected_spy(&controller, &WalletQmlController::selectedWalletChanged);
    QSignalSpy load_state_spy(&controller, &WalletQmlController::walletLoadStateChanged);

    controller.closeWallet("beta_wallet");

    QCOMPARE(alpha_state.remove_calls.load(), 0);
    QTRY_COMPARE(beta_state.remove_calls.load(), 1);
    QCOMPARE(selected_spy.count(), 0);
    QCOMPARE(load_state_spy.count(), 1);
    QCOMPARE(load_state_spy.at(0).at(0).toString(), QString{"beta_wallet"});
    QCOMPARE(load_state_spy.at(0).at(1).toBool(), false);
    QCOMPARE(controller.selectedWallet()->name(), QString{"alpha_wallet"});
    QVERIFY(controller.isWalletLoaded());
    QVERIFY(controller.isWalletOpen("alpha_wallet"));
    QVERIFY(!controller.isWalletOpen("beta_wallet"));
}

void WalletQmlControllerTests::reopeningRetiringWalletReportsLoadErrorAndSucceedsAfterDrain()
{
    FakeWallet::State state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.wallet_dir_entries = {{"alpha_wallet", "sqlite"}};
    loader.get_wallets_fn = [&] {
        std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
        wallets.emplace_back(std::make_unique<FakeWallet>("alpha_wallet", &state));
        return wallets;
    };
    loader.load_wallet_fn = [&](const std::string& name, std::vector<bilingual_str>&) -> util::Result<std::unique_ptr<interfaces::Wallet>> {
        return std::unique_ptr<interfaces::Wallet>{std::make_unique<FakeWallet>(name, &state)};
    };
    ConfigureExpectedControllerInitialization(node, loader);
    QSemaphore entered, release;
    DrainingWalletController controller{node};
    WalletListModel list{node};
    list.listWalletDir();
    connect(&controller, &WalletQmlController::walletLoadStateChanged, &list, &WalletListModel::setWalletLoadState);
    controller.initialize();
    const auto row = list.index(0);
    QCOMPARE(list.data(row, WalletListModel::LoadStateRole).toInt(), static_cast<int>(WalletListModel::LoadState::Open));

    const auto executor = controller.selectedWallet()->backendExecutor();
    QSignalSpy retired{controller.selectedWallet(), &WalletQmlModel::shutdownFinished};
    executor->submit(this, [&] { entered.release(); release.acquire(); }, [] {});
    const auto release_on_exit = qScopeGuard([&] { release.release(); });
    QTRY_VERIFY(entered.available() > 0);
    controller.closeWallet("alpha_wallet");
    QVERIFY(!controller.isWalletOpen("alpha_wallet"));
    QCOMPARE(list.data(row, WalletListModel::LoadStateRole).toInt(), static_cast<int>(WalletListModel::LoadState::Closed));

    for (int attempt = 0; attempt < 2; ++attempt) {
        controller.setSelectedWallet("alpha_wallet", "sqlite");
        QCOMPARE(loader.load_wallet_calls, 0);
        QCOMPARE(list.data(row, WalletListModel::LoadStateRole).toInt(), static_cast<int>(WalletListModel::LoadState::LoadError));
        QCOMPARE(list.data(row, WalletListModel::ErrorMessageRole).toString(), QStringLiteral("This wallet is still closing."));
        QCOMPARE(controller.walletLoadError(), list.data(row, WalletListModel::ErrorMessageRole).toString());
    }

    release.release();
    QTRY_COMPARE(retired.size(), 1);
    QVERIFY(executor->isDrained());
    QSignalSpy loaded{&controller, &WalletQmlController::walletLoadSucceeded};
    controller.setSelectedWallet("alpha_wallet", "sqlite");
    QCOMPARE(list.data(row, WalletListModel::LoadStateRole).toInt(), static_cast<int>(WalletListModel::LoadState::Loading));
    QTRY_COMPARE(loaded.size(), 1);
    QCOMPARE(loader.load_wallet_calls, 1);
    QVERIFY(controller.isWalletOpen("alpha_wallet"));
    QCOMPARE(list.data(row, WalletListModel::LoadStateRole).toInt(), static_cast<int>(WalletListModel::LoadState::Open));
    QVERIFY(list.data(row, WalletListModel::ErrorMessageRole).toString().isEmpty());
    QVERIFY(controller.walletLoadError().isEmpty());
}

void WalletQmlControllerTests::initializedControllerEmitsWalletLoadStateChanged()
{
    FakeWallet::State alpha_state;
    FakeWallet::State beta_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.get_wallets_fn = [&]() {
        std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
        wallets.emplace_back(std::make_unique<FakeWallet>("alpha_wallet", &alpha_state));
        wallets.emplace_back(std::make_unique<FakeWallet>("beta_wallet", &beta_state));
        return wallets;
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    QSignalSpy load_state_spy(&controller, &WalletQmlController::walletLoadStateChanged);

    controller.initialize();

    QCOMPARE(load_state_spy.count(), 2);
    QCOMPARE(load_state_spy.at(0).at(0).toString(), QString{"alpha_wallet"});
    QCOMPARE(load_state_spy.at(0).at(1).toBool(), true);
    QCOMPARE(load_state_spy.at(1).at(0).toString(), QString{"beta_wallet"});
    QCOMPARE(load_state_spy.at(1).at(1).toBool(), true);
    QCOMPARE(loader.list_wallet_dir_calls, 0);
}

void WalletQmlControllerTests::initializedControllerHandlesExternalWalletUnload()
{
    FakeWallet::State alpha_state;
    FakeWallet::State beta_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.get_wallets_fn = [&]() {
        std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
        wallets.emplace_back(std::make_unique<FakeWallet>("alpha_wallet", &alpha_state));
        wallets.emplace_back(std::make_unique<FakeWallet>("beta_wallet", &beta_state));
        return wallets;
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QTRY_VERIFY(alpha_state.hasUnload());
    QSignalSpy selected_spy(&controller, &WalletQmlController::selectedWalletChanged);
    QSignalSpy load_state_spy(&controller, &WalletQmlController::walletLoadStateChanged);
    WalletQmlModel* alpha_model = controller.selectedWallet();
    QVERIFY(alpha_model->available());
    QSignalSpy available_spy(alpha_model, &WalletQmlModel::availableChanged);

    alpha_state.notifyUnload();

    // Actions are refused from the moment the backend reports the unload,
    // before the GUI thread hears about it or drops the wallet.
    QVERIFY(!alpha_model->available());
    QVERIFY(controller.isWalletOpen("alpha_wallet"));
    QVERIFY(!alpha_model->backupWallet(QStringLiteral("/nonexistent/alpha.bak")));
    QCOMPARE(alpha_model->settingsError(), QString{"This wallet is closing."});
    QTRY_COMPARE(available_spy.count(), 1);

    QTRY_COMPARE(load_state_spy.count(), 1);
    QCOMPARE(load_state_spy.at(0).at(0).toString(), QString{"alpha_wallet"});
    QCOMPARE(load_state_spy.at(0).at(1).toBool(), false);
    QCOMPARE(selected_spy.count(), 1);
    QCOMPARE(controller.selectedWallet()->name(), QString{"beta_wallet"});
    QVERIFY(!controller.isWalletOpen("alpha_wallet"));
    QVERIFY(controller.isWalletOpen("beta_wallet"));
    QVERIFY(controller.isWalletLoaded());
    QCOMPARE(alpha_state.remove_calls.load(), 0);
    QCOMPARE(beta_state.remove_calls.load(), 0);
}

void WalletQmlControllerTests::initializedControllerUnloadWalletsClearsSelectionAndOpenWallets()
{
    FakeWallet::State alpha_state;
    FakeWallet::State beta_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.get_wallets_fn = [&]() {
        std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
        wallets.emplace_back(std::make_unique<FakeWallet>("alpha_wallet", &alpha_state));
        wallets.emplace_back(std::make_unique<FakeWallet>("beta_wallet", &beta_state));
        return wallets;
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QSignalSpy selected_spy(&controller, &WalletQmlController::selectedWalletChanged);
    QSignalSpy load_state_spy(&controller, &WalletQmlController::walletLoadStateChanged);

    controller.unloadWallets();

    QCOMPARE(selected_spy.count(), 1);
    QCOMPARE(load_state_spy.count(), 2);
    QCOMPARE(load_state_spy.at(0).at(0).toString(), QString{"alpha_wallet"});
    QCOMPARE(load_state_spy.at(0).at(1).toBool(), false);
    QCOMPARE(load_state_spy.at(1).at(0).toString(), QString{"beta_wallet"});
    QCOMPARE(load_state_spy.at(1).at(1).toBool(), false);
    QCOMPARE(controller.selectedWallet()->name(), QString{});
    QVERIFY(!controller.isWalletOpen("alpha_wallet"));
    QVERIFY(!controller.isWalletOpen("beta_wallet"));
    QCOMPARE(alpha_state.remove_calls.load(), 0);
    QCOMPARE(beta_state.remove_calls.load(), 0);
}

void WalletQmlControllerTests::initializedControllerEmitsLoadingThenLoadErrorOnFailedLoad()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.wallet_dir_entries = {{"alpha_wallet", "sqlite"}};
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QSignalSpy load_state_spy(&controller, &WalletQmlController::walletLoadStateChanged);
    QSignalSpy load_error_spy(&controller, &WalletQmlController::walletLoadErrorChanged);
    controller.setSelectedWallet("alpha_wallet", "sqlite");

    // FakeWalletLoader::loadWallet() defaults to returning an error, so
    // startWalletLoad must emit Loading synchronously and LoadError once the
    // worker completes.
    QTRY_COMPARE_WITH_TIMEOUT(load_state_spy.count(), 2, 5000);
    QCOMPARE(load_state_spy.at(0).at(0).toString(), QString{"alpha_wallet"});
    QCOMPARE(load_state_spy.at(0).at(1).toInt(),
             static_cast<int>(WalletListModel::LoadState::Loading));
    QCOMPARE(load_state_spy.at(0).at(2).toString(), QString{});

    QCOMPARE(load_state_spy.at(1).at(0).toString(), QString{"alpha_wallet"});
    QCOMPARE(load_state_spy.at(1).at(1).toInt(),
             static_cast<int>(WalletListModel::LoadState::LoadError));
    QVERIFY(!load_state_spy.at(1).at(2).toString().isEmpty());

    QVERIFY(load_error_spy.count() >= 1);
    QVERIFY(!controller.walletLoadInProgress());
}

void WalletQmlControllerTests::publishOpenWalletsInfoEmitsWalletInfoChangedForEachOpenWallet()
{
    FakeWallet::State alpha_state;
    FakeWallet::State beta_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    alpha_state.balance = 13900000000LL;
    beta_state.balance = 1;
    loader.get_wallets_fn = [&]() {
        std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
        wallets.emplace_back(std::make_unique<FakeWallet>("alpha_wallet", &alpha_state));
        wallets.emplace_back(std::make_unique<FakeWallet>("beta_wallet", &beta_state));
        return wallets;
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    controller.setSelectedWallet("alpha_wallet", "sqlite");
    controller.setSelectedWallet("beta_wallet", "sqlite");
    QSignalSpy info_spy(&controller, &WalletQmlController::walletInfoChanged);
    controller.publishOpenWalletsInfo();

    QCOMPARE(info_spy.count(), 2);
    QStringList names;
    names << info_spy.at(0).at(0).toString() << info_spy.at(1).at(0).toString();
    names.sort();
    QCOMPARE(names, QStringList({"alpha_wallet", "beta_wallet"}));
    const auto verify_raw_balances = [&info_spy]() {
        QCOMPARE(info_spy.count(), 2);
        for (const auto& args : info_spy) {
            QCOMPARE(args.at(1).metaType().id(), QMetaType::LongLong);
            QCOMPARE(args.at(1).toLongLong(), args.at(0).toString() == "alpha_wallet" ? 13900000000LL : 1LL);
        }
    };
    verify_raw_balances();
    controller.setSelectedWallet("alpha_wallet", "sqlite");
    controller.selectedWallet()->setDisplayUnit(3);
    controller.setSelectedWallet("beta_wallet", "sqlite");
    info_spy.clear();
    controller.publishOpenWalletsInfo();
    verify_raw_balances();
}

void WalletQmlControllerTests::walletNameAvailabilityErrorRejectsEmptyAndWhitespace()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QCOMPARE(controller.walletNameAvailabilityError(""), QString{"Enter a wallet name."});
    QCOMPARE(controller.walletNameAvailabilityError("   "), QString{"Enter a wallet name."});
    QCOMPARE(controller.walletNameAvailabilityError("\t\n"), QString{"Enter a wallet name."});
}

void WalletQmlControllerTests::walletNameAvailabilityErrorRejectsExistingNameWithSurroundingWhitespace()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.wallet_dir_entries = {{"alpha_wallet", "sqlite"}};
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QCOMPARE(controller.walletNameAvailabilityError("alpha_wallet"),
             QString{"A wallet with this name already exists"});
    QCOMPARE(controller.walletNameAvailabilityError("  alpha_wallet  "),
             QString{"A wallet with this name already exists"});
    QCOMPARE(controller.walletNameAvailabilityError("ALPHA_WALLET"),
             QString{"A wallet with this name already exists"});
}

void WalletQmlControllerTests::walletNameAvailabilityErrorReturnsEmptyForAvailableName()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    loader.wallet_dir_entries = {{"alpha_wallet", "sqlite"}};
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QCOMPARE(controller.walletNameAvailabilityError("brand_new_wallet"), QString{});
}

void WalletQmlControllerTests::openWalletLocationOpensWalletDirectory()
{
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    QTemporaryDir wallet_dir;
    QVERIFY(wallet_dir.isValid());
    QVERIFY(QDir{wallet_dir.path()}.mkpath("created_wallet"));
    loader.wallet_dir = wallet_dir.path().toStdString();
    loader.get_wallets_fn = [&]() {
        std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
        wallets.emplace_back(std::make_unique<FakeWallet>("created_wallet", &wallet_state));
        return wallets;
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QString opened_path;
    controller.setOpenLocalPathFnForTesting([&](const QString& path) {
        opened_path = path;
        return true;
    });

    QVERIFY(controller.openWalletLocation(controller.selectedWallet()));
    QCOMPARE(opened_path, QFileInfo{wallet_dir.filePath("created_wallet")}.absoluteFilePath());
    QVERIFY(controller.walletLocationOpenError().isEmpty());
}

void WalletQmlControllerTests::openWalletLocationReportsOpenFailure()
{
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    QTemporaryDir wallet_dir;
    QVERIFY(wallet_dir.isValid());
    QVERIFY(QDir{wallet_dir.path()}.mkpath("created_wallet"));
    loader.wallet_dir = wallet_dir.path().toStdString();
    loader.get_wallets_fn = [&]() {
        std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
        wallets.emplace_back(std::make_unique<FakeWallet>("created_wallet", &wallet_state));
        return wallets;
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    QString opened_path;
    controller.setOpenLocalPathFnForTesting([&](const QString& path) {
        opened_path = path;
        return false;
    });

    QVERIFY(!controller.openWalletLocation(controller.selectedWallet()));
    QCOMPARE(opened_path, QFileInfo{wallet_dir.filePath("created_wallet")}.absoluteFilePath());
    QCOMPARE(controller.walletLocationOpenError(), QString{"Could not open wallet file location."});
}

void WalletQmlControllerTests::openWalletLocationReportsMissingWalletPath()
{
    FakeWallet::State wallet_state;
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    FakeWalletLoader loader;
    QTemporaryDir wallet_dir;
    QVERIFY(wallet_dir.isValid());
    loader.wallet_dir = wallet_dir.path().toStdString();
    loader.get_wallets_fn = [&]() {
        std::vector<std::unique_ptr<interfaces::Wallet>> wallets;
        wallets.emplace_back(std::make_unique<FakeWallet>("missing_wallet", &wallet_state));
        return wallets;
    };
    ConfigureExpectedControllerInitialization(node, loader);

    DrainingWalletController controller(node);
    controller.initialize();

    bool opened{false};
    controller.setOpenLocalPathFnForTesting([&](const QString&) {
        opened = true;
        return true;
    });

    QVERIFY(!controller.openWalletLocation(controller.selectedWallet()));
    QVERIFY(!opened);
    QCOMPARE(controller.walletLocationOpenError(), QString{"Wallet file not found: %1"}.arg(QFileInfo{wallet_dir.filePath("missing_wallet")}.absoluteFilePath()));
}

void WalletQmlControllerTests::openWalletLocationReportsMissingWallet()
{
    StrictMockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    DrainingWalletController controller(node);

    QVERIFY(!controller.openWalletLocation(nullptr));
    QCOMPARE(controller.walletLocationOpenError(), QString{"No wallet file is available to view."});
}

#ifdef BITCOINQML_NO_TEST_MAIN
#include <test/qt_test_registry.h>
BITCOINQML_REGISTER_QT_TEST(WalletQmlControllerTests)
#else
QTEST_MAIN(WalletQmlControllerTests)
#endif

#include "test_walletqmlcontroller.moc"
