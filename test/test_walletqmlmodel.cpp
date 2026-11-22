// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <addresstype.h>
#include <chainparams.h>
#include <common/messages.h>
#include <common/signmessage.h>
#include <interfaces/handler.h>
#include <interfaces/chain.h>
#include <interfaces/wallet.h>
#include <key.h>
#include <key_io.h>
#include <outputtype.h>
#include <node/context.h>
#include <primitives/transaction.h>
#include <psbt.h>
#include <qml/models/activityfilterproxymodel.h>
#include <qml/models/transactionactivitymodel.h>
#include <qml/models/psbtqmlmodel.h>
#include <qml/models/receiverequesthistorymodel.h>
#include <qml/models/sendrecipient.h>
#include <qml/models/sendrecipientslistmodel.h>
#include <qml/models/walletqmlmodel.h>
#include <qml/models/walletqmlmodeltransaction.h>
#include <script/signingprovider.h>
#include <script/solver.h>
#include <test/mocks/mocknode.h>
#include <test/mocks/mockwallet.h>
#include <txmempool.h>
#include <wallet/coincontrol.h>
#include <wallet/types.h>

#include <QFile>
#include <QElapsedTimer>
#include <QLocale>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QVariantList>
#include <QVariantMap>
#include <QtTest/QtTest>

#include <algorithm>
#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {
std::unique_ptr<interfaces::Handler> MakeNoopHandler()
{
    return interfaces::MakeCleanupHandler([] {});
}

constexpr auto NON_P2PKH_ADDRESS{"bcrt1qqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqq3xueyj"};

constexpr auto FEE_ESTIMATE_TIMEOUT_MS{3'000};
constexpr auto FEE_ESTIMATE_DEBOUNCE_MS{250};
const auto VALID_MAINNET_ADDRESS = QStringLiteral("1BoatSLRHtKNngkdXEeobR76b53LETtpyT");
const auto VALID_MAINNET_P2SH_ADDRESS = QStringLiteral("3J98t1WpEZ73CNmQviecrnyiWrnqRhWNLy");
const auto VALID_REGTEST_ADDRESS = QStringLiteral("bcrt1qdavt4j2sd7dlhqsavtnfxvzppw6k7qy97tmnu9");

class ChainSelectionGuard
{
public:
    explicit ChainSelectionGuard(const ChainType chain_type)
        : m_previous_chain_type{Params().GetChainType()}
    {
        SelectParams(chain_type);
    }

    ~ChainSelectionGuard()
    {
        SelectParams(m_previous_chain_type);
    }

private:
    ChainType m_previous_chain_type;
};

struct FeeEstimateCall {
    unsigned int target;
    bool sign;
    bool selected_inputs;
    std::optional<CAmount> fee_rate;
    size_t recipient_count;
};

struct SelectedCoinEstimateCall {
    unsigned int target;
    bool sign;
    bool expected_coin_selected;
    bool allow_other_inputs;
    size_t selected_count;
};

template <typename T>
class ThreadSafeCallLog
{
public:
    void Append(T call)
    {
        std::lock_guard<std::mutex> lock{m_mutex};
        m_calls.push_back(std::move(call));
    }

    size_t Size() const
    {
        std::lock_guard<std::mutex> lock{m_mutex};
        return m_calls.size();
    }

    std::vector<T> Snapshot() const
    {
        std::lock_guard<std::mutex> lock{m_mutex};
        return m_calls;
    }

private:
    mutable std::mutex m_mutex;
    std::vector<T> m_calls;
};

void CompareFeeEstimateCalls(const std::vector<FeeEstimateCall>& actual, const std::vector<FeeEstimateCall>& expected)
{
    QCOMPARE(actual.size(), expected.size());
    for (size_t index{0}; index < std::min(actual.size(), expected.size()); ++index) {
        QCOMPARE(actual[index].target, expected[index].target);
        QCOMPARE(actual[index].sign, expected[index].sign);
        QCOMPARE(actual[index].selected_inputs, expected[index].selected_inputs);
        QCOMPARE(actual[index].fee_rate.has_value(), expected[index].fee_rate.has_value());
        if (actual[index].fee_rate && expected[index].fee_rate) {
            QCOMPARE(*actual[index].fee_rate, *expected[index].fee_rate);
        }
        QCOMPARE(actual[index].recipient_count, expected[index].recipient_count);
    }
}

template <typename Wallet>
struct WalletModelHarness {
    Wallet* wallet;
    std::unique_ptr<WalletQmlModel> model;
    ~WalletModelHarness()
    {
        if (!model) return;
        const auto executor = model->backendExecutor();
        model->beginShutdown();
        if (!QTest::qWaitFor([&] { return executor->isDrained(); })) qFatal("Wallet queue did not drain");
    }
};

class ReviewMockWallet : public MockWallet
{
public:
    explicit ReviewMockWallet(wallet::CWallet* raw_wallet = nullptr) : m_raw_wallet{raw_wallet} {}
    wallet::CWallet* wallet() override { return m_raw_wallet; }
    util::Result<wallet::CreatedTransactionResult> createTransaction(const std::vector<wallet::CRecipient>& recipients,
        const wallet::CCoinControl& coin_control, bool sign, std::optional<unsigned int> change_pos) override
    {
        auto result = MockWallet::createTransaction(recipients, coin_control, sign, change_pos);
        if (!result) return result;
        const bool missing_outputs = result->tx->vout.empty();
        const bool missing_scripts = result->tx->vout.size() == recipients.size()
            && std::all_of(result->tx->vout.begin(), result->tx->vout.end(), [](const CTxOut& output) {
                return output.scriptPubKey.empty();
            });
        if (missing_outputs || missing_scripts) {
            CMutableTransaction completed{*result->tx};
            for (size_t i = 0; i < recipients.size(); ++i) {
                const CScript script{GetScriptForDestination(recipients[i].dest)};
                if (missing_outputs) completed.vout.emplace_back(recipients[i].nAmount, script);
                else completed.vout[i].scriptPubKey = script;
            }
            result->tx = MakeTransactionRef(std::move(completed));
        }
        return result;
    }
private:
    wallet::CWallet* m_raw_wallet;
};

WalletModelHarness<MockWallet> MakeWalletModel(interfaces::Node* node = nullptr, wallet::CWallet* raw_wallet = nullptr)
{
    auto wallet = std::make_unique<ReviewMockWallet>(raw_wallet);
    MockWallet* const wallet_view{wallet.get()};

    wallet_view->get_wallet_txs_fn = [] { return std::set<interfaces::WalletTx>{}; };
    wallet_view->list_coins_fn = [] { return interfaces::Wallet::CoinsList{}; };
    wallet_view->get_balance_fn = [] { return 10 * COIN; };
    wallet_view->get_available_balance_fn = [](const wallet::CCoinControl&) { return 10 * COIN; };
    wallet_view->get_required_fee_fn = [](unsigned int) { return 1000; };
    wallet_view->get_default_address_type_fn = [] { return OutputType::BECH32; };
    wallet_view->handle_transaction_changed_fn = [](interfaces::Wallet::TransactionChangedFn) {
        return std::unique_ptr<interfaces::Handler>{};
    };
    wallet_view->get_new_destination_fn = [](OutputType, const std::string&) {
        return DecodeDestination(VALID_MAINNET_ADDRESS.toStdString());
    };

    auto model = std::make_unique<WalletQmlModel>(std::move(wallet), node);
    if (!QTest::qWaitFor([&] { return model->walletStateReady() && !model->receiveRequestReconciliationPending(); })) {
        qFatal("The initial wallet snapshot did not finish");
    }
    return {wallet_view, std::move(model)};
}

// A command return value only reports dispatch. Assert its eventual result.
bool CompleteReceive(WalletQmlModel& model, bool accepted)
{
    if (!accepted) return false;
    if (!model.receiveOperationPending()) return true;
    QSignalSpy finished{&model, &WalletQmlModel::receiveOperationFinished};
    if (!QTest::qWaitFor([&] { return !model.receiveOperationPending(); })) return false;
    if (finished.isEmpty()) return false;
    const bool success = finished.last().at(1).toBool();
    if (!QTest::qWaitFor([&] { return !model.receiveRequestReconciliationPending(); })) return false;
    return success;
}

bool CompleteSigning(SignVerifyMessageModel& model, bool accepted)
{
    if (!accepted) return false;
    if (!QTest::qWaitFor([&] { return !model.signingPending(); })) return false;
    if (auto* wallet = qobject_cast<WalletQmlModel*>(model.parent())) {
        if (!QTest::qWaitFor([&] { return !wallet->receiveRequestReconciliationPending(); })) return false;
    }
    return model.signingError().isEmpty();
}

bool CompleteVerification(SignVerifyMessageModel& model, bool accepted)
{
    return accepted && QTest::qWaitFor([&] { return !model.verificationPending(); }) && model.verificationValid();
}

void SetValidRecipient(WalletQmlModel& model,
                       const QString& address = VALID_MAINNET_ADDRESS)
{
    auto* recipient = model.sendRecipientList()->currentRecipient();
    QVERIFY(recipient != nullptr);

    recipient->address()->setAddress(address, 0);
    recipient->amount()->setSatoshi(50'000);

    QVERIFY2(recipient->isValid(), "Recipient must be valid before scheduling fee estimates");
}

class FakePasswordWallet : public StubWallet
{
private:
    std::mutex m_transaction_mutex;
    std::function<std::set<interfaces::WalletTx>()> m_get_wallet_txs_fn;
    std::map<Txid, interfaces::WalletTxStatus> m_transaction_statuses;
    std::map<Txid, bool> m_transaction_in_mempool;
    std::map<Txid, interfaces::WalletTx> m_transaction_details;

public:
    bool tryGetBalances(interfaces::WalletBalances&, uint256& block) override { block = uint256{}; return true; }
    void setWalletTxsFn(std::function<std::set<interfaces::WalletTx>()> fn)
    {
        std::lock_guard lock{m_transaction_mutex};
        m_get_wallet_txs_fn = std::move(fn);
    }
    std::set<interfaces::WalletTx> getWalletTxs() override
    {
        std::function<std::set<interfaces::WalletTx>()> callback_snapshot;
        {
            std::lock_guard lock{m_transaction_mutex};
            callback_snapshot = m_get_wallet_txs_fn;
            if (!callback_snapshot) {
                std::set<interfaces::WalletTx> result;
                for (const auto& [txid, transaction] : m_transaction_details) result.insert(transaction);
                return result;
            }
        }
        return callback_snapshot();
    }
    void setTransactionDetails(const interfaces::WalletTx& tx)
    {
        std::lock_guard lock{m_transaction_mutex};
        m_transaction_details[tx.tx->GetHash()] = tx;
    }
    void setTransactionInMempool(const Txid& txid, bool in_mempool)
    {
        std::lock_guard lock{m_transaction_mutex};
        m_transaction_in_mempool[txid] = in_mempool;
    }
    void setTransactionDepth(const Txid& txid, int depth)
    {
        std::lock_guard lock{m_transaction_mutex};
        m_transaction_statuses[txid].depth_in_main_chain = depth;
    }
    void setTransactionAbandoned(const Txid& txid, bool abandoned)
    {
        std::lock_guard lock{m_transaction_mutex};
        m_transaction_statuses[txid].is_abandoned = abandoned;
    }
    TransactionChangedFn transaction_changed_fn;
    interfaces::WalletTx getWalletTx(const Txid& txid) override
    {
        std::lock_guard lock{m_transaction_mutex};
        const auto it = m_transaction_details.find(txid);
        return it == m_transaction_details.end() ? interfaces::WalletTx{} : it->second;
    }
    interfaces::WalletTx getWalletTxDetails(const Txid& txid, interfaces::WalletTxStatus& status,
                                            std::vector<std::string>&, std::vector<std::string>&, bool& in_mempool, int&) override
    {
        std::lock_guard lock{m_transaction_mutex};
        status = m_transaction_statuses[txid];
        in_mempool = m_transaction_in_mempool.contains(txid) ? m_transaction_in_mempool[txid] : true;
        const auto it = m_transaction_details.find(txid);
        return it == m_transaction_details.end() ? interfaces::WalletTx{} : it->second;
    }

    bool encrypted{true};
    bool locked{true};
    bool private_keys_disabled{false};
    bool external_signer{false};
    bool taproot_enabled{true};
    OutputType default_address_type{OutputType::BECH32};
    CAmount balance{50'000};
    int encrypt_calls{0};
    int change_passphrase_calls{0};
    int backup_calls{0};
    std::string last_backup_path;
    std::vector<std::pair<std::string, std::string>> changed_passphrases;
    int unlock_calls{0};
    int lock_calls{0};
    int commit_calls{0};
    int create_bump_calls{0};
    int sign_bump_calls{0};
    int commit_bump_calls{0};
    int get_new_destination_calls{0};
    int set_address_receive_request_calls{0};
    std::vector<std::string> unlock_passphrases;
    std::vector<OutputType> new_destination_types;
    std::vector<std::string> new_destination_labels;
    std::vector<interfaces::WalletAddress> wallet_addresses;
    std::vector<std::string> receive_request_ids;
    std::vector<bool> create_transaction_sign_args;
    std::vector<bool> fill_psbt_sign_args;
    bool get_address_result{true};
    std::string get_address_label;
    std::string last_set_address_book_label;
    int set_address_book_calls{0};
    int sign_message_calls{0};
    std::string last_signed_message;
    bool can_bump_transaction{true};
    bool sign_bump_result{true};
    bool commit_bump_result{true};

    std::function<util::Result<CTransactionRef>(const std::vector<wallet::CRecipient>&,
                                                const wallet::CCoinControl&,
                                                bool,
                                                int&,
                                                CAmount&)>
        create_transaction_fn = [](const std::vector<wallet::CRecipient>&,
                                   const wallet::CCoinControl&,
                                   bool,
                                   int& change_pos,
                                   CAmount& fee) {
            change_pos = -1;
            fee = 250;
            return MakeTransactionRef(CMutableTransaction{});
        };
    std::function<util::Expected<void, wallet::WalletError>(const SecureString&)> unlock_fn = [this](const SecureString& passphrase) -> util::Expected<void, wallet::WalletError> {
        ++unlock_calls;
        unlock_passphrases.emplace_back(passphrase.begin(), passphrase.end());
        locked = false;
        return {};
    };
    std::function<util::Result<CTxDestination>(OutputType, const std::string&)> get_new_destination_fn = [this](OutputType type, const std::string& label) -> util::Result<CTxDestination> {
        ++get_new_destination_calls;
        new_destination_types.push_back(type);
        new_destination_labels.push_back(label);
        return DecodeDestination(VALID_MAINNET_ADDRESS.toStdString());
    };
    std::function<std::optional<common::PSBTError>(const common::PSBTFillOptions&,
                                                   size_t*,
                                                   PartiallySignedTransaction&,
                                                   bool&)>
        fill_psbt_fn = [this](const common::PSBTFillOptions& options,
                              size_t*,
                              PartiallySignedTransaction&,
                              bool& complete) {
            fill_psbt_sign_args.push_back(options.sign);
            complete = options.sign;
            return std::nullopt;
        };
    std::set<Txid> known_txids;
    std::function<bool(const CTxIn&)> txin_is_mine_fn = [](const CTxIn&) {
        return false;
    };
    std::function<bool(const CTxOut&)> txout_is_mine_fn = [](const CTxOut&) {
        return false;
    };
    std::function<SigningResult(const std::string&, const PKHash&, std::string&)>
        sign_message_fn = [this](const std::string& message, const PKHash&, std::string& signature) {
            ++sign_message_calls;
            last_signed_message = message;
            signature = "fake-signature";
            return SigningResult::OK;
        };

    bool encryptWallet(const SecureString& passphrase) override
    {
        ++encrypt_calls;
        encrypted = true;
        locked = true;
        unlock_passphrases.emplace_back(passphrase.begin(), passphrase.end());
        return !passphrase.empty();
    }
    bool isCrypted() override { return encrypted; }
    bool lock() override
    {
        ++lock_calls;
        locked = true;
        return true;
    }
    util::Expected<void, wallet::WalletError> unlock(const SecureString& wallet_passphrase) override { return unlock_fn(wallet_passphrase); }
    bool isLocked() override { return locked; }
    util::Result<CTxDestination> getNewDestination(const OutputType type, const std::string& label) override
    {
        return get_new_destination_fn(type, label);
    }
    util::Expected<void, wallet::WalletError> changeWalletPassphrase(const SecureString& old_passphrase, const SecureString& new_passphrase) override
    {
        ++change_passphrase_calls;
        changed_passphrases.emplace_back(
            std::string(old_passphrase.begin(), old_passphrase.end()),
            std::string(new_passphrase.begin(), new_passphrase.end()));
        if (!old_passphrase.empty() && !new_passphrase.empty() && old_passphrase == SecureString{"secret"}) {
            return {};
        }
        return util::Unexpected{wallet::WalletError{wallet::WalletErrorCode::PassphraseIncorrect, Untranslated("not implemented")}};
    }
    void abortRescan() override {}
    bool backupWallet(const std::string& path) override
    {
        ++backup_calls;
        last_backup_path = path;
        return !path.empty();
    }
    std::string getWalletName() override { return "fake-wallet"; }
    bool getPubKey(const CScript&, const CKeyID&, CPubKey&) override { return false; }
    SigningResult signMessage(const std::string& message, const PKHash& pkhash, std::string& signature) override
    {
        return sign_message_fn(message, pkhash, signature);
    }
    bool isSpendable(const CTxDestination&) override { return false; }
    bool setAddressBook(const CTxDestination&, const std::string& name, const std::optional<wallet::AddressPurpose>&) override
    {
        last_set_address_book_label = name;
        get_address_label = name;
        ++set_address_book_calls;
        return true;
    }
    bool delAddressBook(const CTxDestination&) override { return true; }
    bool getAddress(const CTxDestination&, std::string* name, wallet::AddressPurpose* purpose) override
    {
        if (purpose) *purpose = wallet::AddressPurpose::RECEIVE;
        if (name) {
            *name = get_address_label;
        }
        return get_address_result;
    }
    std::vector<interfaces::WalletAddress> getAddresses() override {
        auto result = wallet_addresses;
        const auto destination = DecodeDestination(VALID_MAINNET_ADDRESS.toStdString());
        if (get_address_result && std::none_of(result.begin(), result.end(), [&](const auto& item) { return item.dest == destination; })) {
            result.emplace_back(destination, true, wallet::AddressPurpose::RECEIVE, get_address_label);
        }
        return result;
    }
    std::map<std::string, std::string> saved_receive_requests;
    std::vector<std::string> getAddressReceiveRequests() override
    {
        std::vector<std::string> requests;
        for (const auto& [id, blob] : saved_receive_requests) requests.push_back(blob);
        return requests;
    }
    bool setAddressReceiveRequest(const CTxDestination&, const std::string& id, const std::string& blob) override
    {
        ++set_address_receive_request_calls;
        receive_request_ids.push_back(id);
        if (set_address_receive_request_result) {
            if (blob.empty()) saved_receive_requests.erase(id);
            else saved_receive_requests[id] = blob;
        }
        return set_address_receive_request_result;
    }
    bool set_address_receive_request_result{true};
    util::Result<void> displayAddress(const CTxDestination&) override { return {}; }
    bool lockCoin(const COutPoint&, const bool) override { return true; }
    bool unlockCoin(const COutPoint&) override { return true; }
    bool isLockedCoin(const COutPoint&) override { return false; }
    void listLockedCoins(std::vector<COutPoint>& outputs) override { outputs.clear(); }
    util::Result<wallet::CreatedTransactionResult> createTransaction(const std::vector<wallet::CRecipient>& recipients,
                                                    const wallet::CCoinControl& coin_control,
                                                    bool sign,
                                                    std::optional<unsigned int>) override
    {
        create_transaction_sign_args.push_back(sign);
        int change_pos{-1};
        CAmount fee{0};
        auto result = create_transaction_fn(recipients, coin_control, sign, change_pos, fee);
        if (!result) {
            return util::Error{util::ErrorString(result)};
        }
        // Test callbacks often omit output scripts when they only exercise fee
        // or signing behavior. Supply the requested destinations so review can
        // verify its snapshot against a transaction-shaped result.
        CTransactionRef transaction{*result};
        const bool missing_outputs = transaction->vout.empty();
        const bool missing_scripts = transaction->vout.size() == recipients.size()
            && std::all_of(transaction->vout.begin(), transaction->vout.end(), [](const CTxOut& output) {
                return output.scriptPubKey.empty();
            });
        if (missing_outputs || missing_scripts) {
            CMutableTransaction completed{*transaction};
            for (size_t i = 0; i < recipients.size(); ++i) {
                const CScript script{GetScriptForDestination(recipients[i].dest)};
                if (missing_outputs) completed.vout.emplace_back(recipients[i].nAmount, script);
                else completed.vout[i].scriptPubKey = script;
            }
            transaction = MakeTransactionRef(std::move(completed));
        }
        return wallet::CreatedTransactionResult{
            transaction,
            fee,
            change_pos >= 0 ? std::optional<unsigned int>{static_cast<unsigned int>(change_pos)} : std::nullopt,
            FeeReason::FEE_RATE_ESTIMATOR};
    }
    void commitTransaction(CTransactionRef, const std::vector<std::string>&) override
    {
        ++commit_calls;
    }
    bool transactionCanBeBumped(const Txid&) override { return can_bump_transaction; }
    bool createBumpTransaction(const Txid& txid,
                               const wallet::CCoinControl&,
                               std::vector<bilingual_str>&,
                               CAmount& old_fee,
                               CAmount& new_fee,
                               CMutableTransaction& mtx) override
    {
        ++create_bump_calls;
        old_fee = 100;
        new_fee = 200;
        mtx.vin.emplace_back(COutPoint{txid, 0});
        return true;
    }
    bool signBumpTransaction(CMutableTransaction&) override
    {
        ++sign_bump_calls;
        return sign_bump_result;
    }
    bool commitBumpTransaction(const Txid&, CMutableTransaction&&, std::vector<bilingual_str>&, Txid& bumped_txid) override
    {
        ++commit_bump_calls;
        bumped_txid = Txid::FromUint256(uint256::ONE);
        return commit_bump_result;
    }
    std::optional<common::PSBTError> fillPSBT(const common::PSBTFillOptions& options,
                                              size_t* n_signed,
                                              PartiallySignedTransaction& psbtx,
                                              bool& complete) override
    {
        return fill_psbt_fn(options, n_signed, psbtx, complete);
    }
    CAmount getBalance() override { return balance; }
    CAmount getAvailableBalance(const wallet::CCoinControl&) override { return balance; }
    bool txinIsMine(const CTxIn& txin) override { return txin_is_mine_fn(txin); }
    bool txoutIsMine(const CTxOut& txout) override { return txout_is_mine_fn(txout); }
    bool tryGetTxStatus(const Txid& txid, interfaces::WalletTxStatus&, int&, int64_t&) override
    {
        return known_txids.contains(txid);
    }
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
    bool taprootEnabled() override { return taproot_enabled; }
    bool hasExternalSigner() override { return external_signer; }
    OutputType getDefaultAddressType() override { return default_address_type; }
    CAmount getMaxTxFee() override { return COIN; }
    void remove() override {}
    std::unique_ptr<interfaces::Handler> handleUnload(UnloadFn) override { return MakeNoopHandler(); }
    std::unique_ptr<interfaces::Handler> handleShowProgress(ShowProgressFn) override { return MakeNoopHandler(); }
    std::unique_ptr<interfaces::Handler> handleStatusChanged(StatusChangedFn) override { return MakeNoopHandler(); }
    std::unique_ptr<interfaces::Handler> handleAddressBookChanged(AddressBookChangedFn) override { return MakeNoopHandler(); }
    std::unique_ptr<interfaces::Handler> handleTransactionChanged(TransactionChangedFn fn) override
    {
        transaction_changed_fn = std::move(fn);
        return MakeNoopHandler();
    }
    std::unique_ptr<interfaces::Handler> handleCanGetAddressesChanged(CanGetAddressesChangedFn) override { return MakeNoopHandler(); }
};

template <typename Wallet = FakePasswordWallet>
WalletModelHarness<Wallet> MakePasswordWalletModel(interfaces::Node* node = nullptr)
{
    auto wallet = std::make_unique<Wallet>();
    Wallet* const wallet_view{wallet.get()};
    auto model = std::make_unique<WalletQmlModel>(std::move(wallet), node);
    if (!QTest::qWaitFor([&] { return model->walletStateReady() && !model->receiveRequestReconciliationPending(); })) {
        qFatal("The initial wallet snapshot did not finish");
    }
    return {wallet_view, std::move(model)};
}

// Include the input and output metadata consumed by the activity models,
// even when a test only asserts payment-request reconciliation.
interfaces::WalletTx MakeIncomingPayment(CMutableTransaction tx, std::vector<bool> owned_outputs)
{
    if (tx.vin.empty()) tx.vin.emplace_back(COutPoint{Txid::FromUint256(uint256::ONE), 0});
    interfaces::WalletTx payment{};
    payment.tx = MakeTransactionRef(std::move(tx));
    payment.txin_is_mine.resize(payment.tx->vin.size(), false);
    payment.txout_is_mine = std::move(owned_outputs);
    payment.txout_is_change.resize(payment.tx->vout.size(), false);
    payment.txout_address.resize(payment.tx->vout.size());
    payment.txout_address_is_mine.resize(payment.tx->vout.size(), false);
    for (size_t i{0}; i < payment.tx->vout.size(); ++i) {
        const auto& output = payment.tx->vout[i];
        const bool has_address = ExtractDestination(output.scriptPubKey, payment.txout_address[i]);
        if (payment.txout_is_mine.at(i)) {
            payment.credit += output.nValue;
            payment.txout_address_is_mine[i] = has_address;
        }
    }
    return payment;
}

void SetPasswordRecipient(WalletQmlModel& model, qint64 satoshis)
{
    auto* recipient = model.sendRecipientList()->currentRecipient();
    QVERIFY(recipient != nullptr);

    recipient->address()->setAddress(VALID_MAINNET_ADDRESS, 0);
    recipient->amount()->setSatoshi(satoshis);

    QVERIFY2(recipient->isValid(), "Recipient must be valid before preparing a transaction");
}

PartiallySignedTransaction MakeReviewPsbt()
{
    CMutableTransaction previous_tx;
    previous_tx.vin.emplace_back(COutPoint{Txid::FromUint256(uint256::ONE), 0});
    previous_tx.vout.emplace_back(2'000, CScript{} << OP_DROP << OP_TRUE);
    const CTransactionRef previous{MakeTransactionRef(previous_tx)};

    CMutableTransaction tx;
    tx.vin.emplace_back(COutPoint{previous->GetHash(), 0});
    tx.vout.emplace_back(1'500, GetScriptForDestination(DecodeDestination(VALID_MAINNET_ADDRESS.toStdString())));

    PartiallySignedTransaction psbt{tx, /*version=*/2};
    psbt.inputs[0].non_witness_utxo = previous;
    return psbt;
}

CMutableTransaction UnsignedTx(const PartiallySignedTransaction& psbt)
{
    return *psbt.GetUnsignedTx();
}

COutPoint FirstInputPrevout(const PartiallySignedTransaction& psbt)
{
    return UnsignedTx(psbt).vin[0].prevout;
}

void CompleteReviewPsbt(PartiallySignedTransaction& psbt)
{
    psbt.inputs[0].final_script_sig = CScript{} << std::vector<unsigned char>{};
}

QString WritePsbt(const PartiallySignedTransaction& psbt, const QTemporaryDir& temp_dir, const QString& name)
{
    const QString path{temp_dir.filePath(name)};
    if (!PsbtQmlModel::SavePsbtToFile(psbt, path).isEmpty()) {
        return {};
    }
    return path;
}
} // namespace

class WalletQmlModelTests : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<ECC_Context> m_ecc_context;

private Q_SLOTS:
    void initTestCase();
    void snapshotsKeepGuiResponsiveAndCoalesceInvalidations();
    void backendHandlesRetireOffGui_data();
    void backendHandlesRetireOffGui();
    void receiveCompletionDoesNotOverwriteNewDraft();
    void receiveSaveRetiresAddressAfterDraftChanges_data();
    void receiveSaveRetiresAddressAfterDraftChanges();
    void receiveSaveSurvivesRefreshFailure();
    void receiveRemoveSurvivesRefreshFailure();
    void restoredReceivingPreferenceSkipsSavedRequest();
    void processedBlockRefreshesBalanceWithoutTransactionNotification();
    void capabilitiesRefreshAfterDescriptorImport();
    void unloadIsConnectedBeforeBackgroundSubscriptions();
    void signingRunsOffGuiAndDiscardsClearedResult();
    void shutdownDeliversPendingWalletResults();
    void supersededFeeEstimateDoesNotRun();
    void shutdownDeliversPendingMessageVerification();
    void receiveCommandsReadWalletTwice();
    void sendBalanceReadsCachedState();
    void externalCoinLockRefreshesAvailableBalance();
    void evictedTransactionRefreshesAvailableBalance();
    void sendWaitsForPendingCoinLock();
    void unencryptedWalletIgnoresTheUnlockSession();
    void ownNotificationsDoNotRereadTheWallet();
    void failedReadsRetryWithDelay();
    void recoveredSnapshotEndsTheRetryDelay();
    void untouchedPrefilledNoteFollowsLaterLabel();
    void editedPrefilledNoteStillUpdatesLabel();
    void prefilledNoteKeepsLabelChangedBeforeSnapshot();
    void prefilledNoteWaitsForPendingSave();
    void requestTooLongForQrIsNotEncodable();
    void sendDoesNotRelyOnAnotherTemporaryUnlock();
    void signingWaitsForTheUnlockSession();
    void passwordChangeWaitsForTheUnlockSession();
    void rejectedAddressRequestKeepsReceiveDraft();
    void cleanupTestCase();
    void feeTargetIndex_mapsStandardTargets();
    void customFeeRateUpdatesEstimatedTarget();
    void maximumKeepsAmountWhenValidAddressCannotBeEstimated() {
        auto [wallet, model] = MakeWalletModel();
        SetValidRecipient(*model);
        const COutPoint selected{Txid{}, 1};
        model->selectCoin(selected);
        // With a valid address, preserve the existing amount if no sendall
        // estimate can be made. Gross prefilling is only for an empty address.
        model->useMaximum();
        QTRY_VERIFY_WITH_TIMEOUT(!model->feeEstimatePending(), FEE_ESTIMATE_TIMEOUT_MS);
        QCOMPARE(model->sendRecipientList()->currentRecipient()->cAmount(), CAmount{50'000});
        QCOMPARE(model->estimatedFeeSatoshi(), -1);
        QVERIFY(model->isSelectedCoin(selected));
    }
    void unchangedSnapshotKeepsFeePreview() {
        auto [wallet, model] = MakeWalletModel();
        std::atomic<CAmount> available{100'000};
        wallet->get_available_balance_fn = [&](const wallet::CCoinControl&) { return available.load(); };
        model->requestWalletStateRefresh();
        QTRY_VERIFY(!model->receiveRequestReconciliationPending());
        SetValidRecipient(*model);
        QTRY_VERIFY_WITH_TIMEOUT(!model->feeEstimatePending(), FEE_ESTIMATE_TIMEOUT_MS);
        QSignalSpy pending{model.get(), &WalletQmlModel::feeEstimatePendingChanged};
        // Like a snapshot after a label or Receive command, this one leaves the spendable coins unchanged.
        model->requestWalletStateRefresh();
        QTRY_VERIFY(!model->receiveRequestReconciliationPending());
        QCOMPARE(pending.size(), 0);

        available = 200'000;
        model->requestWalletStateRefresh();
        QTRY_VERIFY(pending.size() > 0);
    }
    void previewExposesFeeInputCountAndTotalDebit() {
        auto [wallet, model] = MakeWalletModel();
        SetValidRecipient(*model);
        wallet->create_transaction_fn = [](const std::vector<wallet::CRecipient>&, const wallet::CCoinControl&, bool, int& change_pos, CAmount& fee) -> util::Result<CTransactionRef> {
            CMutableTransaction tx;
            tx.vin.resize(2);
            fee = 300;
            change_pos = -1;
            return MakeTransactionRef(tx);
        };
        model->setCustomFeeEnabled(true);
        model->setCustomFeeRate("2.5");
        model->scheduleFeeEstimates();
        QTRY_COMPARE_WITH_TIMEOUT(model->estimatedFeeSatoshi(), 300, FEE_ESTIMATE_TIMEOUT_MS);
        QCOMPARE(model->estimatedInputCount(), 2);
        QCOMPARE(model->estimatedFeeRate(), QString("2.5"));
        QCOMPARE(model->sendTotalSatoshi(), 50'300);
    }
    void estimatedFeeForTarget_returnsEmptyWhenUnavailable();
    void scheduleFeeEstimates_populatesFormattedEstimates();
    void scheduleFeeEstimates_fallsBackWhenNetworkFeeEstimatesUnavailable();
    void scheduleFeeEstimates_usesStaticRegtestFeeOverride();
    void customFeeRateValid_data();
    void customFeeRateValid();
    void customFeeRateRespectsRelayMinimum_data();
    void customFeeRateRespectsRelayMinimum();
    void scheduleFeeEstimates_usesCustomFeeRateWhenEnabled_data();
    void scheduleFeeEstimates_usesCustomFeeRateWhenEnabled();
    void scheduleFeeEstimates_neverUsesSubtractFeeFallback();
    void sendAmountExhaustsBalance_requiresFeeBuffer();
    void sendAmountExhaustsBalance_usesCoinControlAvailableBalance();
    void scheduleFeeEstimates_usesDummyPreviewChangeDestination();
    void prepareTransaction_usesStaticRegtestFeeOverride();
    void prepareTransaction_usesCustomFeeRateWithoutRegtestOverride_data();
    void prepareTransaction_usesCustomFeeRateWithoutRegtestOverride();
    void prepareTransaction_neverSubtractsFeeFromRecipient();
    void walletQmlModelTransaction_reassignAmounts_excludesChangeOutput();
    void scheduleFeeEstimates_usesSelectedCoinsInCoinControl();
    void prepareTransaction_disallowsOtherInputsWhenCoinsSelected();
    void scheduleFeeEstimates_debouncesRapidRestarts();
    void scheduleFeeEstimates_invalidatesStalePreviewState();
    void transactionChangedEmitsBalanceChanged();
    void setCurrentPaymentRequestAddressUsesAddressListLabel();
    void commitPaymentRequestUsesSelectedAddressType();
    void updateChangesUnpaidPaymentRequestAmount();
    void emptyPaymentRequestCanRemoveSavedPrivateNote_data();
    void emptyPaymentRequestCanRemoveSavedPrivateNote();
    void paymentArrivalLocksRequestAndPreservesNote();
    void unsavedPaymentStatusIsAWarning();
    void paymentDuringSaveStaysReceived();
    void paymentRequestTracksActualReceivedAmount();
    void unchangedUnconfirmedPaymentDoesNotRebuildWallet();
    void replacementNotificationRechecksReceiverOriginal();
    void cancelledPaymentWithoutNotificationClearsReceivedAmount();
    void reconciliationBatchesActivityRebuilds();
    void openingRequestRemainsResponsiveDuringLargeHistoryScan();
    void requestDetailEditsPreserveReceiveDraft();
    void setCurrentPaymentRequestAddressEditsExistingRequest();
    void usePaymentRequestAsTemplatePreservesAddressType();
    void commitPaymentRequestOnLockedWalletSignalsNeedsUnlock();
    void commitPaymentRequestWithPassphraseUnlocksRetriesAndRelocks();
    void commitPaymentRequestWithPassphraseWrongPasswordSurfacesError();
    void availableReceiveAddressTypesHideUnavailableTaproot();
    void receiveAddressTypeDefaultPersistsPerWallet();
    void receivingAddressIsStableUntilRotatedOrPaid();
    void receivingAddressCreationAndRequestPersistenceAreSeparate_data();
    void receivingAddressCreationAndRequestPersistenceAreSeparate();
    void removeReceiveRequestRemovesPendingActivityRow();
    void editedReceiveRequestNameShownInActivityMetadata();
    void editedRequestSyncsAddressBookLabel();
    void requestSaveLeavesUneditedAddressBookLabelAlone();
    void amountOnlyRequestEditPreservesAddressBookLabel();
    void editedAddressBookLabelSyncsRequestNote();
    void requestSaveLeavesSiblingRequestNotesAlone();
    void labelSyncSkipsInMemoryUpdateWhenPersistFails();
    void editedAddressBookLabelUpdatesHeldRequestObjects();
    void prepareTransactionOnLockedWalletRequiresPassword();
    void prepareTransactionWithPrivateKeysDisabledDoesNotRequirePassword();
    void sendRecipientRejectsDustAmount();
    void sendRecipientUsesNodeDustRelayFee();
    void prepareTransactionRejectsDuplicateRecipientsBeforeUnlock();
    void prepareTransactionWithPassphraseForwardsUtf8Bytes();
    void prepareTransactionWithPassphraseRelocksWhenRecipientsInvalid();
    void prepareTransactionWithPassphraseRequiresCompleteMultiRecipient();
    void prepareTransactionWithPassphraseRelocksWhenCustomFeeInvalid();
    void prepareTransactionWithPassphraseReportsCreateErrorAndRelocks();
    void sendTransactionCommitsPreparedTransactionWithoutUnlockingAgain();
    void sendTransactionClearsSelectedCoins();
    void clearingRecipientsClearsSelectedCoins();
    void saveCurrentTransactionAsPsbt_savesUnsignedPreparedTransaction();
    void importPsbtFromFile_opensOwnedUnsignedPsbtWithoutSigning();
    void importPsbtFromFile_opensWatchOnlyUnsignedPsbtForReviewOnly();
    void saveCurrentTransactionAsPsbt_preservesImportedMetadata();
    void saveReviewOnlyPsbt_preservesOriginalWithoutDerivationMetadata();
    void discardCurrentTransaction_clearsReviewState();
    void sendImportedPsbtWithPassphraseSignsOnceAndRelocks();
    void externalSignerApprovalSignsImportedPsbtOnlyOnce();
    void externalSignerApprovalKeepsIncompleteSignedPsbt();
    void importPsbtFromFile_opensForeignUnsignedPsbtForReviewOnly();
    void importPsbtFromFile_broadcastsCompleteForeignMultisigPsbt();
    void saveCompleteBroadcastableImportedPsbt_preservesOriginalPsbt();
    void importPsbtFromFile_skipsZeroValueOpReturnOutputs();
    void importPsbtFromFile_opensUnsignedMultisigPsbtForReviewOnly();
    void importPsbtFromFile_blocksBroadcastWhenFeeIsInvalid();
    void importPsbtFromFile_returnsTransactionAlreadyKnownWhenTxIsInWallet();
    void sendTransactionWithPrivateKeysDisabledDoesNotCommit();
    void bumpTransactionOnLockedWalletRequiresPassword();
    void bumpTransactionWithPassphraseUnlocksCommitsAndRelocks();
    void bumpTransactionWithWrongPassphraseDoesNotSign();
    void displayNameDefaultsToWalletName();
    void detailPropertiesReflectWalletCapabilities();
    void encryptWalletUpdatesSecurityState();
    void changeWalletPassphraseForwardsPasswords();
    void backupWalletForwardsPath();
    void signVerifyMessageRejectsNonP2PKHAddress();
    void signVerifyMessageSignsWithLegacyP2PKHAddress();
    void signVerifyMessageSignsEmptyMessage();
    void signVerifyMessageWithPassphraseUnlocksSignsAndRelocks();
    void signVerifyMessageWrongPassphraseSurfacesErrorAndDoesNotRelock();
    void signVerifyMessageSurfacesSigningFailure();
    void signVerifyMessageWithoutWalletSurfacesError();
    void signVerifyMessageClearResetsState();
    void signVerifyMessageVerifiesValidSignature();
    void signVerifyMessageVerifyRejectsEmptySignature();
};

void WalletQmlModelTests::initTestCase()
{
    SelectParams(ChainType::MAIN);
    m_ecc_context = std::make_unique<ECC_Context>();
}

void WalletQmlModelTests::cleanupTestCase()
{
    m_ecc_context.reset();
}

void WalletQmlModelTests::displayNameDefaultsToWalletName()
{
    auto [wallet, model] = MakePasswordWalletModel();

    QCOMPARE(model->displayName(), QString("fake-wallet"));
    model->setDisplayName("Personal");
    QCOMPARE(model->displayName(), QString("Personal"));
}

void WalletQmlModelTests::detailPropertiesReflectWalletCapabilities()
{
    auto [wallet, model] = MakePasswordWalletModel();

    wallet->private_keys_disabled = true;
    wallet->external_signer = true;
    model->requestWalletStateRefresh();
    QTRY_COMPARE(model->keyScheme(), QString("Watch-only"));
    QCOMPARE(model->privateKeysStatus(), QString("Disabled"));
    QCOMPARE(model->externalSignerStatus(), QString("Enabled"));
    QVERIFY(!model->canManagePassphrase());

    wallet->private_keys_disabled = false;
    model->requestWalletStateRefresh();
    QTRY_COMPARE(model->keyScheme(), QString("Single-key"));
    QCOMPARE(model->privateKeysStatus(), QString("Enabled"));
    QVERIFY(model->canManagePassphrase());
}

void WalletQmlModelTests::encryptWalletUpdatesSecurityState()
{
    auto wallet = std::make_unique<FakePasswordWallet>();
    wallet->encrypted = false;
    wallet->locked = false;
    FakePasswordWallet* raw_wallet = wallet.get();
    auto model = std::make_unique<WalletQmlModel>(std::move(wallet));

    QVERIFY(model->encryptWallet("secret"));
    QCOMPARE(raw_wallet->encrypt_calls, 1);
    QVERIFY(model->isEncrypted());
    QVERIFY(model->isLocked());
    QVERIFY(model->settingsError().isEmpty());
    QSignalSpy states{model.get(), &WalletQmlModel::walletStateChanged};
    QTRY_VERIFY(states.count() > 0);
    QVERIFY(model->isEncrypted());
    QVERIFY(model->isLocked());
}

void WalletQmlModelTests::changeWalletPassphraseForwardsPasswords()
{
    auto [wallet, model] = MakePasswordWalletModel();

    QVERIFY(model->changeWalletPassphrase("secret", "new-secret"));
    QCOMPARE(wallet->change_passphrase_calls, 1);
    QCOMPARE(wallet->changed_passphrases.size(), size_t{1});
    QCOMPARE(wallet->changed_passphrases.front().first, std::string("secret"));
    QCOMPARE(wallet->changed_passphrases.front().second, std::string("new-secret"));

    QVERIFY(!model->changeWalletPassphrase("wrong", "new-secret"));
    QCOMPARE(model->settingsError(), QString("The current wallet password was incorrect."));
}

void WalletQmlModelTests::backupWalletForwardsPath()
{
    auto [wallet, model] = MakePasswordWalletModel();

    QVERIFY(model->backupWallet("/tmp/fake-wallet.bak"));
    QCOMPARE(wallet->backup_calls, 1);
    QCOMPARE(wallet->last_backup_path, std::string("/tmp/fake-wallet.bak"));
    QVERIFY(model->settingsError().isEmpty());
}

void WalletQmlModelTests::availableReceiveAddressTypesHideUnavailableTaproot()
{
    auto [wallet, model] = MakePasswordWalletModel();

    QVariantList types = model->availableReceiveAddressTypes();
    QCOMPARE(types.size(), 4);
    QCOMPARE(types.front().toMap().value("id").toString(), QString("bech32m"));

    wallet->taproot_enabled = false;
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    types = model->availableReceiveAddressTypes();
    QCOMPARE(types.size(), 3);
    for (const QVariant& type : types) {
        QVERIFY(type.toMap().value("id").toString() != QString("bech32m"));
    }
}

void WalletQmlModelTests::receiveAddressTypeDefaultPersistsPerWallet()
{
    MockNode node;
    common::SettingsValue preferences{UniValue::VOBJ};
    preferences.pushKV("other-wallet", "legacy");
    node.SetPersistentSetting("qml_receive_address_types", preferences);
    node.update_rw_setting_fn = [&node](const auto& key, const auto& value) {
        node.SetPersistentSetting(key, value);
    };
    auto [wallet, model] = MakePasswordWalletModel(&node);
    wallet->default_address_type = OutputType::BECH32;
    QCOMPARE(model->defaultReceiveAddressType(), QString("bech32m"));

    model->setDefaultReceiveAddressType("p2sh-segwit");
    QTRY_VERIFY(!model->receiveOperationPending());
    QCOMPARE(model->defaultReceiveAddressType(), QString("p2sh-segwit"));
    const auto saved = node.getPersistentSetting("qml_receive_address_types");
    QCOMPARE(saved["fake-wallet"].get_str(), std::string("p2sh-segwit"));
    QCOMPARE(saved["other-wallet"].get_str(), std::string("legacy"));
    auto [restored_wallet, restored_model] = MakePasswordWalletModel(&node);
    QCOMPARE(restored_model->defaultReceiveAddressType(), QString("p2sh-segwit"));

    model->setDefaultReceiveAddressType("invalid");
    QTRY_VERIFY(!model->receiveOperationPending());
    QCOMPARE(model->defaultReceiveAddressType(), QString("p2sh-segwit"));
    model->setDefaultReceiveAddressType("bech32m");
    QTRY_VERIFY(!model->receiveOperationPending());
    QCOMPARE(model->defaultReceiveAddressType(), QString("bech32m"));
    wallet->taproot_enabled = false;
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QCOMPARE(model->defaultReceiveAddressType(), QString("bech32"));
    node.SetPersistentSetting("qml_receive_address_types", "malformed");
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QCOMPARE(model->defaultReceiveAddressType(), QString("bech32"));
    model->setDefaultReceiveAddressType("legacy");
    QTRY_VERIFY(!model->receiveOperationPending());
    QCOMPARE(model->defaultReceiveAddressType(), QString("legacy"));
}

void WalletQmlModelTests::receivingAddressIsStableUntilRotatedOrPaid()
{
    QSettings settings;
    settings.remove("receiveAddressTypes/fake-wallet");
    MockNode node;
    node.update_rw_setting_fn = [&node](const auto& key, const auto& value) {
        node.SetPersistentSetting(key, value);
    };
    auto [wallet, model] = MakePasswordWalletModel(&node);
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress()));
    QCOMPARE(wallet->new_destination_types.back(), OutputType::BECH32M);
    const auto address = model->receivingAddress()->address();
    QVERIFY(!address.isEmpty());
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress()));
    QCOMPARE(wallet->get_new_destination_calls, 1);
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress(true)));
    QCOMPARE(wallet->get_new_destination_calls, 2);
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress(false, "bech32")));
    QCOMPARE(wallet->new_destination_types.back(), OutputType::BECH32);
    QCOMPARE(model->defaultReceiveAddressType(), QString("bech32"));

    CMutableTransaction incoming;
    incoming.vout.emplace_back(1, GetScriptForDestination(model->receivingAddress()->destination()));
    const auto payment = MakeIncomingPayment(incoming, {true});
    wallet->setWalletTxsFn([payment] { return std::set<interfaces::WalletTx>{payment}; });
    model->currentPaymentRequest()->setLabel("Too late");
    QVERIFY(!CompleteReceive(*model, model->commitReceivingPaymentRequest()));
    QVERIFY(model->receivingAddress()->paymentReceived());
    QCOMPARE(model->receiveRequests()->count(), 0);
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress()));
    QCOMPARE(wallet->get_new_destination_calls, 4);
    QCOMPARE(wallet->set_address_receive_request_calls, 0);
    settings.remove("receiveAddressTypes/fake-wallet");
}

void WalletQmlModelTests::receivingAddressCreationAndRequestPersistenceAreSeparate_data()
{
    QTest::addColumn<QString>("note");
    QTest::newRow("empty") << QString{};
    QTest::newRow("private-note") << QStringLiteral("Only a private note");
}

void WalletQmlModelTests::receivingAddressCreationAndRequestPersistenceAreSeparate()
{
    QFETCH(QString, note);
    QSettings settings;
    settings.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel();
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress()));
    const auto address = model->receivingAddress()->address();
    QCOMPARE(model->receiveRequests()->count(), 0);
    // Reopening the wallet restores its unused receiving address without
    // consuming another key or saving a payment request.
    auto [restored_wallet, restored_model] = MakePasswordWalletModel();
    restored_wallet->get_address_result = true;
    QVERIFY(CompleteReceive(*restored_model, restored_model->ensureReceivingAddress()));
    QCOMPARE(restored_model->receivingAddress()->address(), address);
    QCOMPARE(restored_wallet->get_new_destination_calls, 0);
    model->currentPaymentRequest()->setNoteSelf(note);
    wallet->set_address_receive_request_result = false;
    QVERIFY(!CompleteReceive(*model, model->commitReceivingPaymentRequest()));
    QCOMPARE(model->receivingAddress()->address(), address);
    QVERIFY(settings.contains("receiveAddressTypes/fake-wallet/address"));
    wallet->set_address_receive_request_result = true;
    QVERIFY(CompleteReceive(*model, model->commitReceivingPaymentRequest()));
    QCOMPARE(model->currentPaymentRequest()->address(), address);
    QCOMPARE(wallet->get_new_destination_calls, 1);
    QCOMPARE(model->receiveRequests()->count(), 1);
    QCOMPARE(model->currentPaymentRequest()->amount()->satoshi(), CAmount{0});
    QCOMPARE(model->currentPaymentRequest()->label(), QString{});
    QCOMPARE(model->currentPaymentRequest()->message(), QString{});
    QCOMPARE(model->currentPaymentRequest()->noteSelf(), note);
    QVERIFY(!CompleteReceive(*model, model->commitReceivingPaymentRequest()));
    QVERIFY(model->receivingAddress()->address().isEmpty());
    QVERIFY(!settings.contains("receiveAddressTypes/fake-wallet/address"));
    model->currentPaymentRequest()->clear();
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress()));
    QCOMPARE(wallet->get_new_destination_calls, 2);
    settings.remove("receiveAddressTypes/fake-wallet");
}

// Distinct synthetic fee weights keep the balance-edge fixtures independent of preset names.
static unsigned int TestFeeWeight(unsigned int target)
{
    return target == 2 ? 1 : target == 6 ? 2 : target == 10 ? 6 : 0;
}

void WalletQmlModelTests::feeTargetIndex_mapsStandardTargets()
{
    WalletQmlModel model;

    QCOMPARE(model.feeTargetIndex(2), 0);
    QCOMPARE(model.feeTargetIndex(6), 1);
    QCOMPARE(model.feeTargetIndex(10), 2);
    QCOMPARE(model.feeTargetIndex(42), 1);
}

void WalletQmlModelTests::customFeeRateUpdatesEstimatedTarget()
{
    auto [wallet, model] = MakeWalletModel();
    wallet->get_minimum_fee_fn = [](const wallet::CCoinControl& control) {
        switch (control.m_confirm_target.value_or(0)) {
        case 2: return CAmount{10'000};
        case 3: return CAmount{7'000};
        case 4: return CAmount{5'000};
        case 6: return CAmount{3'000};
        case 10: return CAmount{1'000};
        case 25: return CAmount{500};
        case 50: return CAmount{200};
        default: return CAmount{0};
        }
    };

    model->setCustomFeeRate("5.1");
    QCOMPARE(model->feeTargetBlocks(), 4U);
    model->setCustomFeeRate("3");
    QCOMPARE(model->feeTargetBlocks(), 6U);
    model->setCustomFeeRate("0.5");
    QCOMPARE(model->feeTargetBlocks(), 25U);
    model->setCustomFeeRate("0.1");
    QCOMPARE(model->feeTargetBlocks(), 50U);
    model->setCustomFeeRate("12");
    QCOMPARE(model->feeTargetBlocks(), 2U);

    model->setCustomFeeTarget(3);
    QCOMPARE(model->feeTargetBlocks(), 3U);
    QCOMPARE(model->customFeeRate(), QStringLiteral("7.000"));

    model->setCustomFeeTarget(50);
    QCOMPARE(model->feeTargetBlocks(), 50U);
    QCOMPARE(model->customFeeRate(), QStringLiteral("0.200"));

    wallet->get_minimum_fee_fn = [](const wallet::CCoinControl&) { return CAmount{1'000}; };
    model->setCustomFeeRate("2");
    QCOMPARE(model->feeTargetBlocks(), 50U);
}

void WalletQmlModelTests::estimatedFeeForTarget_returnsEmptyWhenUnavailable()
{
    WalletQmlModel model;

    QCOMPARE(model.estimatedFeeForTarget(2), QString());
    QCOMPARE(model.estimatedFeeForTarget(6), QString());
    QCOMPARE(model.estimatedFee(), QString());
}

void WalletQmlModelTests::scheduleFeeEstimates_populatesFormattedEstimates()
{
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model);

    QSemaphore release_first_call;
    std::atomic<bool> first_call_started{false};
    std::atomic<bool> first_call_blocked{false};
    ThreadSafeCallLog<FeeEstimateCall> calls;

    [[maybe_unused]] auto verify_wallet = wallet->VerifyOnExit();
    wallet->ExpectNoCalls(wallet->calls.getNewDestination);
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>& recipients,
                                        const wallet::CCoinControl& coin_control,
                                        bool sign,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        calls.Append({
            coin_control.m_confirm_target.value_or(0),
            sign,
            coin_control.HasSelected() || !coin_control.ListSelected().empty(),
            coin_control.m_feerate ? std::optional<CAmount>{coin_control.m_feerate->GetFeePerK()} : std::nullopt,
            recipients.size(),
        });
        change_pos = -1;
        fee = TestFeeWeight(coin_control.m_confirm_target.value_or(0)) * 100;
        if (!first_call_blocked.exchange(true)) {
            first_call_started = true;
            release_first_call.acquire();
        }
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };

    model->scheduleFeeEstimates();

    QTRY_VERIFY_WITH_TIMEOUT(first_call_started.load(), FEE_ESTIMATE_TIMEOUT_MS);
    QTRY_VERIFY_WITH_TIMEOUT(model->feeEstimatePending(), FEE_ESTIMATE_TIMEOUT_MS);
    QCOMPARE(model->estimatedFeeForTarget(6), QString());

    release_first_call.release();

    QTRY_VERIFY_WITH_TIMEOUT(calls.Size() == 3, FEE_ESTIMATE_TIMEOUT_MS);
    CompareFeeEstimateCalls(calls.Snapshot(), {
                                                  {2, false, false, std::nullopt, 1},
                                                  {6, false, false, std::nullopt, 1},
                                                  {10, false, false, std::nullopt, 1},
                                              });
    QTRY_VERIFY_WITH_TIMEOUT(!model->feeEstimatePending(), FEE_ESTIMATE_TIMEOUT_MS);
    QCOMPARE(model->estimatedFeeForTarget(2), QStringLiteral("0.00000100 BTC"));
    QCOMPARE(model->estimatedFeeForTarget(6), QStringLiteral("0.00000200 BTC"));
    QCOMPARE(model->estimatedFeeForTarget(10), QStringLiteral("0.00000600 BTC"));
    QCOMPARE(model->estimatedFee(), QStringLiteral("0.00000200 BTC"));
}

void WalletQmlModelTests::scheduleFeeEstimates_fallsBackWhenNetworkFeeEstimatesUnavailable()
{
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model);

    ThreadSafeCallLog<FeeEstimateCall> fallback_calls;

    [[maybe_unused]] auto verify_wallet = wallet->VerifyOnExit();
    wallet->ExpectNoCalls(wallet->calls.getNewDestination);
    wallet->ExpectAtLeast(wallet->calls.getRequiredFee, 3);
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>& recipients,
                                        const wallet::CCoinControl& coin_control,
                                        bool sign,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        change_pos = -1;

        if (!coin_control.m_feerate.has_value()) {
            return util::Error{Untranslated("fee estimation unavailable")};
        }

        fallback_calls.Append({
            coin_control.m_confirm_target.value_or(0),
            sign,
            coin_control.HasSelected() || !coin_control.ListSelected().empty(),
            coin_control.m_feerate->GetFeePerK(),
            recipients.size(),
        });
        fee = coin_control.m_feerate->GetFee(250);
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };

    model->scheduleFeeEstimates();

    QTRY_COMPARE_WITH_TIMEOUT(model->estimatedFeeForTarget(6), QStringLiteral("0.00000500 BTC"), FEE_ESTIMATE_TIMEOUT_MS);
    QTRY_VERIFY_WITH_TIMEOUT(!model->feeEstimatePending(), FEE_ESTIMATE_TIMEOUT_MS);
    QTRY_VERIFY_WITH_TIMEOUT(fallback_calls.Size() == 3, FEE_ESTIMATE_TIMEOUT_MS);
    QCOMPARE(model->estimatedFeeForTarget(2), QStringLiteral("0.00000750 BTC"));
    QCOMPARE(model->estimatedFeeForTarget(6), QStringLiteral("0.00000500 BTC"));
    QCOMPARE(model->estimatedFeeForTarget(10), QStringLiteral("0.00000250 BTC"));
    QCOMPARE(model->estimatedFee(), QStringLiteral("0.00000500 BTC"));
    CompareFeeEstimateCalls(fallback_calls.Snapshot(), {
                                                           {0, false, false, CAmount{3000}, 1},
                                                           {0, false, false, CAmount{2000}, 1},
                                                           {0, false, false, CAmount{1000}, 1},
                                                       });
}

void WalletQmlModelTests::scheduleFeeEstimates_usesStaticRegtestFeeOverride()
{
    ChainSelectionGuard chain_guard{ChainType::REGTEST};
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model, VALID_REGTEST_ADDRESS);

    ThreadSafeCallLog<FeeEstimateCall> calls;

    [[maybe_unused]] auto verify_wallet = wallet->VerifyOnExit();
    wallet->ExpectNoCalls(wallet->calls.getNewDestination);
    wallet->ExpectNoCalls(wallet->calls.getRequiredFee);
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>& recipients,
                                        const wallet::CCoinControl& coin_control,
                                        bool sign,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        calls.Append({
            coin_control.m_confirm_target.value_or(0),
            sign,
            coin_control.HasSelected() || !coin_control.ListSelected().empty(),
            coin_control.m_feerate ? std::optional<CAmount>{coin_control.m_feerate->GetFeePerK()} : std::nullopt,
            recipients.size(),
        });
        change_pos = -1;

        if (!coin_control.m_feerate.has_value()) return util::Error{Untranslated("missing regtest fee override")};

        fee = coin_control.m_feerate->GetFee(250);
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };

    model->scheduleFeeEstimates();

    QTRY_COMPARE_WITH_TIMEOUT(model->estimatedFeeForTarget(6), QStringLiteral("0.00000250 BTC"), FEE_ESTIMATE_TIMEOUT_MS);
    QCOMPARE(model->estimatedFeeForTarget(2), QStringLiteral("0.00000250 BTC"));
    QCOMPARE(model->estimatedFeeForTarget(6), QStringLiteral("0.00000250 BTC"));
    QCOMPARE(model->estimatedFeeForTarget(10), QStringLiteral("0.00000250 BTC"));
    CompareFeeEstimateCalls(calls.Snapshot(), {
                                                  {0, false, false, CAmount{wallet::DEFAULT_TRANSACTION_MINFEE}, 1},
                                                  {0, false, false, CAmount{wallet::DEFAULT_TRANSACTION_MINFEE}, 1},
                                                  {0, false, false, CAmount{wallet::DEFAULT_TRANSACTION_MINFEE}, 1},
                                              });
}

void WalletQmlModelTests::customFeeRateValid_data()
{
    QTest::addColumn<QString>("rate");
    QTest::addColumn<bool>("valid");
    QTest::newRow("empty") << QString{} << false;
    QTest::newRow("zero") << QStringLiteral("0.000") << false;
    QTest::newRow("negative") << QStringLiteral("-0.1") << false;
    QTest::newRow("below-minimum") << QStringLiteral("0.099") << false;
    QTest::newRow("minimum") << QStringLiteral("0.1") << true;
    QTest::newRow("minimum-padded") << QStringLiteral(" 0.100 ") << true;
    QTest::newRow("fractional") << QStringLiteral("0.123") << true;
    QTest::newRow("whole") << QStringLiteral("2") << true;
    QTest::newRow("excess-precision") << QStringLiteral("0.1001") << false;
}

void WalletQmlModelTests::customFeeRateValid()
{
    QFETCH(QString, rate);
    QFETCH(bool, valid);
    auto [wallet, model] = MakeWalletModel();
    model->setCustomFeeRate(rate);
    QCOMPARE(model->customFeeRateValid(), valid);
}

void WalletQmlModelTests::customFeeRateRespectsRelayMinimum_data()
{
    QTest::addColumn<qlonglong>("relay_minimum");
    QTest::addColumn<QString>("rate");
    QTest::addColumn<bool>("valid");
    QTest::newRow("below-wallet-minimum") << qlonglong{100} << QStringLiteral("0.1") << true;
    QTest::newRow("below-relay-minimum") << qlonglong{1000} << QStringLiteral("0.1") << false;
    QTest::newRow("just-below-relay-minimum") << qlonglong{1000} << QStringLiteral("0.999") << false;
    QTest::newRow("at-relay-minimum") << qlonglong{1000} << QStringLiteral("1") << true;
    QTest::newRow("above-relay-minimum") << qlonglong{1000} << QStringLiteral("1.001") << true;
}

void WalletQmlModelTests::customFeeRateRespectsRelayMinimum()
{
    QFETCH(qlonglong, relay_minimum);
    QFETCH(QString, rate);
    QFETCH(bool, valid);
    ChainSelectionGuard chain_guard{ChainType::REGTEST};
    node::NodeContext node_context;
    bilingual_str error;
    CTxMemPool::Options options;
    options.min_relay_feerate = CFeeRate{relay_minimum};
    node_context.mempool = std::make_unique<CTxMemPool>(options, error);
    auto chain = interfaces::MakeChain(node_context);
    wallet::CWallet raw_wallet{chain.get(), "relay-fee-test", nullptr};
    auto [wallet, model] = MakeWalletModel(nullptr, &raw_wallet);
    SetValidRecipient(*model, VALID_REGTEST_ADDRESS);
    ThreadSafeCallLog<FeeEstimateCall> calls;
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>& recipients,
                                        const wallet::CCoinControl& coin_control, bool sign,
                                        int& change_pos, CAmount& fee) -> util::Result<CTransactionRef> {
        calls.Append({coin_control.m_confirm_target.value_or(0), sign, false,
            coin_control.m_feerate ? std::optional<CAmount>{coin_control.m_feerate->GetFeePerK()} : std::nullopt,
            recipients.size()});
        change_pos = -1;
        fee = coin_control.m_feerate ? coin_control.m_feerate->GetFee(250) : 250;
        return MakeTransactionRef(CMutableTransaction{});
    };
    model->setCustomFeeEnabled(true);
    model->setCustomFeeRate(rate);
    QCOMPARE(model->minimumCustomFeeRate(), static_cast<double>(relay_minimum) / 1000);
    QCOMPARE(model->customFeeRateValid(), valid);
    model->scheduleFeeEstimates();
    QTRY_VERIFY_WITH_TIMEOUT(!model->feeEstimatePending(), FEE_ESTIMATE_TIMEOUT_MS);
    QCOMPARE(!model->estimatedFee().isEmpty(), valid);
    QCOMPARE(calls.Size(), valid ? 4U : 3U);
    QCOMPARE(model->prepareTransaction(), valid);
    QCOMPARE(calls.Size(), valid ? 5U : 3U);
    for (const auto& call : calls.Snapshot()) {
        if (call.fee_rate) QVERIFY(*call.fee_rate >= relay_minimum);
    }
}

void WalletQmlModelTests::scheduleFeeEstimates_usesCustomFeeRateWhenEnabled_data()
{
    QTest::addColumn<QString>("rate");
    QTest::addColumn<qlonglong>("per_kvb");
    QTest::addColumn<QString>("formatted_fee");
    QTest::newRow("whole") << QStringLiteral("2") << qlonglong{2000} << QStringLiteral("0.00000500 BTC");
    QTest::newRow("minimum") << QStringLiteral("0.1") << qlonglong{100} << QStringLiteral("0.00000025 BTC");
    QTest::newRow("fractional") << QStringLiteral("0.123") << qlonglong{123} << QStringLiteral("0.00000031 BTC");
}

void WalletQmlModelTests::scheduleFeeEstimates_usesCustomFeeRateWhenEnabled()
{
    QFETCH(QString, rate);
    QFETCH(qlonglong, per_kvb);
    QFETCH(QString, formatted_fee);
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model);

    ThreadSafeCallLog<FeeEstimateCall> calls;

    [[maybe_unused]] auto verify_wallet = wallet->VerifyOnExit();
    wallet->ExpectNoCalls(wallet->calls.getNewDestination);
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>& recipients,
                                        const wallet::CCoinControl& coin_control,
                                        bool sign,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        calls.Append({
            coin_control.m_confirm_target.value_or(0),
            sign,
            coin_control.HasSelected() || !coin_control.ListSelected().empty(),
            coin_control.m_feerate ? std::optional<CAmount>{coin_control.m_feerate->GetFeePerK()} : std::nullopt,
            recipients.size(),
        });
        if (coin_control.m_feerate && !coin_control.fOverrideFeeRate) {
            return util::Error{Untranslated("custom fee must override the wallet minimum")};
        }
        change_pos = -1;
        fee = coin_control.m_feerate.has_value()
            ? coin_control.m_feerate->GetFee(250)
            : TestFeeWeight(coin_control.m_confirm_target.value_or(0)) * 100;
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };

    model->setCustomFeeEnabled(true);
    model->setCustomFeeRate(rate);
    model->scheduleFeeEstimates();

    QTRY_COMPARE_WITH_TIMEOUT(model->estimatedFee(), formatted_fee, FEE_ESTIMATE_TIMEOUT_MS);
    const auto recorded_calls{calls.Snapshot()};
    QCOMPARE(recorded_calls.size(), 4U);
    for (const FeeEstimateCall& call : recorded_calls) {
        QVERIFY(!call.sign);
        QVERIFY(!call.selected_inputs);
        QCOMPARE(call.recipient_count, 1U);
        if (call.target == 0) {
            QVERIFY(call.fee_rate.has_value());
            QCOMPARE(*call.fee_rate, CAmount{per_kvb});
        } else {
            QVERIFY(!call.fee_rate.has_value());
        }
    }
    const auto called_target = [&](unsigned int target) {
        return std::ranges::any_of(recorded_calls, [&](const FeeEstimateCall& call) { return call.target == target; });
    };
    QVERIFY(called_target(0));
    QVERIFY(called_target(2));
    QVERIFY(called_target(6));
    QVERIFY(called_target(10));
}

void WalletQmlModelTests::scheduleFeeEstimates_neverUsesSubtractFeeFallback()
{
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model);
    std::atomic<bool> saw_sffo{false};
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>& recipients,
                                        const wallet::CCoinControl&, bool, int&, CAmount&) -> util::Result<CTransactionRef> {
        for (const auto& recipient : recipients) if (recipient.fSubtractFeeFromAmount) saw_sffo = true;
        return util::Error{Untranslated("amount plus fee exceeds balance")};
    };
    model->scheduleFeeEstimates();
    QTRY_VERIFY_WITH_TIMEOUT(!model->feeEstimatePending(), FEE_ESTIMATE_TIMEOUT_MS);
    QCOMPARE(model->estimatedFeeSatoshi(), -1);
    QVERIFY(!saw_sffo);
    QCOMPARE(model->sendRecipientList()->currentRecipient()->cAmount(), CAmount{50'000});
}

void WalletQmlModelTests::sendAmountExhaustsBalance_requiresFeeBuffer()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->balance = 50'000;
    SetPasswordRecipient(*model, 50'000);

    QVERIFY(model->sendAmountExhaustsBalance());

    auto* recipient = model->sendRecipientList()->currentRecipient();
    QVERIFY(recipient != nullptr);
    QSignalSpy spy{model.get(), &WalletQmlModel::sendAmountExhaustsBalanceChanged};
    recipient->amount()->setSatoshi(49'999);
    QVERIFY(!model->sendAmountExhaustsBalance());
    QVERIFY(spy.count() > 0);

    recipient->amount()->setSatoshi(50'000);
    QVERIFY(model->sendAmountExhaustsBalance());
    recipient->amount()->setSatoshi(49'000);
    QVERIFY(!model->sendAmountExhaustsBalance());
    model->sendRecipientList()->add();
    auto* second_recipient = model->sendRecipientList()->currentRecipient();
    QVERIFY(second_recipient != nullptr);
    second_recipient->address()->setAddress(VALID_MAINNET_P2SH_ADDRESS, 0);
    second_recipient->amount()->setSatoshi(1'000);
    QVERIFY(model->sendAmountExhaustsBalance());
    model->sendRecipientList()->remove();
    QVERIFY(!model->sendAmountExhaustsBalance());
}

void WalletQmlModelTests::sendAmountExhaustsBalance_usesCoinControlAvailableBalance()
{
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model);

    const COutPoint selected_outpoint{Txid::FromUint256(uint256::ONE), 1};
    bool create_transaction_called{false};

    [[maybe_unused]] auto verify_wallet = wallet->VerifyOnExit();
    wallet->ExpectNoCalls(wallet->calls.getBalance);
    bool selected_coin_control_valid{true};
    bool unselected_coin_control_valid{true};
    wallet->get_available_balance_fn = [&](const wallet::CCoinControl& coin_control) {
        if (coin_control.HasSelected()) {
            selected_coin_control_valid &= coin_control.IsSelected(selected_outpoint);
            selected_coin_control_valid &= !coin_control.m_allow_other_inputs;
            return CAmount{20'000};
        }

        unselected_coin_control_valid &= coin_control.m_allow_other_inputs;
        return CAmount{100'000};
    };

    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>&,
                                        const wallet::CCoinControl&,
                                        bool,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        create_transaction_called = true;
        change_pos = -1;
        fee = 200;
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };

    QVERIFY(!model->sendAmountExhaustsBalance());

    QSignalSpy spy{model.get(), &WalletQmlModel::sendAmountExhaustsBalanceChanged};
    model->selectCoin(selected_outpoint);
    QCOMPARE(spy.count(), 1);
    QVERIFY(model->sendBalancePending());
    QTRY_VERIFY(model->sendAmountExhaustsBalance());
    QVERIFY(!model->prepareTransaction());
    QVERIFY(!create_transaction_called);
    QCOMPARE(model->transactionError(), QStringLiteral("Selected inputs do not cover the amount plus fee"));

    spy.clear();
    model->unselectCoin(selected_outpoint);
    QCOMPARE(spy.count(), 1);
    QVERIFY(!model->sendAmountExhaustsBalance());
    QVERIFY(model->prepareTransaction());
    QVERIFY(create_transaction_called);

    spy.clear();
    model->selectCoin(selected_outpoint);
    QCOMPARE(spy.count(), 1);
    QTRY_VERIFY(model->sendAmountExhaustsBalance());
    spy.clear();
    model->clearSelectedCoins();
    QCOMPARE(spy.count(), 1);
    QVERIFY(!model->sendAmountExhaustsBalance());

    model->clearSelectedCoins();
    QCOMPARE(spy.count(), 1);
    QVERIFY(selected_coin_control_valid);
    QVERIFY(unselected_coin_control_valid);
}

void WalletQmlModelTests::scheduleFeeEstimates_usesDummyPreviewChangeDestination()
{
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model);

    std::atomic<bool> saw_missing_change{false};
    std::atomic<bool> saw_wrong_change_type{false};

    [[maybe_unused]] auto verify_wallet = wallet->VerifyOnExit();
    wallet->ExpectNoCalls(wallet->calls.getNewDestination);
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>&,
                                        const wallet::CCoinControl& coin_control,
                                        bool,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        if (std::get_if<CNoDestination>(&coin_control.destChange)) {
            saw_missing_change = true;
        }
        if (!std::get_if<WitnessV0KeyHash>(&coin_control.destChange)) {
            saw_wrong_change_type = true;
        }
        change_pos = -1;
        fee = TestFeeWeight(coin_control.m_confirm_target.value_or(0)) * 100;
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };

    model->scheduleFeeEstimates();

    QTRY_COMPARE_WITH_TIMEOUT(wallet->calls.createTransaction.load(), 3, FEE_ESTIMATE_TIMEOUT_MS);
    QVERIFY(!saw_missing_change.load());
    QVERIFY(!saw_wrong_change_type.load());
}

void WalletQmlModelTests::prepareTransaction_usesStaticRegtestFeeOverride()
{
    ChainSelectionGuard chain_guard{ChainType::REGTEST};
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model, VALID_REGTEST_ADDRESS);

    std::optional<FeeEstimateCall> call;

    [[maybe_unused]] auto verify_wallet = wallet->VerifyOnExit();
    wallet->ExpectNoCalls(wallet->calls.getRequiredFee);
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>& recipients,
                                        const wallet::CCoinControl& coin_control,
                                        bool sign,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        call = FeeEstimateCall{
            coin_control.m_confirm_target.value_or(0),
            sign,
            coin_control.HasSelected() || !coin_control.ListSelected().empty(),
            coin_control.m_feerate ? std::optional<CAmount>{coin_control.m_feerate->GetFeePerK()} : std::nullopt,
            recipients.size(),
        };
        change_pos = -1;

        if (!coin_control.m_feerate.has_value()) return util::Error{Untranslated("missing regtest fee override")};

        fee = coin_control.m_feerate->GetFee(250);
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };

    QVERIFY(model->prepareTransaction());
    QVERIFY(model->currentTransaction() != nullptr);
    QCOMPARE(model->currentTransaction()->feeAmount()->satoshi(), CAmount{250});
    QVERIFY(call.has_value());
    CompareFeeEstimateCalls({*call}, {
                                         {0, true, false, CAmount{wallet::DEFAULT_TRANSACTION_MINFEE}, 1},
                                     });
}

void WalletQmlModelTests::prepareTransaction_usesCustomFeeRateWithoutRegtestOverride_data()
{
    scheduleFeeEstimates_usesCustomFeeRateWhenEnabled_data();
}

void WalletQmlModelTests::prepareTransaction_usesCustomFeeRateWithoutRegtestOverride()
{
    QFETCH(QString, rate);
    QFETCH(qlonglong, per_kvb);
    ChainSelectionGuard chain_guard{ChainType::REGTEST};
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model, VALID_REGTEST_ADDRESS);

    std::optional<FeeEstimateCall> call;

    [[maybe_unused]] auto verify_wallet = wallet->VerifyOnExit();
    wallet->ExpectNoCalls(wallet->calls.getRequiredFee);
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>& recipients,
                                        const wallet::CCoinControl& coin_control,
                                        bool sign,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        call = FeeEstimateCall{
            coin_control.m_confirm_target.value_or(0),
            sign,
            coin_control.HasSelected() || !coin_control.ListSelected().empty(),
            coin_control.m_feerate ? std::optional<CAmount>{coin_control.m_feerate->GetFeePerK()} : std::nullopt,
            recipients.size(),
        };
        change_pos = -1;

        if (!coin_control.m_feerate.has_value() || !coin_control.fOverrideFeeRate) {
            return util::Error{Untranslated("missing custom fee override")};
        }

        fee = coin_control.m_feerate->GetFee(250);
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };

    model->setCustomFeeEnabled(true);
    model->setCustomFeeRate(rate);

    QVERIFY(model->prepareTransaction());
    QVERIFY(model->currentTransaction() != nullptr);
    QCOMPARE(model->currentTransaction()->feeAmount()->satoshi(), CFeeRate{per_kvb}.GetFee(250));
    QVERIFY(call.has_value());
    CompareFeeEstimateCalls({*call}, {
                                         {0, true, false, CAmount{per_kvb}, 1},
                                     });
}

void WalletQmlModelTests::prepareTransaction_neverSubtractsFeeFromRecipient()
{
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model, VALID_MAINNET_ADDRESS);

    bool saw_subtract_fee_from_amount{false};
    bool saw_wrong_recipient_count{false};
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>& recipients,
                                        const wallet::CCoinControl&,
                                        bool,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        if (recipients.size() != 1U) {
            saw_wrong_recipient_count = true;
            return util::Error{Untranslated("unexpected recipient count")};
        }
        saw_subtract_fee_from_amount = recipients.at(0).fSubtractFeeFromAmount;
        change_pos = -1;
        fee = 200;

        CMutableTransaction tx;
        tx.vout.emplace_back(/*nValue=*/50'000, CScript{});
        return util::Result<CTransactionRef>{MakeTransactionRef(std::move(tx))};
    };

    QVERIFY(model->prepareTransaction());
    QVERIFY(!saw_wrong_recipient_count);
    QVERIFY(!saw_subtract_fee_from_amount);
    QVERIFY(model->currentTransaction() != nullptr);
    QCOMPARE(model->currentTransaction()->amountAmount()->satoshi(), CAmount{50'000});
    QCOMPARE(model->currentTransaction()->feeAmount()->satoshi(), CAmount{200});
    QCOMPARE(model->currentTransaction()->totalAmount()->satoshi(), CAmount{50'200});
    QCOMPARE(model->currentTransaction()->amount(), QStringLiteral("0.00050000 BTC"));
    QCOMPARE(model->currentTransaction()->fee(), QStringLiteral("0.00000200 BTC"));
    QCOMPARE(model->currentTransaction()->total(), QStringLiteral("0.00050200 BTC"));
    QCOMPARE(model->currentTransaction()->getTotalTransactionAmount(), CAmount{50'200});
}

void WalletQmlModelTests::walletQmlModelTransaction_reassignAmounts_excludesChangeOutput()
{
    SendRecipientsListModel recipients;
    auto* recipient = recipients.currentRecipient();
    QVERIFY(recipient != nullptr);

    recipient->address()->setAddress(VALID_MAINNET_ADDRESS, 0);
    recipient->amount()->setSatoshi(50'000);

    WalletQmlModelTransaction transaction{&recipients};
    QSignalSpy amount_changed_spy{transaction.amountAmount(), &BitcoinAmount::amountChanged};
    QSignalSpy total_changed_spy{transaction.totalAmount(), &BitcoinAmount::amountChanged};
    QSignalSpy fee_changed_spy{transaction.feeAmount(), &BitcoinAmount::amountChanged};

    CMutableTransaction tx;
    tx.vout.emplace_back(/*nValue=*/49'800, CScript{});
    tx.vout.emplace_back(/*nValue=*/1'000, CScript{}); // change
    transaction.setWtx(MakeTransactionRef(std::move(tx)));

    transaction.setTransactionFee(200);
    QCOMPARE(fee_changed_spy.count(), 1);
    QCOMPARE(total_changed_spy.count(), 1);
    QCOMPARE(transaction.totalAmount()->satoshi(), CAmount{50'200});
    QCOMPARE(transaction.total(), QStringLiteral("0.00050200 BTC"));

    transaction.reassignAmounts(/*nChangePosRet=*/1);

    QCOMPARE(amount_changed_spy.count(), 1);
    QCOMPARE(total_changed_spy.count(), 2);
    QCOMPARE(transaction.amountAmount()->satoshi(), CAmount{49'800});
    QCOMPARE(transaction.feeAmount()->satoshi(), CAmount{200});
    QCOMPARE(transaction.totalAmount()->satoshi(), CAmount{50'000});
    QCOMPARE(transaction.amount(), QStringLiteral("0.00049800 BTC"));
    QCOMPARE(transaction.fee(), QStringLiteral("0.00000200 BTC"));
    QCOMPARE(transaction.total(), QStringLiteral("0.00050000 BTC"));
    QCOMPARE(transaction.getTotalTransactionAmount(), CAmount{50'000});
}

void WalletQmlModelTests::scheduleFeeEstimates_usesSelectedCoinsInCoinControl()
{
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model);

    const COutPoint selected_outpoint{Txid{}, 5};
    ThreadSafeCallLog<SelectedCoinEstimateCall> calls;

    [[maybe_unused]] auto verify_wallet = wallet->VerifyOnExit();
    wallet->ExpectNoCalls(wallet->calls.getNewDestination);
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>&,
                                        const wallet::CCoinControl& coin_control,
                                        bool sign,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        const auto selected = coin_control.ListSelected();
        calls.Append({
            coin_control.m_confirm_target.value_or(0),
            sign,
            coin_control.HasSelected() && coin_control.IsSelected(selected_outpoint) && selected.size() == 1U && selected.front() == selected_outpoint,
            coin_control.m_allow_other_inputs,
            selected.size(),
        });
        change_pos = -1;
        fee = TestFeeWeight(coin_control.m_confirm_target.value_or(0)) * 200;
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };

    model->selectCoin(selected_outpoint);

    QTRY_COMPARE_WITH_TIMEOUT(calls.Size(), size_t{3}, FEE_ESTIMATE_TIMEOUT_MS);
    const auto selected_calls{calls.Snapshot()};
    constexpr std::array expected_targets{2U, 6U, 10U};
    for (size_t index{0}; index < selected_calls.size(); ++index) {
        QCOMPARE(selected_calls[index].target, expected_targets[index]);
        QVERIFY(!selected_calls[index].sign);
        QVERIFY(selected_calls[index].expected_coin_selected);
        QVERIFY(!selected_calls[index].allow_other_inputs);
        QCOMPARE(selected_calls[index].selected_count, 1U);
    }
}

void WalletQmlModelTests::prepareTransaction_disallowsOtherInputsWhenCoinsSelected()
{
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model);

    const COutPoint selected_outpoint{Txid::FromUint256(uint256::ONE), 1};
    std::optional<bool> available_balance_allow_other_inputs;
    bool saw_selected_coin{false};
    bool saw_other_inputs_allowed{true};

    [[maybe_unused]] auto verify_wallet = wallet->VerifyOnExit();
    wallet->ExpectAtLeast(wallet->calls.getAvailableBalance, 1);
    wallet->ExpectExactly(wallet->calls.createTransaction, 1);
    // The worker also reads the selected balance; check only prepareTransaction()'s read.
    const auto gui_thread = QThread::currentThread();
    wallet->get_available_balance_fn = [&](const wallet::CCoinControl& coin_control) {
        if (QThread::currentThread() == gui_thread) available_balance_allow_other_inputs = coin_control.m_allow_other_inputs;
        return 10 * COIN;
    };

    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>&,
                                        const wallet::CCoinControl& coin_control,
                                        bool,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        saw_selected_coin = coin_control.HasSelected() && coin_control.IsSelected(selected_outpoint);
        saw_other_inputs_allowed = coin_control.m_allow_other_inputs;
        change_pos = -1;
        fee = 200;
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };

    model->selectCoin(selected_outpoint);

    QVERIFY(model->prepareTransaction());
    QVERIFY(saw_selected_coin);
    QVERIFY(available_balance_allow_other_inputs.has_value());
    QVERIFY(!*available_balance_allow_other_inputs);
    QVERIFY(!saw_other_inputs_allowed);
}

void WalletQmlModelTests::scheduleFeeEstimates_debouncesRapidRestarts()
{
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model);

    [[maybe_unused]] auto verify_wallet = wallet->VerifyOnExit();
    wallet->ExpectNoCalls(wallet->calls.getNewDestination);
    std::atomic<bool> saw_sign_true{false};
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>&,
                                        const wallet::CCoinControl& coin_control,
                                        bool sign,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        if (sign) saw_sign_true = true;
        change_pos = -1;
        fee = TestFeeWeight(coin_control.m_confirm_target.value_or(0)) * 250;
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };

    model->scheduleFeeEstimates();
    model->scheduleFeeEstimates();
    model->scheduleFeeEstimates();

    QTRY_COMPARE_WITH_TIMEOUT(wallet->calls.createTransaction.load(), 3, FEE_ESTIMATE_TIMEOUT_MS);
    QVERIFY(!saw_sign_true.load());
    QTRY_VERIFY_WITH_TIMEOUT(!model->feeEstimatePending(), FEE_ESTIMATE_TIMEOUT_MS);
    QCOMPARE(model->estimatedFeeForTarget(2), QStringLiteral("0.00000250 BTC"));
    QCOMPARE(model->estimatedFeeForTarget(6), QStringLiteral("0.00000500 BTC"));
    QCOMPARE(model->estimatedFeeForTarget(10), QStringLiteral("0.00001500 BTC"));
}

void WalletQmlModelTests::scheduleFeeEstimates_invalidatesStalePreviewState()
{
    auto [wallet, model] = MakeWalletModel();
    wallet->get_available_balance_fn = [](const wallet::CCoinControl&) { return CAmount{50'000}; };
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QCOMPARE(model->availableSendBalanceSatoshi(), 50'000);
    SetValidRecipient(*model);

    auto* recipient = model->sendRecipientList()->currentRecipient();
    QVERIFY(recipient != nullptr);
    recipient->amount()->setSatoshi(49'000);

    std::atomic<bool> stale_request_started{false};
    std::atomic<bool> fresh_request_started{false};
    QSemaphore release_stale_request;
    QSemaphore release_fresh_request;

    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>& recipients,
                                        const wallet::CCoinControl& coin_control,
                                        bool,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        const CAmount total_amount = std::accumulate(recipients.begin(), recipients.end(), CAmount{0}, [](const CAmount total, const wallet::CRecipient& recipient) {
            return total + recipient.nAmount;
        });

        if (total_amount == 49'000 && !stale_request_started.exchange(true)) {
            release_stale_request.acquire();
        }
        if (total_amount == 49'900 && !fresh_request_started.exchange(true)) {
            release_fresh_request.acquire();
        }

        change_pos = -1;
        fee = total_amount == 49'900
            ? TestFeeWeight(coin_control.m_confirm_target.value_or(0)) * 100
            : 50;
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };

    model->scheduleFeeEstimates();
    QTRY_VERIFY_WITH_TIMEOUT(stale_request_started.load(), FEE_ESTIMATE_TIMEOUT_MS);
    const auto release_stale_on_exit{interfaces::MakeCleanupHandler([&] { release_stale_request.release(); })};
    QVERIFY(model->feeEstimatePending());
    QCOMPARE(model->estimatedFeeForTarget(6), QString());

    recipient->amount()->setSatoshi(49'900);
    model->scheduleFeeEstimates();
    QCOMPARE(model->estimatedFeeForTarget(6), QString());
    QVERIFY(model->feeEstimatePending());

    release_stale_request.release();
    QTRY_VERIFY_WITH_TIMEOUT(fresh_request_started.load(), FEE_ESTIMATE_TIMEOUT_MS);
    const auto release_fresh_on_exit{interfaces::MakeCleanupHandler([&] { release_fresh_request.release(); })};
    QCOMPARE(model->estimatedFeeForTarget(6), QString());
    QVERIFY(model->feeEstimatePending());
    QVERIFY(!model->sendAmountExhaustsBalance());

    release_fresh_request.release();
    QTRY_COMPARE_WITH_TIMEOUT(model->estimatedFeeForTarget(6), QStringLiteral("0.00000200 BTC"), FEE_ESTIMATE_TIMEOUT_MS);
    QTRY_VERIFY_WITH_TIMEOUT(!model->feeEstimatePending(), FEE_ESTIMATE_TIMEOUT_MS);
    QVERIFY(model->sendAmountExhaustsBalance());
    QVERIFY(wallet->calls.createTransaction.load() >= 6);
}

void WalletQmlModelTests::transactionChangedEmitsBalanceChanged()
{
    const QLocale previous_locale;
    const auto restore_locale = qScopeGuard([previous_locale] { QLocale::setDefault(previous_locale); });
    QLocale::setDefault(QLocale::c());

    auto wallet = std::make_unique<MockWallet>();
    auto* wallet_ptr = wallet.get();

    std::atomic<CAmount> balance{50 * COIN};
    interfaces::Wallet::TransactionChangedFn transaction_changed;
    wallet_ptr->get_balance_fn = [&] { return balance.load(); };
    wallet_ptr->handle_transaction_changed_fn = [&](interfaces::Wallet::TransactionChangedFn fn) {
        transaction_changed = std::move(fn);
        return std::unique_ptr<interfaces::Handler>{};
    };

    WalletQmlModel model{std::move(wallet)};
    const auto drain_before_fixture_destruction = qScopeGuard([&] {
        model.beginShutdown();
        QVERIFY(QTest::qWaitFor([&] { return model.backendExecutor()->isDrained(); }, 10000));
    });
    QTRY_VERIFY(model.walletStateReady());
    QSignalSpy balance_spy{&model, &WalletQmlModel::balanceChanged};

    QCOMPARE(model.balance(), QStringLiteral("50.00000000"));
    QVERIFY(transaction_changed);

    balance = 75 * COIN;
    transaction_changed(Txid::FromUint256(uint256{}), CT_UPDATED);

    QTRY_COMPARE(balance_spy.count(), 1);
    QCOMPARE(model.balance(), QStringLiteral("75.00000000"));
}

void WalletQmlModelTests::backendHandlesRetireOffGui_data()
{
    QTest::addColumn<bool>("explicit_close");
    QTest::newRow("ordinary destruction") << false;
    QTest::newRow("close and remove") << true;
}

void WalletQmlModelTests::backendHandlesRetireOffGui()
{
    QFETCH(bool, explicit_close);
    struct Probe {
        std::atomic_bool destroyed{false}, off_gui{false}, removed{false};
        std::atomic_bool registered_correct_thread{true}, disconnected_off_gui{true};
        std::atomic_int registrations{0}, disconnections{0};
    };
    struct RetiringWallet final : StubWallet {
        std::shared_ptr<Probe> probe;
        QThread* gui_thread;
        RetiringWallet(std::shared_ptr<Probe> p, QThread* gui) : probe(std::move(p)), gui_thread(gui) {}
        ~RetiringWallet() override { probe->off_gui = QThread::currentThread() != gui_thread; probe->destroyed = true; }
        void remove() override { probe->removed = QThread::currentThread() != gui_thread; }
        std::unique_ptr<interfaces::Handler> subscribe(bool on_gui = false) {
            ++probe->registrations;
            if ((QThread::currentThread() == gui_thread) != on_gui) probe->registered_correct_thread = false;
            return interfaces::MakeCleanupHandler([result = probe, gui = gui_thread] {
                ++result->disconnections;
                if (QThread::currentThread() == gui) result->disconnected_off_gui = false;
            });
        }
        std::unique_ptr<interfaces::Handler> handleStatusChanged(StatusChangedFn) override { return subscribe(); }
        std::unique_ptr<interfaces::Handler> handleAddressBookChanged(AddressBookChangedFn) override { return subscribe(); }
        std::unique_ptr<interfaces::Handler> handleTransactionChanged(TransactionChangedFn) override { return subscribe(); }
        std::unique_ptr<interfaces::Handler> handleCanGetAddressesChanged(CanGetAddressesChangedFn) override { return subscribe(); }
        std::unique_ptr<interfaces::Handler> handleUnload(UnloadFn) override { return subscribe(true); }
    };
    const auto probe = std::make_shared<Probe>();
    auto wallet = std::make_unique<RetiringWallet>(probe, QThread::currentThread());
    auto model = std::make_unique<WalletQmlModel>(std::move(wallet));
    QTRY_VERIFY(model->walletStateReady());
    const auto executor = model->backendExecutor();
    if (explicit_close) {
        QSignalSpy finished{model.get(), &WalletQmlModel::shutdownFinished};
        model->beginShutdown(true);
        QTRY_COMPARE(finished.size(), 1);
        QVERIFY(probe->destroyed.load());
        QVERIFY(probe->removed.load());
    }
    model.reset();
    QTRY_VERIFY(executor->isDrained());
    QVERIFY(probe->destroyed.load());
    QVERIFY(probe->off_gui.load());
    QCOMPARE(probe->registrations.load(), 5);
    QCOMPARE(probe->disconnections.load(), 5);
    QVERIFY(probe->registered_correct_thread.load());
    QVERIFY(probe->disconnected_off_gui.load());
}

void WalletQmlModelTests::snapshotsKeepGuiResponsiveAndCoalesceInvalidations()
{
    auto [wallet, model] = MakeWalletModel();
    QSemaphore entered, release;
    const auto gui_thread = QThread::currentThread();
    std::atomic_int reads{0};
    std::atomic_bool off_gui{false};
    wallet->get_balance_fn = [&] {
        off_gui = QThread::currentThread() != gui_thread;
        if (++reads == 1) { entered.release(); release.acquire(); }
        return 42 * COIN;
    };
    const auto unblock = qScopeGuard([&] {
        release.release();
        model->beginShutdown();
        if (!QTest::qWaitFor([&] { return model->backendExecutor()->isDrained(); })) qFatal("Wallet queue did not drain");
    });
    model->requestWalletStateRefresh();
    QTRY_VERIFY(entered.available());
    for (int i = 0; i < 100; ++i) model->requestWalletStateRefresh();
    bool heartbeat{false};
    QTimer::singleShot(0, model.get(), [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat);
    QCOMPARE(model->balanceSatoshi(), qint64{10 * COIN});
    auto* recipient = model->sendRecipientList()->currentRecipient();
    recipient->address()->setAddress(VALID_MAINNET_ADDRESS, 0);
    recipient->amount()->setSatoshi(20 * COIN);
    QVERIFY(!recipient->isValid());
    model->availableReceiveAddressTypes();
    model->keyScheme();
    model->addressBalances();
    model->usedAddresses();
    model->getAddressLabel(VALID_MAINNET_ADDRESS);
    QCOMPARE(reads.load(), 1);
    QVERIFY(off_gui.load());
    release.release();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QCOMPARE(model->balanceSatoshi(), qint64{42 * COIN});
    QVERIFY(recipient->isValid());
    QCOMPARE(reads.load(), 2);
    wallet->get_balance_fn = []() -> CAmount { throw std::runtime_error("snapshot failure"); };
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(!model->walletStateError().isEmpty());
    QCOMPARE(model->balanceSatoshi(), qint64{42 * COIN});
}

void WalletQmlModelTests::receiveCompletionDoesNotOverwriteNewDraft()
{
    auto [wallet, model] = MakePasswordWalletModel();
    QSemaphore entered, release;
    const auto gui_thread = QThread::currentThread();
    std::atomic_bool off_gui{false};
    wallet->get_new_destination_fn = [&](OutputType, const std::string&) -> util::Result<CTxDestination> {
        off_gui = QThread::currentThread() != gui_thread;
        entered.release(); release.acquire();
        return DecodeDestination(VALID_MAINNET_ADDRESS.toStdString());
    };
    const auto unblock = qScopeGuard([&] {
        release.release();
        model->beginShutdown();
        if (!QTest::qWaitFor([&] { return model->backendExecutor()->isDrained(); })) qFatal("Wallet queue did not drain");
    });
    model->currentPaymentRequest()->setLabel("Original draft");
    QVERIFY(model->commitPaymentRequest());
    QTRY_VERIFY(entered.available());
    QVERIFY(model->receiveOperationPending());
    QVERIFY(!model->commitPaymentRequest());
    model->currentPaymentRequest()->clear();
    model->currentPaymentRequest()->setLabel("New draft");
    bool heartbeat{false};
    QTimer::singleShot(0, model.get(), [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat);
    QVERIFY(off_gui.load());
    release.release();
    QTRY_VERIFY(!model->receiveOperationPending());
    QCOMPARE(model->currentPaymentRequest()->label(), QStringLiteral("New draft"));
    QVERIFY(model->currentPaymentRequest()->id().isEmpty());
    QCOMPARE(model->receiveRequests()->count(), 1);
    QVERIFY(!model->receiveOperationError().isEmpty());
}

void WalletQmlModelTests::receiveSaveRetiresAddressAfterDraftChanges_data()
{
    QTest::addColumn<bool>("replace_address");
    QTest::newRow("wallet switched away and back") << false;
    QTest::newRow("another address selected") << true;
}

void WalletQmlModelTests::receiveSaveRetiresAddressAfterDraftChanges()
{
    QFETCH(bool, replace_address);
    struct DelayedSaveWallet : FakePasswordWallet {
        QSemaphore saved, release;
        bool setAddressReceiveRequest(const CTxDestination& destination, const std::string& id, const std::string& blob) override
        {
            const bool result = FakePasswordWallet::setAddressReceiveRequest(destination, id, blob);
            saved.release();
            release.acquire();
            return result;
        }
    };
    QSettings settings;
    settings.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel<DelayedSaveWallet>();
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress()));
    const auto saved_address = model->receivingAddress()->address();
    const auto unblock = qScopeGuard([&] {
        wallet->release.release(10);
        model->beginShutdown();
        if (!QTest::qWaitFor([&] { return model->backendExecutor()->isDrained(); })) qFatal("Wallet queue did not drain");
    });
    model->currentPaymentRequest()->amount()->setSatoshi(5'000);
    QVERIFY(model->commitReceivingPaymentRequest());
    QTRY_VERIFY(wallet->saved.available());
    model->currentPaymentRequest()->clear();
    model->currentPaymentRequest()->setLabel("Another draft");
    if (replace_address) model->receivingAddress()->setDestination(DecodeDestination(VALID_MAINNET_P2SH_ADDRESS.toStdString()));
    wallet->release.release();
    QTRY_VERIFY(!model->receiveOperationPending());
    QCOMPARE(model->receiveRequests()->count(), 1);
    QCOMPARE(model->currentPaymentRequest()->label(), QStringLiteral("Another draft"));
    QVERIFY(model->currentPaymentRequest()->id().isEmpty());
    QCOMPARE(model->receivingAddress()->address(), replace_address ? VALID_MAINNET_P2SH_ADDRESS : QString{});
    QVERIFY(!settings.contains("receiveAddressTypes/fake-wallet/address"));

    if (replace_address) return;
    wallet->get_new_destination_fn = [](OutputType, const std::string&) -> util::Result<CTxDestination> {
        return DecodeDestination(VALID_MAINNET_P2SH_ADDRESS.toStdString());
    };
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress()));
    QVERIFY(model->receivingAddress()->address() != saved_address);
    wallet->release.release();
    QVERIFY(CompleteReceive(*model, model->commitReceivingPaymentRequest()));
    CMutableTransaction tx;
    tx.vout.emplace_back(5'000, GetScriptForDestination(DecodeDestination(saved_address.toStdString())));
    wallet->setTransactionDetails(MakeIncomingPayment(std::move(tx), {true}));
    wallet->release.release(10);
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(model->loadPaymentRequest("1"));
    QCOMPARE(model->currentPaymentRequest()->receivedAmountSatoshi(), qint64{5'000});
    QVERIFY(model->loadPaymentRequest("2"));
    QCOMPARE(model->currentPaymentRequest()->receivedAmountSatoshi(), qint64{0});
}

void WalletQmlModelTests::receiveSaveSurvivesRefreshFailure()
{
    struct FailedRefreshWallet : FakePasswordWallet {
        std::atomic_bool fail_refresh{false};
        std::vector<interfaces::WalletAddress> getAddresses() override
        {
            if (fail_refresh && !saved_receive_requests.empty()) throw std::runtime_error("post-save read failure");
            return FakePasswordWallet::getAddresses();
        }
    };
    QSettings{}.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel<FailedRefreshWallet>();
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress()));
    model->currentPaymentRequest()->setLabel("Saved once");
    wallet->fail_refresh = true;
    QVERIFY(CompleteReceive(*model, model->commitReceivingPaymentRequest()));
    QCOMPARE(model->currentPaymentRequest()->id(), QStringLiteral("1"));
    QVERIFY(model->receivingAddress()->address().isEmpty());
    QVERIFY(model->receiveOperationError().isEmpty());
    QVERIFY(!model->walletStateError().isEmpty());
    QCOMPARE(wallet->saved_receive_requests.size(), size_t{1});
    QCOMPARE(model->receiveRequests()->count(), 1);
    QVERIFY(model->loadPaymentRequestDetail(QStringLiteral("1")));
    QCOMPARE(model->detailPaymentRequest()->label(), QStringLiteral("Saved once"));
    wallet->fail_refresh = false;
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QCOMPARE(model->currentPaymentRequest()->id(), QStringLiteral("1"));
    QCOMPARE(wallet->saved_receive_requests.size(), size_t{1});
    QCOMPARE(model->receiveRequests()->count(), 1);
    QVERIFY(model->walletStateError().isEmpty());
}

void WalletQmlModelTests::receiveRemoveSurvivesRefreshFailure()
{
    struct FailedRefreshWallet : FakePasswordWallet {
        std::atomic_bool fail_refresh{false};
        std::vector<interfaces::WalletAddress> getAddresses() override
        {
            if (fail_refresh && saved_receive_requests.empty()) throw std::runtime_error("post-remove read failure");
            return FakePasswordWallet::getAddresses();
        }
    };
    QSettings{}.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel<FailedRefreshWallet>();
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress()));
    model->currentPaymentRequest()->setLabel("Removed once");
    QVERIFY(CompleteReceive(*model, model->commitReceivingPaymentRequest()));
    QCOMPARE(model->receiveRequests()->count(), 1);
    wallet->fail_refresh = true;
    QVERIFY(CompleteReceive(*model, model->removeReceiveRequest(QStringLiteral("1"))));
    QVERIFY(!model->walletStateError().isEmpty());
    QVERIFY(wallet->saved_receive_requests.empty());
    QCOMPARE(model->receiveRequests()->count(), 0);
    QVERIFY(!model->loadPaymentRequestDetail(QStringLiteral("1")));
}

void WalletQmlModelTests::restoredReceivingPreferenceSkipsSavedRequest()
{
    QSettings settings;
    settings.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel();
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress()));
    const auto address = model->receivingAddress()->address();
    model->currentPaymentRequest()->setLabel("Unpaid saved request");
    QVERIFY(CompleteReceive(*model, model->commitReceivingPaymentRequest()));
    auto restored_wallet = std::make_unique<FakePasswordWallet>();
    restored_wallet->saved_receive_requests = wallet->saved_receive_requests;
    restored_wallet->get_new_destination_fn = [](OutputType, const std::string&) -> util::Result<CTxDestination> {
        return DecodeDestination(VALID_MAINNET_P2SH_ADDRESS.toStdString());
    };
    model->beginShutdown();
    QTRY_VERIFY(model->backendExecutor()->isDrained());
    settings.setValue("receiveAddressTypes/fake-wallet/address", address);
    settings.sync();
    WalletModelHarness<FakePasswordWallet> restored{restored_wallet.get(), std::make_unique<WalletQmlModel>(std::move(restored_wallet))};
    QTRY_VERIFY(restored.model->walletStateReady());
    QVERIFY(CompleteReceive(*restored.model, restored.model->ensureReceivingAddress()));
    QCOMPARE(restored.model->receivingAddress()->address(), VALID_MAINNET_P2SH_ADDRESS);
    // Check persisted requests again when saving, even if a stale GUI object
    // supplies the old address directly.
    restored.model->receivingAddress()->setDestination(DecodeDestination(address.toStdString()));
    restored.model->currentPaymentRequest()->setLabel("Must not duplicate");
    QVERIFY(!CompleteReceive(*restored.model, restored.model->commitReceivingPaymentRequest()));
    QCOMPARE(restored.wallet->saved_receive_requests.size(), size_t{1});
    settings.remove("receiveAddressTypes/fake-wallet");
}

void WalletQmlModelTests::processedBlockRefreshesBalanceWithoutTransactionNotification()
{
    struct MaturingWallet : StubWallet {
        std::atomic_bool matured{false}, busy{false}, delay{false}, off_gui{true};
        std::atomic_int reads{0};
        QSemaphore entered, release;
        QThread* gui{QThread::currentThread()};
        bool tryGetBalances(interfaces::WalletBalances& balances, uint256& block) override
        {
            if (QThread::currentThread() == gui) off_gui = false;
            if (delay.exchange(false)) { entered.release(); release.acquire(); }
            if (busy) return false;
            block = matured ? uint256::ONE : uint256{};
            balances.balance = getBalance();
            return true;
        }
        CAmount getBalance() override { return matured ? 50 * COIN : 0; }
        CAmount getAvailableBalance(const wallet::CCoinControl&) override { return getBalance(); }
        std::vector<interfaces::WalletAddress> getAddresses() override { ++reads; return {}; }
    };
    auto owned = std::make_unique<MaturingWallet>();
    WalletModelHarness<MaturingWallet> harness{owned.get(), std::make_unique<WalletQmlModel>(std::move(owned))};
    auto* wallet = harness.wallet;
    auto* model = harness.model.get();
    const auto unblock = qScopeGuard([&] {
        wallet->release.release();
        model->beginShutdown();
        if (!QTest::qWaitFor([&] { return model->backendExecutor()->isDrained(); })) qFatal("Wallet queue did not drain");
    });
    QTRY_VERIFY(model->walletStateReady());
    auto* recipient = model->sendRecipientList()->currentRecipient();
    recipient->setAddress(VALID_MAINNET_ADDRESS);
    recipient->amount()->setSatoshi(COIN);
    QVERIFY(!recipient->isValid());
    wallet->delay = true;
    QTRY_VERIFY_WITH_TIMEOUT(wallet->entered.available(), 3'000);
    bool heartbeat{false};
    QTimer::singleShot(0, model, [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat);
    QCOMPARE(wallet->reads.load(), 1);
    // The node may already have announced its new tip while the wallet is
    // still busy processing it. A failed try-lock must be retried later.
    wallet->busy = true;
    wallet->matured = true;
    wallet->release.release();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QCOMPARE(model->balanceSatoshi(), qint64{0});
    wallet->busy = false;
    QTRY_COMPARE_WITH_TIMEOUT(model->balanceSatoshi(), qint64{50 * COIN}, 3'000);
    QVERIFY(recipient->isValid());
    recipient->clear();
    recipient->setAddress(VALID_MAINNET_ADDRESS);
    recipient->amount()->setSatoshi(COIN);
    QVERIFY(recipient->isValid());
    QVERIFY(wallet->off_gui.load());
    const int reads = wallet->reads;
    QTest::qWait(1'100);
    QCOMPARE(wallet->reads.load(), reads);
}

void WalletQmlModelTests::capabilitiesRefreshAfterDescriptorImport()
{
    struct ImportWallet : StubWallet {
        std::atomic_bool capable{false};
        CanGetAddressesChangedFn changed;
        bool canGetAddresses() override { return capable; }
        bool taprootEnabled() override { return capable; }
        std::unique_ptr<interfaces::Handler> handleCanGetAddressesChanged(CanGetAddressesChangedFn fn) override
        {
            changed = std::move(fn);
            return MakeNoopHandler();
        }
    };
    auto owned = std::make_unique<ImportWallet>();
    WalletModelHarness<ImportWallet> harness{owned.get(), std::make_unique<WalletQmlModel>(std::move(owned))};
    QTRY_VERIFY(harness.model->walletStateReady());
    QVERIFY(harness.model->availableReceiveAddressTypes().isEmpty());
    QVERIFY(harness.wallet->changed);
    harness.wallet->capable = true;
    std::thread notification{[&] { harness.wallet->changed(); }};
    notification.join();
    QTRY_VERIFY(!harness.model->availableReceiveAddressTypes().isEmpty());
    QCOMPARE(harness.model->defaultReceiveAddressType(), QStringLiteral("bech32m"));
}

void WalletQmlModelTests::unloadIsConnectedBeforeBackgroundSubscriptions()
{
    struct SubscriptionWallet : StubWallet {
        QSemaphore entered, release;
        std::mutex mutex;
        UnloadFn unload;
        std::unique_ptr<interfaces::Handler> handleStatusChanged(StatusChangedFn) override
        {
            entered.release();
            release.acquire();
            return MakeNoopHandler();
        }
        std::unique_ptr<interfaces::Handler> handleUnload(UnloadFn fn) override
        {
            std::lock_guard lock{mutex};
            unload = std::move(fn);
            return MakeNoopHandler();
        }
        bool notifyUnload()
        {
            std::lock_guard lock{mutex};
            if (!unload) return false;
            unload();
            return true;
        }
    };
    auto owned = std::make_unique<SubscriptionWallet>();
    WalletModelHarness<SubscriptionWallet> harness{owned.get(), std::make_unique<WalletQmlModel>(std::move(owned))};
    const auto unblock = qScopeGuard([&] {
        harness.wallet->release.release();
        harness.model->beginShutdown();
        if (!QTest::qWaitFor([&] { return harness.model->backendExecutor()->isDrained(); })) qFatal("Wallet queue did not drain");
    });
    QSignalSpy unloaded{harness.model.get(), &WalletQmlModel::walletUnloaded};
    QTRY_VERIFY(harness.wallet->entered.available());
    QVERIFY(harness.wallet->notifyUnload());
    QTRY_COMPARE(unloaded.count(), 1);
    QVERIFY(!harness.model->walletStateReady());
}

void WalletQmlModelTests::signingRunsOffGuiAndDiscardsClearedResult()
{
    auto [wallet, model] = MakePasswordWalletModel();
    QSemaphore entered, release;
    const auto gui_thread = QThread::currentThread();
    std::atomic_bool off_gui{false};
    wallet->sign_message_fn = [&](const std::string&, const PKHash&, std::string& signature) {
        off_gui = QThread::currentThread() != gui_thread;
        entered.release(); release.acquire();
        signature = "discarded";
        return SigningResult::OK;
    };
    const auto unblock = qScopeGuard([&] {
        release.release();
        model->beginShutdown();
        if (!QTest::qWaitFor([&] { return model->backendExecutor()->isDrained(); })) qFatal("Wallet queue did not drain");
    });
    auto* signing = model->signVerifyMessageModel();
    QVERIFY(signing->signMessageWithPassphrase(VALID_MAINNET_ADDRESS, "message", "secret"));
    QTRY_VERIFY(entered.available());
    QVERIFY(signing->signingPending());
    QVERIFY(!signing->signMessage(VALID_MAINNET_ADDRESS, "duplicate"));
    signing->clear();
    bool heartbeat{false};
    QTimer::singleShot(0, model.get(), [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat);
    release.release();
    QTRY_VERIFY(!signing->signingPending());
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(signing->signature().isEmpty());
    QVERIFY(off_gui.load());
    QVERIFY(wallet->locked);
    QCOMPARE(wallet->lock_calls, 1);
    wallet->sign_message_fn = [](const std::string&, const PKHash&, std::string&) -> SigningResult { throw std::runtime_error("signing failed"); };
    QVERIFY(signing->signMessageWithPassphrase(VALID_MAINNET_ADDRESS, "message", "secret"));
    QTRY_VERIFY(!signing->signingPending());
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(!signing->signingError().isEmpty());
    QVERIFY(wallet->locked);
    QCOMPARE(wallet->lock_calls, 2);
}

void WalletQmlModelTests::shutdownDeliversPendingWalletResults()
{
    QSettings{}.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel();
    QSemaphore entered, release;
    const auto new_destination = wallet->get_new_destination_fn;
    wallet->get_new_destination_fn = [&, new_destination](OutputType type, const std::string& label) {
        entered.release();
        release.acquire();
        return new_destination(type, label);
    };
    const auto unblock = qScopeGuard([&] {
        release.release();
        if (!QTest::qWaitFor([&] { return model->backendExecutor()->isDrained(); })) qFatal("Wallet queue did not drain");
    });
    QSignalSpy finished{model.get(), &WalletQmlModel::receiveOperationFinished};
    QVERIFY(model->ensureReceivingAddress());
    QTRY_VERIFY(entered.available());
    QVERIFY(model->setCoinsLocked({COutPoint{Txid{}, 0}}, true));
    QVERIFY(model->coinLockPending());

    model->beginShutdown();
    release.release();
    QTRY_VERIFY(model->backendExecutor()->isDrained());
    QTRY_VERIFY(!model->receiveOperationPending());
    QCOMPARE(finished.size(), 1);
    QVERIFY(!model->coinLockPending());
    QVERIFY(!model->receiveRequestReconciliationPending());
}

void WalletQmlModelTests::supersededFeeEstimateDoesNotRun()
{
    auto [wallet, model] = MakeWalletModel();
    SetValidRecipient(*model);
    model->setCustomFeeEnabled(true);
    model->setCustomFeeRate("1");
    ThreadSafeCallLog<FeeEstimateCall> calls;
    std::atomic_bool first_call_blocked{false};
    std::atomic_bool first_call_started{false};
    QSemaphore release_first_call;
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>& recipients,
                                        const wallet::CCoinControl& coin_control,
                                        bool sign,
                                        int& change_pos,
                                        CAmount& fee) -> util::Result<CTransactionRef> {
        calls.Append({
            coin_control.m_confirm_target.value_or(0),
            sign,
            coin_control.HasSelected() || !coin_control.ListSelected().empty(),
            coin_control.m_feerate ? std::optional<CAmount>{coin_control.m_feerate->GetFeePerK()} : std::nullopt,
            recipients.size(),
        });
        change_pos = -1;
        fee = 100;
        if (!first_call_blocked.exchange(true)) {
            first_call_started = true;
            release_first_call.acquire();
        }
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };
    const auto unblock = qScopeGuard([&] { release_first_call.release(); });

    model->scheduleFeeEstimates();
    QTRY_VERIFY_WITH_TIMEOUT(first_call_started.load(), FEE_ESTIMATE_TIMEOUT_MS);
    for (const auto* rate : {"2", "3"}) {
        model->setCustomFeeRate(rate);
        model->scheduleFeeEstimates();
        QTest::qWait(FEE_ESTIMATE_DEBOUNCE_MS * 3);
    }
    release_first_call.release();
    QTRY_VERIFY_WITH_TIMEOUT(!model->feeEstimatePending(), FEE_ESTIMATE_TIMEOUT_MS);
    QCOMPARE(model->estimatedFeeRate(), QString("3"));
    const auto snapshot = calls.Snapshot();
    QVERIFY(std::none_of(snapshot.begin(), snapshot.end(), [](const FeeEstimateCall& call) { return call.fee_rate == CAmount{2'000}; }));
    QVERIFY(std::any_of(snapshot.begin(), snapshot.end(), [](const FeeEstimateCall& call) { return call.fee_rate == CAmount{3'000}; }));
}

void WalletQmlModelTests::shutdownDeliversPendingMessageVerification()
{
    QSettings{}.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel();
    QSemaphore entered, release;
    const auto new_destination = wallet->get_new_destination_fn;
    wallet->get_new_destination_fn = [&, new_destination](OutputType type, const std::string& label) {
        entered.release();
        release.acquire();
        return new_destination(type, label);
    };
    const auto unblock = qScopeGuard([&] {
        release.release();
        if (!QTest::qWaitFor([&] { return model->backendExecutor()->isDrained(); })) qFatal("Wallet queue did not drain");
    });
    QVERIFY(model->ensureReceivingAddress());
    QTRY_VERIFY(entered.available());
    auto* messages = model->signVerifyMessageModel();
    QVERIFY(messages->verifyMessage(VALID_MAINNET_ADDRESS, "message", "not a signature"));
    QVERIFY(messages->verificationPending());

    model->beginShutdown();
    release.release();
    QTRY_VERIFY(model->backendExecutor()->isDrained());
    // Closing the wallet clears the page, so the result itself is discarded.
    QTRY_VERIFY(!messages->verificationPending());
    QVERIFY(!messages->verificationValid());
}

void WalletQmlModelTests::receiveCommandsReadWalletTwice()
{
    struct CountingWallet : FakePasswordWallet {
        std::atomic_int reads{0};
        std::atomic<wallet::CWallet*> raw_wallet{nullptr};
        std::set<interfaces::WalletTx> getWalletTxs() override
        {
            ++reads;
            return FakePasswordWallet::getWalletTxs();
        }
        wallet::CWallet* wallet() override { return raw_wallet; }
    };
    // Save and EnsureAddress validate under cs_wallet, so give the fake a real lock.
    wallet::CWallet raw_wallet{nullptr, "read-count-test", nullptr};
    QSettings{}.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel<CountingWallet>();
    wallet->raw_wallet = &raw_wallet;
    wallet->reads = 0;
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress()));
    QCOMPARE(wallet->reads.load(), 2);
    model->currentPaymentRequest()->setLabel("Read twice");
    wallet->reads = 0;
    QVERIFY(CompleteReceive(*model, model->commitReceivingPaymentRequest()));
    QCOMPARE(wallet->reads.load(), 2);
}

void WalletQmlModelTests::sendBalanceReadsCachedState()
{
    auto [wallet, model] = MakeWalletModel();
    const auto gui_thread = QThread::currentThread();
    std::atomic_int gui_reads{0};
    std::atomic_int selected_reads{0};
    wallet->get_available_balance_fn = [&](const wallet::CCoinControl& coin_control) {
        if (QThread::currentThread() == gui_thread) ++gui_reads;
        if (!coin_control.HasSelected()) return CAmount{100'000};
        ++selected_reads;
        return CAmount{200'000};
    };
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    SetValidRecipient(*model);
    QCOMPARE(model->availableSendBalanceSatoshi(), 100'000);
    QVERIFY(!model->sendAmountExhaustsBalance());

    const COutPoint selected{Txid::FromUint256(uint256::ONE), 1};
    model->selectCoin(selected);
    // An unknown selected balance is pending, not insufficient.
    QVERIFY(model->sendBalancePending());
    QVERIFY(!model->sendAmountExhaustsBalance());
    QTRY_VERIFY(!model->sendBalancePending());
    QVERIFY(!model->sendAmountExhaustsBalance());
    QVERIFY(selected_reads.load() > 0);

    model->unselectCoin(selected);
    QVERIFY(!model->sendAmountExhaustsBalance());
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QCOMPARE(gui_reads.load(), 0);
}

void WalletQmlModelTests::sendWaitsForPendingCoinLock()
{
    auto [wallet, model] = MakeWalletModel();
    wallet->get_available_balance_fn = [](const wallet::CCoinControl&) { return CAmount{200'000}; };
    bool create_transaction_called{false};
    wallet->create_transaction_fn = [&](const std::vector<wallet::CRecipient>&, const wallet::CCoinControl&, bool,
                                        int& change_pos, CAmount& fee) -> util::Result<CTransactionRef> {
        create_transaction_called = true;
        change_pos = -1;
        fee = 200;
        return util::Result<CTransactionRef>{MakeTransactionRef(CMutableTransaction{})};
    };
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    SetValidRecipient(*model);
    const COutPoint selected{Txid::FromUint256(uint256::ONE), 1};
    model->selectCoin(selected);
    QTRY_VERIFY(!model->sendBalancePending());

    QSemaphore entered, release;
    const auto release_worker = qScopeGuard([&] { if (release.available() == 0) release.release(); });
    model->backendExecutor()->submit(model.get(), [&] { entered.release(); release.acquire(); }, [] {});
    QTRY_COMPARE(entered.available(), 1);
    QSignalSpy lock_state{model.get(), &WalletQmlModel::coinLockStateChanged};
    QVERIFY(model->setCoinsLocked({selected}, true));
    QVERIFY(model->coinLockPending());
    QCOMPARE(lock_state.size(), 1);
    // The selected coin may be locked before the transaction is prepared.
    QVERIFY(!model->prepareTransaction());
    QVERIFY(!create_transaction_called);
    QVERIFY(!model->transactionError().isEmpty());

    release.release();
    QTRY_VERIFY(!model->coinLockPending());
    QVERIFY(model->prepareTransaction());
    QVERIFY(create_transaction_called);
}

void WalletQmlModelTests::externalCoinLockRefreshesAvailableBalance()
{
    struct LockingWallet : FakePasswordWallet {
        std::mutex mutex;
        std::set<COutPoint> locked_coins;
        void listLockedCoins(std::vector<COutPoint>& outputs) override
        {
            std::lock_guard lock{mutex};
            outputs.assign(locked_coins.begin(), locked_coins.end());
        }
        bool lock_after_balance{false};
        CAmount getAvailableBalance(const wallet::CCoinControl&) override
        {
            std::lock_guard lock{mutex};
            const CAmount balance{locked_coins.empty() ? 150 * COIN : 100 * COIN};
            if (std::exchange(lock_after_balance, false)) locked_coins.insert(COutPoint{Txid::FromUint256(uint256::ONE), 0});
            return balance;
        }
    };
    auto [wallet, model] = MakePasswordWalletModel<LockingWallet>();
    QCOMPARE(model->availableSendBalanceSatoshi(), 150 * COIN);

    {
        std::lock_guard lock{wallet->mutex};
        wallet->locked_coins.insert(COutPoint{Txid::FromUint256(uint256::ONE), 0});
    }
    QTRY_COMPARE_WITH_TIMEOUT(model->availableSendBalanceSatoshi(), 100 * COIN, 5000);
    {
        std::lock_guard lock{wallet->mutex};
        wallet->locked_coins.clear();
    }
    QTRY_COMPARE_WITH_TIMEOUT(model->availableSendBalanceSatoshi(), 150 * COIN, 5000);

    // A lock between the balance and lock-set reads must still be seen by the next poll.
    {
        std::lock_guard lock{wallet->mutex};
        wallet->lock_after_balance = true;
    }
    model->requestWalletStateRefresh();
    QTRY_COMPARE_WITH_TIMEOUT(model->availableSendBalanceSatoshi(), 100 * COIN, 5000);
}

void WalletQmlModelTests::evictedTransactionRefreshesAvailableBalance()
{
    struct EvictingWallet : FakePasswordWallet {
        std::atomic<wallet::CWallet*> raw_wallet{nullptr};
        std::atomic_bool change_spendable{true};
        wallet::CWallet* wallet() override { return raw_wallet; }
        CAmount getAvailableBalance(const wallet::CCoinControl&) override { return change_spendable ? 150 * COIN : 100 * COIN; }
    };
    wallet::CWallet raw_wallet{nullptr, "eviction-test", nullptr};
    CMutableTransaction outgoing;
    outgoing.vout.emplace_back(50 * COIN, CScript{} << OP_TRUE);
    const auto tx = MakeTransactionRef(std::move(outgoing));
    {
        LOCK(raw_wallet.cs_wallet);
        raw_wallet.SetLastBlockProcessed(0, uint256{});
        raw_wallet.mapWallet.emplace(std::piecewise_construct, std::forward_as_tuple(tx->GetHash()),
                                     std::forward_as_tuple(tx, wallet::TxStateInMempool{}));
    }
    auto [wallet, model] = MakePasswordWalletModel<EvictingWallet>();
    wallet->raw_wallet = &raw_wallet;
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QCOMPARE(model->availableSendBalanceSatoshi(), 150 * COIN);

    // Eviction updates the transaction without a wallet notification.
    {
        LOCK(raw_wallet.cs_wallet);
        wallet->change_spendable = false;
        raw_wallet.mapWallet.at(tx->GetHash()).m_state = wallet::TxStateInactive{};
    }
    QTRY_COMPARE_WITH_TIMEOUT(model->availableSendBalanceSatoshi(), 100 * COIN, 5000);
}

void WalletQmlModelTests::sendDoesNotRelyOnAnotherTemporaryUnlock()
{
    auto [wallet, model] = MakePasswordWalletModel();
    SetPasswordRecipient(*model, 10'000);
    QSemaphore entered, release;
    wallet->sign_message_fn = [&](const std::string&, const PKHash&, std::string& signature) {
        entered.release();
        release.acquire();
        signature = "signature";
        return SigningResult::OK;
    };
    auto* signing = model->signVerifyMessageModel();
    const auto unblock = qScopeGuard([&] {
        release.release();
        if (!QTest::qWaitFor([&] { return !signing->signingPending(); })) qFatal("Signing did not finish");
    });
    QVERIFY(signing->signMessageWithPassphrase(VALID_MAINNET_ADDRESS, "message", "secret"));
    QTRY_VERIFY(entered.available());
    QVERIFY(!wallet->locked);

    const auto created = wallet->create_transaction_sign_args.size();
    QVERIFY(!model->prepareTransaction());
    QCOMPARE(wallet->create_transaction_sign_args.size(), created);
    QVERIFY(!model->transactionError().isEmpty());

    release.release();
    QTRY_VERIFY(!signing->signingPending());
    QVERIFY(wallet->locked);
    QVERIFY(!model->prepareTransaction());
    QVERIFY(model->transactionNeedsUnlock());
    QVERIFY(model->prepareTransactionWithPassphrase("secret"));
    QVERIFY(wallet->locked);
}

void WalletQmlModelTests::passwordChangeWaitsForTheUnlockSession()
{
    auto [wallet, model] = MakePasswordWalletModel();
    {
        auto held = model->unlockSession()->acquire();
        QVERIFY(!model->changeWalletPassphrase("secret", "new-secret"));
        QCOMPARE(wallet->change_passphrase_calls, 0);
        QCOMPARE(model->settingsError(), QString("The wallet is busy with another operation. Try again in a moment."));
    }
    QVERIFY(model->changeWalletPassphrase("secret", "new-secret"));
    QCOMPARE(wallet->change_passphrase_calls, 1);
}

void WalletQmlModelTests::signingWaitsForTheUnlockSession()
{
    auto [wallet, model] = MakePasswordWalletModel();
    auto* signing = model->signVerifyMessageModel();
    auto held = model->unlockSession()->acquire();
    QVERIFY(signing->signMessageWithPassphrase(VALID_MAINNET_ADDRESS, "message", "secret"));
    QTest::qWait(100);
    QVERIFY(signing->signingPending());
    QCOMPARE(wallet->unlock_calls, 0);
    held.unlock();
    QTRY_VERIFY(!signing->signingPending());
    QCOMPARE(wallet->sign_message_calls, 1);
    QVERIFY(wallet->locked);
}

void WalletQmlModelTests::unencryptedWalletIgnoresTheUnlockSession()
{
    QSettings{}.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->encrypted = false;
    wallet->locked = false;
    SetPasswordRecipient(*model, 10'000);

    // Without a password there is no lock state to protect, so nothing waits for the session.
    auto held = model->unlockSession()->acquire();
    QVERIFY(model->prepareTransaction());
    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress(true)));
    auto* signing = model->signVerifyMessageModel();
    QVERIFY(signing->signMessage(VALID_MAINNET_ADDRESS, "message"));
    QTRY_VERIFY(!signing->signingPending());
    QCOMPARE(signing->signature(), QStringLiteral("fake-signature"));
}

void WalletQmlModelTests::ownNotificationsDoNotRereadTheWallet()
{
    struct NotifyingWallet : FakePasswordWallet {
        std::atomic_int reads{0};
        AddressBookChangedFn address_book_changed;
        std::set<interfaces::WalletTx> getWalletTxs() override
        {
            ++reads;
            return FakePasswordWallet::getWalletTxs();
        }
        std::unique_ptr<interfaces::Handler> handleAddressBookChanged(AddressBookChangedFn fn) override
        {
            address_book_changed = std::move(fn);
            return MakeNoopHandler();
        }
        bool setAddressBook(const CTxDestination& dest, const std::string& name, const std::optional<wallet::AddressPurpose>& purpose) override
        {
            FakePasswordWallet::setAddressBook(dest, name, purpose);
            address_book_changed(dest, name, true, wallet::AddressPurpose::RECEIVE, CT_UPDATED);
            return true;
        }
    };
    auto [wallet, model] = MakePasswordWalletModel<NotifyingWallet>();
    QTRY_VERIFY(wallet->address_book_changed);
    const auto destination = DecodeDestination(VALID_MAINNET_ADDRESS.toStdString());

    // The command's own read already covers the notification its write emits.
    wallet->reads = 0;
    QVERIFY(CompleteReceive(*model, model->setAddressLabel(VALID_MAINNET_ADDRESS, "Groceries")));
    QTest::qWait(200);
    QCOMPARE(wallet->reads.load(), 2);
    QCOMPARE(model->getAddressLabel(VALID_MAINNET_ADDRESS), QStringLiteral("Groceries"));

    wallet->get_address_label = "Changed elsewhere";
    wallet->address_book_changed(destination, "Changed elsewhere", true, wallet::AddressPurpose::RECEIVE, CT_UPDATED);
    QTRY_COMPARE(model->getAddressLabel(VALID_MAINNET_ADDRESS), QStringLiteral("Changed elsewhere"));
    QCOMPARE(wallet->reads.load(), 3);
}

void WalletQmlModelTests::failedReadsRetryWithDelay()
{
    struct FailingWallet : FakePasswordWallet {
        std::atomic_int reads{0};
        std::atomic_bool fail{false};
        AddressBookChangedFn address_book_changed;
        std::set<interfaces::WalletTx> getWalletTxs() override
        {
            ++reads;
            if (fail) throw std::runtime_error("read failure");
            return FakePasswordWallet::getWalletTxs();
        }
        std::unique_ptr<interfaces::Handler> handleAddressBookChanged(AddressBookChangedFn fn) override
        {
            address_book_changed = std::move(fn);
            return MakeNoopHandler();
        }
    };
    auto [wallet, model] = MakePasswordWalletModel<FailingWallet>();
    QTRY_VERIFY(wallet->address_book_changed);
    QSignalSpy changes{model.get(), &WalletQmlModel::walletStateChanged};
    wallet->fail = true;
    wallet->reads = 0;
    wallet->address_book_changed(DecodeDestination(VALID_MAINNET_ADDRESS.toStdString()), "", true, wallet::AddressPurpose::RECEIVE, CT_UPDATED);
    QTRY_VERIFY(!model->walletStateError().isEmpty());
    QTest::qWait(500);
    QCOMPARE(wallet->reads.load(), 1);
    QCOMPARE(changes.size(), 1);

    // The refresh is still owed and runs once the wallet can be read again.
    wallet->fail = false;
    QTRY_VERIFY_WITH_TIMEOUT(model->walletStateError().isEmpty(), 5000);
}

void WalletQmlModelTests::recoveredSnapshotEndsTheRetryDelay()
{
    struct FailingWallet : FakePasswordWallet {
        std::atomic_bool fail{false};
        AddressBookChangedFn address_book_changed;
        std::set<interfaces::WalletTx> getWalletTxs() override
        {
            if (fail) throw std::runtime_error("read failure");
            return FakePasswordWallet::getWalletTxs();
        }
        std::unique_ptr<interfaces::Handler> handleAddressBookChanged(AddressBookChangedFn fn) override
        {
            address_book_changed = std::move(fn);
            return MakeNoopHandler();
        }
    };
    auto [wallet, model] = MakePasswordWalletModel<FailingWallet>();
    QTRY_VERIFY(wallet->address_book_changed);
    const auto destination = DecodeDestination(VALID_MAINNET_ADDRESS.toStdString());
    wallet->fail = true;
    wallet->address_book_changed(destination, "", true, wallet::AddressPurpose::RECEIVE, CT_UPDATED);
    QTRY_VERIFY(!model->walletStateError().isEmpty());
    QTest::qWait(1'200);
    wallet->fail = false;

    // A command's fresh snapshot recovers the state; the next change must not wait out the old delay.
    QVERIFY(CompleteReceive(*model, model->setAddressLabel(VALID_MAINNET_ADDRESS, "Groceries")));
    QVERIFY(model->walletStateError().isEmpty());
    wallet->get_address_label = "Changed elsewhere";
    wallet->address_book_changed(destination, "Changed elsewhere", true, wallet::AddressPurpose::RECEIVE, CT_UPDATED);
    QTRY_COMPARE_WITH_TIMEOUT(model->getAddressLabel(VALID_MAINNET_ADDRESS), QStringLiteral("Changed elsewhere"), 500);
}

void WalletQmlModelTests::rejectedAddressRequestKeepsReceiveDraft()
{
    QSettings{}.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel();
    model->currentPaymentRequest()->setLabel(QStringLiteral("Draft in progress"));
    QSemaphore entered, release;
    const auto new_destination = wallet->get_new_destination_fn;
    wallet->get_new_destination_fn = [&, new_destination](OutputType type, const std::string& label) {
        entered.release();
        release.acquire();
        return new_destination(type, label);
    };
    const auto unblock = qScopeGuard([&] {
        release.release();
        if (!QTest::qWaitFor([&] { return !model->receiveOperationPending(); })) qFatal("Receive operation did not finish");
    });
    QVERIFY(model->ensureReceivingAddress());
    QTRY_VERIFY(entered.available());

    QVERIFY(!model->setCurrentPaymentRequestAddress(VALID_MAINNET_P2SH_ADDRESS));
    QCOMPARE(model->currentPaymentRequest()->label(), QStringLiteral("Draft in progress"));
    QVERIFY(model->currentPaymentRequest()->address() != VALID_MAINNET_P2SH_ADDRESS);
    QVERIFY(model->receivingAddress()->address() != VALID_MAINNET_P2SH_ADDRESS);
}

void WalletQmlModelTests::untouchedPrefilledNoteFollowsLaterLabel()
{
    QSettings{}.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_address_label = "Rent";
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(CompleteReceive(*model, model->setCurrentPaymentRequestAddress(VALID_MAINNET_ADDRESS)));
    QCOMPARE(model->currentPaymentRequest()->noteSelf(), QStringLiteral("Rent"));

    wallet->get_address_label = "Landlord";
    model->requestWalletStateRefresh();
    QTRY_COMPARE(model->currentPaymentRequest()->noteSelf(), QStringLiteral("Landlord"));
    const auto writes = wallet->set_address_book_calls;
    QVERIFY(CompleteReceive(*model, model->commitReceivingPaymentRequest()));
    QCOMPARE(wallet->set_address_book_calls, writes);
    QCOMPARE(wallet->get_address_label, std::string{"Landlord"});
}

void WalletQmlModelTests::editedPrefilledNoteStillUpdatesLabel()
{
    QSettings{}.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_address_label = "Rent";
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(CompleteReceive(*model, model->setCurrentPaymentRequestAddress(VALID_MAINNET_ADDRESS)));
    model->currentPaymentRequest()->setNoteSelf("Office");

    wallet->get_address_label = "Landlord";
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QCOMPARE(model->currentPaymentRequest()->noteSelf(), QStringLiteral("Office"));
    QVERIFY(CompleteReceive(*model, model->commitReceivingPaymentRequest()));
    QCOMPARE(wallet->get_address_label, std::string{"Office"});
}

void WalletQmlModelTests::prefilledNoteKeepsLabelChangedBeforeSnapshot()
{
    QSettings{}.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_address_label = "Rent";
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(CompleteReceive(*model, model->setCurrentPaymentRequestAddress(VALID_MAINNET_ADDRESS)));
    QCOMPARE(model->currentPaymentRequest()->noteSelf(), QStringLiteral("Rent"));

    // The label changes in the wallet, but its notification has not been applied yet.
    wallet->get_address_label = "Landlord";
    const auto writes = wallet->set_address_book_calls;
    QVERIFY(CompleteReceive(*model, model->commitReceivingPaymentRequest()));
    QCOMPARE(wallet->set_address_book_calls, writes);
    QCOMPARE(wallet->get_address_label, std::string{"Landlord"});
    QCOMPARE(model->currentPaymentRequest()->noteSelf(), QStringLiteral("Landlord"));
}

void WalletQmlModelTests::prefilledNoteWaitsForPendingSave()
{
    struct HeldRefreshWallet : FakePasswordWallet {
        std::function<void()> before_addresses;
        std::vector<interfaces::WalletAddress> getAddresses() override
        {
            if (auto hook = std::exchange(before_addresses, {})) hook();
            return FakePasswordWallet::getAddresses();
        }
    };
    QSettings{}.remove("receiveAddressTypes/fake-wallet");
    auto [wallet, model] = MakePasswordWalletModel<HeldRefreshWallet>();
    wallet->get_address_label = "Rent";
    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(CompleteReceive(*model, model->setCurrentPaymentRequestAddress(VALID_MAINNET_ADDRESS)));

    // Hold the refresh for the label change on the worker until the save is queued behind it.
    QSemaphore reading;
    QSemaphore release;
    const auto release_worker = qScopeGuard([&] { if (release.available() == 0) release.release(); });
    wallet->before_addresses = [&] {
        reading.release();
        release.acquire();
    };
    wallet->get_address_label = "Landlord";
    model->requestWalletStateRefresh();
    QTRY_COMPARE(reading.available(), 1);
    const bool accepted = model->commitReceivingPaymentRequest();
    release.release();
    QVERIFY(CompleteReceive(*model, accepted));
    QCOMPARE(model->receiveOperationError(), QString{});
    QCOMPARE(model->currentPaymentRequest()->noteSelf(), QStringLiteral("Landlord"));
}

void WalletQmlModelTests::requestTooLongForQrIsNotEncodable()
{
    PaymentRequest request;
    request.setDestination(DecodeDestination(VALID_MAINNET_ADDRESS.toStdString()));
    QVERIFY(request.qrEncodable());
    QString message;
    for (int i = 0; i < 250; ++i) message += QStringLiteral("invoice line 77; ");
    request.setMessage(message);
    QVERIFY(!request.qrEncodable());
    QVERIFY(request.qrPayload().size() > message.size());
    request.setMessage(QStringLiteral("September rent"));
    QVERIFY(request.qrEncodable());
}

void WalletQmlModelTests::commitPaymentRequestUsesSelectedAddressType()
{
    auto [wallet, model] = MakePasswordWalletModel();

    model->currentPaymentRequest()->setLabel(QStringLiteral("Public name"));
    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("typed receive"));
    model->currentPaymentRequest()->setAddressType(QStringLiteral("bech32m"));

    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QCOMPARE(wallet->get_new_destination_calls, 1);
    QCOMPARE(wallet->new_destination_types.size(), size_t{1});
    QCOMPARE(wallet->new_destination_types.front(), OutputType::BECH32M);
    QCOMPARE(wallet->new_destination_labels.size(), size_t{1});
    QCOMPARE(wallet->new_destination_labels.front(), std::string{"typed receive"});
}

void WalletQmlModelTests::updateChangesUnpaidPaymentRequestAmount()
{
    auto [wallet, model] = MakePasswordWalletModel();

    model->currentPaymentRequest()->setLabel(QStringLiteral("first"));
    model->currentPaymentRequest()->amount()->setSatoshi(1000);
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString request_id{model->currentPaymentRequest()->id()};
    QVERIFY(!request_id.isEmpty());

    // Unpaid public fields can change without generating another address.
    model->currentPaymentRequest()->amount()->setSatoshi(999999);
    model->currentPaymentRequest()->setLabel(QStringLiteral("second"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));

    const auto entry = model->receiveRequests()->entryById(request_id);
    QVERIFY(entry.has_value());
    QCOMPARE(entry->recipient.amount, CAmount{999999});
    QCOMPARE(QString::fromStdString(entry->recipient.label), QStringLiteral("second"));
    QCOMPARE(model->currentPaymentRequest()->amount()->satoshi(), qint64{999999});
    QVERIFY(CompleteReceive(*model, model->updatePaymentRequest(request_id, 0, "", "", "")));
    QCOMPARE(model->receiveRequests()->entryById(request_id)->recipient.amount, CAmount{0});
    QCOMPARE(model->receiveRequests()->entryById(request_id)->recipient.label, std::string{});
    QVERIFY(CompleteReceive(*model, model->updatePaymentRequest(request_id, 0, "  ", "\t", "\n")));
    QVERIFY(CompleteReceive(*model, model->updatePaymentRequest(request_id, 0, "", "", "Private reminder")));
    QCOMPARE(model->receiveRequests()->entryById(request_id)->recipient.noteSelf, std::string("Private reminder"));
}

void WalletQmlModelTests::emptyPaymentRequestCanRemoveSavedPrivateNote_data()
{
    QTest::addColumn<bool>("paid");
    QTest::newRow("unpaid") << false;
    QTest::newRow("paid") << true;
}

void WalletQmlModelTests::emptyPaymentRequestCanRemoveSavedPrivateNote()
{
    QFETCH(bool, paid);
    auto [wallet, model] = MakePasswordWalletModel();
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const auto* request = model->currentPaymentRequest();
    const QString id = request->id();
    const QString address = request->address();
    const auto created = request->created();
    QVERIFY(model->loadPaymentRequestDetail(id));

    if (paid) {
        CMutableTransaction incoming;
        incoming.vout.emplace_back(1, GetScriptForDestination(request->destination()));
        const auto payment = MakeIncomingPayment(incoming, {true});
        wallet->setWalletTxsFn([payment] { return std::set<interfaces::WalletTx>{payment}; });
        wallet->setTransactionDetails(payment);
        wallet->transaction_changed_fn(payment.tx->GetHash(), CT_UPDATED);
        QTRY_VERIFY(model->detailPaymentRequest()->paymentReceived());
    }
    QVERIFY(CompleteReceive(*model, model->updatePaymentRequest(id, 0, "", "", "Private note")));
    QCOMPARE(model->detailPaymentRequest()->noteSelf(), QStringLiteral("Private note"));
    QVERIFY(CompleteReceive(*model, model->updatePaymentRequest(id, 0, "", "", "")));
    QCOMPARE(model->detailPaymentRequest()->noteSelf(), QString{});
    QCOMPARE(model->detailPaymentRequest()->address(), address);
    QCOMPARE(model->detailPaymentRequest()->created(), created);
    QCOMPARE(model->detailPaymentRequest()->paymentReceived(), paid);
    const auto entry = model->receiveRequests()->entryById(id);
    QVERIFY(entry.has_value());
    QCOMPARE(entry->recipient.amount, CAmount{0});
    QCOMPARE(entry->recipient.label, std::string{});
    QCOMPARE(entry->recipient.message, std::string{});
    QCOMPARE(entry->recipient.noteSelf, std::string{});
    const auto persisted = ReceiveRequestHistoryModel::DeserializeEntries({ReceiveRequestHistoryModel::SerializeEntry(*entry)});
    QCOMPARE(persisted.front().recipient.noteSelf, std::string{});
    QCOMPARE(persisted.front().payment_received, paid);
    QVERIFY(model->loadPaymentRequestDetail(id));
    QCOMPARE(model->detailPaymentRequest()->noteSelf(), QString{});
    QCOMPARE(model->detailPaymentRequest()->qrPayload(), paid ? QString{} : "bitcoin:" + address);
    QCOMPARE(wallet->get_new_destination_calls, 1);
}

void WalletQmlModelTests::paymentDuringSaveStaysReceived()
{
    struct PaymentDuringSaveWallet : FakePasswordWallet {
        std::function<void()> after_save;
        bool setAddressReceiveRequest(const CTxDestination& destination, const std::string& id, const std::string& blob) override
        {
            const bool result = FakePasswordWallet::setAddressReceiveRequest(destination, id, blob);
            if (auto hook = std::exchange(after_save, {})) hook();
            return result;
        }
    };
    auto [wallet, model] = MakePasswordWalletModel<PaymentDuringSaveWallet>();
    auto* request = model->currentPaymentRequest();
    request->setLabel("Rent");
    request->amount()->setSatoshi(10000);
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString id = request->id();
    QVERIFY(model->loadPaymentRequestDetail(id));
    QVERIFY(!model->detailPaymentRequest()->paymentReceived());

    CMutableTransaction incoming;
    incoming.vout.emplace_back(1, GetScriptForDestination(model->detailPaymentRequest()->destination()));
    const auto payment = MakeIncomingPayment(incoming, {true});
    // The payment lands after the edit is written and before the final read.
    wallet->after_save = [raw = wallet, payment] {
        raw->setTransactionDetails(payment);
        raw->setWalletTxsFn([payment] { return std::set<interfaces::WalletTx>{payment}; });
    };
    QVERIFY(CompleteReceive(*model, model->updatePaymentRequest(id, 20000, "Rent", "", "")));
    QVERIFY(!wallet->after_save);
    QVERIFY(model->receiveRequests()->entryById(id)->payment_received);
    QVERIFY(model->detailPaymentRequest()->paymentReceived());
    QVERIFY(model->detailPaymentRequest()->qrPayload().isEmpty());
}

void WalletQmlModelTests::unsavedPaymentStatusIsAWarning()
{
    auto [wallet, model] = MakePasswordWalletModel();
    auto* request = model->currentPaymentRequest();
    request->setLabel("Rent");
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QVERIFY(model->walletStateWarning().isEmpty());

    wallet->set_address_receive_request_result = false;
    CMutableTransaction incoming;
    incoming.vout.emplace_back(1, GetScriptForDestination(request->destination()));
    const auto payment = MakeIncomingPayment(incoming, {true});
    wallet->setWalletTxsFn([payment] { return std::set<interfaces::WalletTx>{payment}; });
    wallet->setTransactionDetails(payment);
    wallet->transaction_changed_fn(payment.tx->GetHash(), CT_UPDATED);
    QTRY_VERIFY(!model->walletStateWarning().isEmpty());
    QVERIFY(model->walletStateReady());
    QVERIFY(model->walletStateError().isEmpty());
}

void WalletQmlModelTests::paymentArrivalLocksRequestAndPreservesNote()
{
    auto [wallet, model] = MakePasswordWalletModel();
    auto* request = model->currentPaymentRequest();
    request->setLabel("Original");
    request->setMessage("Public message");
    request->amount()->setSatoshi(10000);
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString id = request->id();
    const QString address = request->address();
    QVERIFY(model->loadPaymentRequestDetail(id));
    QVERIFY(!model->detailPaymentRequest()->paymentReceived());

    // A queued payment notification blocks an edit until its lock is applied.
    CMutableTransaction incoming;
    incoming.vout.emplace_back(1, GetScriptForDestination(request->destination()));
    const auto payment = MakeIncomingPayment(incoming, {true});
    wallet->setWalletTxsFn([payment] { return std::set<interfaces::WalletTx>{payment}; });
    wallet->setTransactionDetails(payment);
    QVERIFY(wallet->transaction_changed_fn);
    wallet->transaction_changed_fn(payment.tx->GetHash(), CT_UPDATED);
    QVERIFY(!CompleteReceive(*model, model->updatePaymentRequest(id, 20000, "Changed", "Changed", "")));
    QTRY_VERIFY(model->detailPaymentRequest()->paymentReceived());
    QCOMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{1});
    QVERIFY(model->detailPaymentRequest()->qrPayload().isEmpty());
    QVERIFY(model->transactionActivityModel()->paymentRequestUri(id).isEmpty());
    auto entry = model->receiveRequests()->entryById(id);
    QVERIFY(entry->payment_received);
    QCOMPARE(entry->recipient.amount, CAmount{10000});
    QCOMPARE(entry->recipient.label, std::string{"Original"});
    QCOMPARE(entry->recipient.message, std::string{"Public message"});
    QVERIFY(CompleteReceive(*model, model->updatePaymentRequest(id, 10000, "Original", "Public message", "Private receipt")));
    QCOMPARE(model->detailPaymentRequest()->noteSelf(), QStringLiteral("Private receipt"));
    QCOMPARE(model->detailPaymentRequest()->address(), address);
    wallet->get_address_result = true;
    QVERIFY(CompleteReceive(*model, model->setAddressLabel(address, "Updated private receipt")));
    QCOMPARE(model->detailPaymentRequest()->noteSelf(), QStringLiteral("Updated private receipt"));
    QCOMPARE(model->detailPaymentRequest()->label(), QStringLiteral("Original"));
    QCOMPARE(model->detailPaymentRequest()->message(), QStringLiteral("Public message"));
    QVERIFY(model->detailPaymentRequest()->qrPayload().isEmpty());

    // Losing a transaction/reorg must never restore sharing after observation.
    wallet->setWalletTxsFn([] { return std::set<interfaces::WalletTx>{}; });
    QVERIFY(model->loadPaymentRequestDetail(id));
    QVERIFY(model->detailPaymentRequest()->paymentReceived());
    QVERIFY(model->detailPaymentRequest()->qrPayload().isEmpty());
    QVERIFY(!CompleteReceive(*model, model->updatePaymentRequest(id, 10000, "Changed", "Public message", "")));
    const auto blobs = std::vector<std::string>{ReceiveRequestHistoryModel::SerializeEntry(*model->receiveRequests()->entryById(id))};
    QVERIFY(ReceiveRequestHistoryModel::DeserializeEntries(blobs).front().payment_received);
}

void WalletQmlModelTests::paymentRequestTracksActualReceivedAmount()
{
    auto [wallet, model] = MakePasswordWalletModel();
    auto* request = model->currentPaymentRequest();
    request->amount()->setSatoshi(10000);
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString id = request->id();
    const auto script = GetScriptForDestination(request->destination());

    CMutableTransaction first;
    first.vout.emplace_back(100, script);
    first.vout.emplace_back(41, script);
    first.vout.emplace_back(5000, CScript{} << OP_RETURN);
    auto first_payment = MakeIncomingPayment(first, {true, true, false});
    CMutableTransaction second;
    second.vout.emplace_back(200, script);
    const auto second_payment = MakeIncomingPayment(second, {true});
    wallet->setWalletTxsFn([first_payment, second_payment] {
        return std::set<interfaces::WalletTx>{first_payment, second_payment};
    });

    model->reloadReceiveRequests();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(model->loadPaymentRequestDetail(id));
    QCOMPARE(model->detailPaymentRequest()->amount()->satoshi(), qint64{10000});
    QCOMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{341});
    QCOMPARE(request->receivedAmountSatoshi(), qint64{341});
    // Rebuilding the transaction snapshot must not count a payment twice.
    QVERIFY(model->loadPaymentRequestDetail(id));
    QCOMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{341});

    // The receiving wallet has no replacement metadata on the original.
    wallet->setTransactionInMempool(first_payment.tx->GetHash(), false);
    model->reloadReceiveRequests();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(model->loadPaymentRequestDetail(id));
    QCOMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{200});

    // A sender-side replacement marker also excludes an unconfirmed original.
    wallet->setTransactionInMempool(first_payment.tx->GetHash(), true);
    first_payment.replaced_by_txid.emplace(second_payment.tx->GetHash());
    wallet->setWalletTxsFn([first_payment, second_payment] {
        return std::set<interfaces::WalletTx>{first_payment, second_payment};
    });
    model->reloadReceiveRequests();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(model->loadPaymentRequestDetail(id));
    QCOMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{200});
    QCOMPARE(request->receivedAmountSatoshi(), qint64{200});
    QVERIFY(model->detailPaymentRequest()->paymentReceived());
    QVERIFY(model->detailPaymentRequest()->qrPayload().isEmpty());
    wallet->setTransactionDepth(first_payment.tx->GetHash(), 1);
    model->reloadReceiveRequests();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(model->loadPaymentRequestDetail(id));
    QCOMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{341});

    wallet->setTransactionAbandoned(second_payment.tx->GetHash(), true);
    model->reloadReceiveRequests();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(model->loadPaymentRequestDetail(id));
    QCOMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{141});
    wallet->setTransactionDepth(first_payment.tx->GetHash(), -1);
    model->reloadReceiveRequests();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(model->loadPaymentRequestDetail(id));
    QCOMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{0});
    QVERIFY(model->detailPaymentRequest()->paymentReceived());
    QVERIFY(model->detailPaymentRequest()->qrPayload().isEmpty());

    model->detailPaymentRequest()->clear();
    QCOMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{0});
}

void WalletQmlModelTests::replacementNotificationRechecksReceiverOriginal()
{
    auto [wallet, model] = MakePasswordWalletModel();
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString id = model->currentPaymentRequest()->id();
    const auto script = GetScriptForDestination(model->currentPaymentRequest()->destination());
    CMutableTransaction original_raw;
    original_raw.vout.emplace_back(100, script);
    const auto original = MakeIncomingPayment(original_raw, {true});
    wallet->setTransactionDetails(original);
    wallet->transaction_changed_fn(original.tx->GetHash(), CT_NEW);
    QVERIFY(model->loadPaymentRequestDetail(id));
    QTRY_COMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{100});

    // The sender bumps the fee. The receiver sees the replacement but gets no
    // changed notification or replaced_by_txid marker for the original.
    wallet->setTransactionInMempool(original.tx->GetHash(), false);
    CMutableTransaction replacement_raw;
    replacement_raw.nLockTime = 1;
    replacement_raw.vout.emplace_back(100, script);
    const auto replacement = MakeIncomingPayment(replacement_raw, {true});
    wallet->setTransactionDetails(replacement);
    QSignalSpy changed{model.get(), &WalletQmlModel::transactionChanged};
    wallet->transaction_changed_fn(replacement.tx->GetHash(), CT_NEW);
    QTRY_COMPARE(changed.size(), 1);
    QCOMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{100});
    QVERIFY(model->detailPaymentRequest()->paymentReceived());
}

void WalletQmlModelTests::unchangedUnconfirmedPaymentDoesNotRebuildWallet()
{
    auto [wallet, model] = MakePasswordWalletModel();
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    CMutableTransaction incoming;
    incoming.vout.emplace_back(100, GetScriptForDestination(model->currentPaymentRequest()->destination()));
    const auto payment = MakeIncomingPayment(incoming, {true});
    wallet->setTransactionDetails(payment);
    std::atomic_int full_scans{0};
    wallet->setWalletTxsFn([&] {
        ++full_scans;
        return std::set<interfaces::WalletTx>{payment};
    });
    const auto drain = qScopeGuard([&] {
        model->beginShutdown();
        if (!QTest::qWaitFor([&] { return model->backendExecutor()->isDrained(); })) qFatal("Wallet queue did not drain");
    });
    wallet->transaction_changed_fn(payment.tx->GetHash(), CT_NEW);
    QTRY_COMPARE(model->currentPaymentRequest()->receivedAmountSatoshi(), qint64{100});
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    const int scans = full_scans.load();
    QSignalSpy changed{model.get(), &WalletQmlModel::walletStateChanged};
    QTest::qWait(2200);
    QCOMPARE(full_scans.load(), scans);
    QCOMPARE(changed.count(), 0);

    // A status transition without a notification still reconciles the wallet.
    wallet->setTransactionInMempool(payment.tx->GetHash(), false);
    QTRY_COMPARE(model->currentPaymentRequest()->receivedAmountSatoshi(), qint64{0});
    QVERIFY(full_scans.load() > scans);
    QVERIFY(model->currentPaymentRequest()->paymentReceived());
}

void WalletQmlModelTests::cancelledPaymentWithoutNotificationClearsReceivedAmount()
{
    auto [wallet, model] = MakePasswordWalletModel();
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString id = model->currentPaymentRequest()->id();
    CMutableTransaction incoming;
    incoming.vout.emplace_back(100, GetScriptForDestination(model->currentPaymentRequest()->destination()));
    const auto payment = MakeIncomingPayment(incoming, {true});
    wallet->setTransactionDetails(payment);
    QVERIFY(model->loadPaymentRequestDetail(id));
    wallet->transaction_changed_fn(payment.tx->GetHash(), CT_NEW);
    QTRY_COMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{100});

    // A conflicting replacement pays elsewhere. The receiver gets no
    // notification for its original transaction leaving the mempool.
    wallet->setTransactionInMempool(payment.tx->GetHash(), false);
    QTRY_COMPARE(model->detailPaymentRequest()->receivedAmountSatoshi(), qint64{0});
    QVERIFY(model->detailPaymentRequest()->paymentReceived());
    QVERIFY(model->detailPaymentRequest()->qrPayload().isEmpty());
}

void WalletQmlModelTests::reconciliationBatchesActivityRebuilds()
{
    constexpr int REQUEST_COUNT{500};
    auto [wallet, model] = MakePasswordWalletModel();
    auto* activity = model->transactionActivityModel();
    QTRY_VERIFY(!activity->loading());
    for (int i = 1; i <= REQUEST_COUNT; ++i) {
        QmlRecentRequestEntry entry;
        entry.id = i;
        entry.date = QDateTime::currentDateTime();
        entry.recipient.address = VALID_MAINNET_ADDRESS.toStdString();
        wallet->saved_receive_requests[std::to_string(i)] = ReceiveRequestHistoryModel::SerializeEntry(entry);
    }
    CMutableTransaction incoming;
    incoming.vout.emplace_back(100, GetScriptForDestination(DecodeDestination(VALID_MAINNET_ADDRESS.toStdString())));
    const auto payment = MakeIncomingPayment(incoming, {true});
    QSemaphore scan_gate;
    std::atomic<bool> scan_started{false};
    const auto drain_before_fixture_destruction = qScopeGuard([&] {
        scan_gate.release();
        model.reset();
    });
    wallet->setWalletTxsFn([&] {
        scan_started = true;
        scan_gate.tryAcquire(1, 10'000);
        return std::set<interfaces::WalletTx>{payment};
    });
    model->reloadReceiveRequests();
    QTRY_VERIFY(scan_started.load());
    QCOMPARE(activity->requestCount(), 0);
    QSignalSpy rebuilt{activity, &TransactionActivityModel::transactionDetailsChanged};
    scan_gate.release();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QTRY_VERIFY(model->receiveRequests()->entryById(QStringLiteral("1"))->payment_received);
    QTRY_COMPARE(rebuilt.size(), 1);
    QCOMPARE(activity->requestCount(), REQUEST_COUNT);
    QVERIFY(activity->index(0).data(TransactionActivityModel::PaymentRequestsRole)
        .toList().first().toMap().value("paymentReceived").toBool());
    QVERIFY(activity->paymentRequestUri(QStringLiteral("1")).isEmpty());
}

void WalletQmlModelTests::openingRequestRemainsResponsiveDuringLargeHistoryScan()
{
    constexpr int HISTORY_SIZE{10'000};
    auto wallet = std::make_unique<FakePasswordWallet>();
    const auto destination = DecodeDestination(VALID_MAINNET_ADDRESS.toStdString());
    const auto script = GetScriptForDestination(destination);
    std::set<interfaces::WalletTx> history;
    for (int i = 0; i < HISTORY_SIZE; ++i) {
        QmlRecentRequestEntry entry;
        entry.id = i + 1;
        entry.date = QDateTime::currentDateTime();
        entry.recipient.address = VALID_MAINNET_ADDRESS.toStdString();
        entry.payment_received = true;
        wallet->saved_receive_requests[std::to_string(entry.id)] = ReceiveRequestHistoryModel::SerializeEntry(entry);

        CMutableTransaction raw;
        raw.nLockTime = i;
        raw.vout.emplace_back(1, script);
        const auto tx = MakeIncomingPayment(raw, {true});
        history.insert(tx);
    }
    QSemaphore scan_gate;
    std::atomic<bool> scan_started{false};
    std::atomic<int> history_reads{0};
    auto* wallet_view = wallet.get();
    wallet->setWalletTxsFn([&] { return history; });
    WalletQmlModel model{std::move(wallet)};
    const auto drain_before_fixture_destruction = qScopeGuard([&] {
        scan_gate.release();
        model.beginShutdown();
        QVERIFY(QTest::qWaitFor([&] { return model.backendExecutor()->isDrained(); }, 10000));
    });
    QTRY_VERIFY_WITH_TIMEOUT(model.walletStateReady(), 20'000);
    wallet_view->setWalletTxsFn([&] {
        scan_started = true;
        scan_gate.tryAcquire(1, 10'000);
        return history;
    });
    model.requestWalletStateRefresh();
    QTRY_VERIFY(scan_started.load());
    QVERIFY(model.receiveRequestReconciliationPending());
    QElapsedTimer timer;
    timer.start();
    QVERIFY(model.loadPaymentRequestDetail(QStringLiteral("1")));
    QVERIFY2(timer.elapsed() < 250, "Opening a saved request blocked on the wallet history scan");
    scan_gate.release();
    QTRY_VERIFY_WITH_TIMEOUT(!model.receiveRequestReconciliationPending(), 20'000);
    QCOMPARE(model.detailPaymentRequest()->receivedAmountSatoshi(), qint64{HISTORY_SIZE});

    wallet_view->setWalletTxsFn([&] {
        ++history_reads;
        return history;
    });
    timer.restart();
    QVERIFY(model.updatePaymentRequest(QStringLiteral("1"), 0, {}, {}, QStringLiteral("Private note")));
    QVERIFY2(timer.elapsed() < 250, "Editing a saved request blocked on wallet history");
    QVERIFY(CompleteReceive(model, true));
    QVERIFY(history_reads.load() > 0);
}

void WalletQmlModelTests::requestDetailEditsPreserveReceiveDraft()
{
    auto [wallet, model] = MakePasswordWalletModel();
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString id = model->currentPaymentRequest()->id();
    const QString address = model->currentPaymentRequest()->address();
    const auto created = model->currentPaymentRequest()->created();
    model->currentPaymentRequest()->clear();
    model->currentPaymentRequest()->setLabel("Unrelated draft");
    QVERIFY(model->loadPaymentRequestDetail(id));
    QVERIFY(CompleteReceive(*model, model->updatePaymentRequest(id, 49000, "Coffee & cake", "Thank you", "Private")));
    QCOMPARE(model->currentPaymentRequest()->label(), QStringLiteral("Unrelated draft"));
    QVERIFY(model->currentPaymentRequest()->address().isEmpty());
    QCOMPARE(model->detailPaymentRequest()->address(), address);
    QCOMPARE(model->detailPaymentRequest()->created(), created);
    QVERIFY(model->detailPaymentRequest()->qrPayload().contains("amount=0.00049000"));
    QVERIFY(model->detailPaymentRequest()->qrPayload().contains("label=Coffee%20%26%20cake"));
    QVERIFY(!model->detailPaymentRequest()->qrPayload().contains("Private"));
    QVERIFY(CompleteReceive(*model, model->updatePaymentRequest(id, 0, "", "", "")));
    QCOMPARE(model->detailPaymentRequest()->noteSelf(), QString{});
    QCOMPARE(model->currentPaymentRequest()->label(), QStringLiteral("Unrelated draft"));
    QVERIFY(CompleteReceive(*model, model->updatePaymentRequest(id, 0, "", "", "Private")));
    QCOMPARE(model->detailPaymentRequest()->qrPayload(), "bitcoin:" + address);
    QVERIFY(!CompleteReceive(*model, model->updatePaymentRequest(id, -1, "", "", "")));
    QVERIFY(!CompleteReceive(*model, model->updatePaymentRequest(id, MAX_MONEY + 1, "", "", "")));
    QCOMPARE(wallet->get_new_destination_calls, 1);
}

void WalletQmlModelTests::setCurrentPaymentRequestAddressEditsExistingRequest()
{
    auto [wallet, model] = MakePasswordWalletModel();

    model->currentPaymentRequest()->setLabel(QStringLiteral("original"));
    model->currentPaymentRequest()->amount()->setSatoshi(1000);
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString request_id{model->currentPaymentRequest()->id()};
    const QString address{model->currentPaymentRequest()->address()};
    QVERIFY(!request_id.isEmpty());
    QVERIFY(!address.isEmpty());
    QCOMPARE(model->receiveRequests()->rowCount(), 1);

    // Selecting the same address again must load the saved request for
    // editing instead of starting a fresh draft.
    QVERIFY(CompleteReceive(*model, model->setCurrentPaymentRequestAddress(address)));
    QCOMPARE(model->currentPaymentRequest()->id(), request_id);
    QCOMPARE(model->currentPaymentRequest()->label(), QStringLiteral("original"));
    QCOMPARE(model->currentPaymentRequest()->amount()->satoshi(), qint64{1000});
    QVERIFY(model->currentPaymentRequest()->isEditing());

    // Committing from that state updates in place rather than duplicating.
    model->currentPaymentRequest()->setLabel(QStringLiteral("renamed"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QCOMPARE(model->receiveRequests()->rowCount(), 1);
    const auto entry = model->receiveRequests()->entryById(request_id);
    QVERIFY(entry.has_value());
    QCOMPARE(QString::fromStdString(entry->recipient.label), QStringLiteral("renamed"));
}

void WalletQmlModelTests::setCurrentPaymentRequestAddressUsesAddressListLabel()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->wallet_addresses.emplace_back(
        DecodeDestination(VALID_MAINNET_ADDRESS.toStdString()),
        true,
        wallet::AddressPurpose::RECEIVE,
        "invoice 1024");
    wallet->get_address_result = true;

    model->requestWalletStateRefresh();
    QTRY_VERIFY(!model->receiveRequestReconciliationPending());
    QVERIFY(CompleteReceive(*model, model->setCurrentPaymentRequestAddress(VALID_MAINNET_ADDRESS)));
    QCOMPARE(model->currentPaymentRequest()->address(), VALID_MAINNET_ADDRESS);
    QCOMPARE(model->currentPaymentRequest()->noteSelf(), QStringLiteral("invoice 1024"));
    QVERIFY(model->currentPaymentRequest()->label().isEmpty());
}

void WalletQmlModelTests::usePaymentRequestAsTemplatePreservesAddressType()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_new_destination_fn = [wallet](OutputType type, const std::string& label) -> util::Result<CTxDestination> {
        ++wallet->get_new_destination_calls;
        wallet->new_destination_types.push_back(type);
        wallet->new_destination_labels.push_back(label);
        return DecodeDestination(VALID_MAINNET_P2SH_ADDRESS.toStdString());
    };

    model->currentPaymentRequest()->setLabel(QStringLiteral("typed template"));
    model->currentPaymentRequest()->setAddressType(QStringLiteral("p2sh-segwit"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));

    QVERIFY(CompleteReceive(*model, model->ensureReceivingAddress()));
    const int generated = wallet->get_new_destination_calls;
    model->usePaymentRequestAsTemplate(QStringLiteral("1"));

    QVERIFY(model->receivingAddress()->address().isEmpty());
    QVERIFY(model->currentPaymentRequest()->id().isEmpty());
    QCOMPARE(wallet->get_new_destination_calls, generated);
    QCOMPARE(model->receiveRequests()->count(), 1);
    QVERIFY(model->currentPaymentRequest()->address().isEmpty());
    QCOMPARE(model->currentPaymentRequest()->addressType(), QStringLiteral("p2sh-segwit"));
    QCOMPARE(model->currentPaymentRequest()->label(), QStringLiteral("typed template"));
}

void WalletQmlModelTests::commitPaymentRequestOnLockedWalletSignalsNeedsUnlock()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_new_destination_fn = [wallet](OutputType, const std::string& label) -> util::Result<CTxDestination> {
        ++wallet->get_new_destination_calls;
        wallet->new_destination_labels.push_back(label);
        if (wallet->locked) {
            return util::Error{Untranslated("keypool empty")};
        }
        return DecodeDestination(VALID_MAINNET_ADDRESS.toStdString());
    };

    QVERIFY(!CompleteReceive(*model, model->commitPaymentRequest()));
    QVERIFY(model->currentPaymentRequest()->needsUnlock());
    QVERIFY(!model->currentPaymentRequest()->unlockError().isEmpty());
    QCOMPARE(wallet->get_new_destination_calls, 1);
    QCOMPARE(wallet->unlock_calls, 0);
    QVERIFY(wallet->locked);
}

void WalletQmlModelTests::commitPaymentRequestWithPassphraseUnlocksRetriesAndRelocks()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_new_destination_fn = [wallet](OutputType, const std::string& label) -> util::Result<CTxDestination> {
        ++wallet->get_new_destination_calls;
        wallet->new_destination_labels.push_back(label);
        if (wallet->locked) {
            return util::Error{Untranslated("keypool empty")};
        }
        return DecodeDestination(VALID_MAINNET_ADDRESS.toStdString());
    };

    QVERIFY(!CompleteReceive(*model, model->commitPaymentRequest()));
    QVERIFY(model->currentPaymentRequest()->needsUnlock());

    const QString passphrase{QString::fromUtf8("secret")};
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequestWithPassphrase(passphrase)));
    QCOMPARE(wallet->unlock_calls, 1);
    QCOMPARE(wallet->unlock_passphrases.size(), size_t{1});
    QCOMPARE(wallet->unlock_passphrases.back(), std::string{"secret"});
    QCOMPARE(wallet->lock_calls, 1);
    QVERIFY(wallet->locked);
    QCOMPARE(wallet->get_new_destination_calls, 2);
    QVERIFY(!model->currentPaymentRequest()->needsUnlock());
    QVERIFY(model->currentPaymentRequest()->unlockError().isEmpty());
    QVERIFY(!model->currentPaymentRequest()->address().isEmpty());
}

void WalletQmlModelTests::commitPaymentRequestWithPassphraseWrongPasswordSurfacesError()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_new_destination_fn = [wallet](OutputType, const std::string& label) -> util::Result<CTxDestination> {
        ++wallet->get_new_destination_calls;
        wallet->new_destination_labels.push_back(label);
        if (wallet->locked) {
            return util::Error{Untranslated("keypool empty")};
        }
        return DecodeDestination(VALID_MAINNET_ADDRESS.toStdString());
    };
    wallet->unlock_fn = [wallet](const SecureString& passphrase) {
        ++wallet->unlock_calls;
        wallet->unlock_passphrases.emplace_back(passphrase.begin(), passphrase.end());
        return util::Unexpected{wallet::WalletError{wallet::WalletErrorCode::PassphraseIncorrect, Untranslated("")}};
    };

    QVERIFY(!CompleteReceive(*model, model->commitPaymentRequest()));
    QVERIFY(!CompleteReceive(*model, model->commitPaymentRequestWithPassphrase(QStringLiteral("wrong"))));
    QCOMPARE(wallet->unlock_calls, 1);
    QCOMPARE(wallet->lock_calls, 0);
    QCOMPARE(wallet->get_new_destination_calls, 1);
    QCOMPARE(model->currentPaymentRequest()->unlockError(),
             QStringLiteral("The wallet password you entered was incorrect."));
    QVERIFY(model->currentPaymentRequest()->address().isEmpty());
}

void WalletQmlModelTests::removeReceiveRequestRemovesPendingActivityRow()
{
    auto [wallet, model] = MakePasswordWalletModel();
    model->currentPaymentRequest()->setLabel(QStringLiteral("request label"));

    QTRY_COMPARE(model->transactionActivityModel()->rowCount(), 0);
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QCOMPARE(wallet->set_address_receive_request_calls, 1);
    QCOMPARE(wallet->receive_request_ids.back(), std::string{"1"});
    QTRY_COMPARE(model->transactionActivityModel()->rowCount(), 1);

    QVERIFY(CompleteReceive(*model, model->removeReceiveRequest(QStringLiteral("1"))));
    QCOMPARE(wallet->set_address_receive_request_calls, 2);
    QCOMPARE(wallet->receive_request_ids.back(), std::string{"1"});
    QTRY_COMPARE(model->transactionActivityModel()->rowCount(), 0);
}

void WalletQmlModelTests::editedReceiveRequestNameShownInActivityMetadata()
{
    auto [wallet, model] = MakePasswordWalletModel();

    // The address book reports a different label for the request address.
    // request metadata must show the request's own name. The activity row
    // label remains reserved for its private note.
    wallet->get_address_result = true;
    wallet->get_address_label = "address book label";

    model->currentPaymentRequest()->setLabel(QStringLiteral("Old label"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));

    TransactionActivityModel* activity = model->transactionActivityModel();
    QTRY_COMPARE(activity->rowCount(), 1);
    const QModelIndex row = activity->index(0);
    QVERIFY(activity->data(row, TransactionActivityModel::IsPendingRequestRole).toBool());
    QCOMPARE(activity->data(row, TransactionActivityModel::PaymentRequestsRole).toList().first().toMap().value("label").toString(), QStringLiteral("Old label"));

    // Editing the label commits an update for the same request id.
    model->currentPaymentRequest()->setLabel(QStringLiteral("New label"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));

    QCOMPARE(activity->rowCount(), 1);
    QCOMPARE(activity->data(activity->index(0), TransactionActivityModel::PaymentRequestsRole).toList().first().toMap().value("label").toString(),
             QStringLiteral("New label"));
}

void WalletQmlModelTests::editedRequestSyncsAddressBookLabel()
{
    auto [wallet, model] = MakePasswordWalletModel();
    // getAddress must succeed for the label sync to reach setAddressBook.
    wallet->get_address_result = true;

    // Creating the request labels its address.
    model->currentPaymentRequest()->setLabel(QStringLiteral("Public name"));
    model->currentPaymentRequest()->setMessage(QStringLiteral("Lunch split"));
    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("Old label"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QCOMPARE(wallet->last_set_address_book_label, std::string{"Old label"});
    const int public_edit_calls = wallet->set_address_book_calls;
    QVERIFY(CompleteReceive(*model, model->updatePaymentRequest(model->currentPaymentRequest()->id(), 0,
                                       "New public name", "Dinner split", "Old label")));
    QCOMPARE(wallet->set_address_book_calls, public_edit_calls);

    // Editing the label writes the new label back to the address book, so the
    // Addresses page reflects it instead of keeping the stale label.
    const int calls_before = wallet->set_address_book_calls;
    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("New label"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QVERIFY(wallet->set_address_book_calls > calls_before);
    QCOMPARE(wallet->last_set_address_book_label, std::string{"New label"});
    // Clearing the private note clears its matching address label, but leaves
    // the public fields intact and present in the payment URI.
    wallet->get_address_label = "New label";
    QVERIFY(CompleteReceive(*model, model->updatePaymentRequest(model->currentPaymentRequest()->id(), 0,
                                       "New public name", "Dinner split", "")));
    QVERIFY(wallet->last_set_address_book_label.empty());
    QCOMPARE(model->currentPaymentRequest()->label(), QStringLiteral("New public name"));
}

void WalletQmlModelTests::requestSaveLeavesUneditedAddressBookLabelAlone()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_address_result = true;
    // The address book already carries a label, e.g. set on the Addresses page.
    wallet->get_address_label = "Book label";

    // Saving a request whose note is empty must not clear the book label.
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QCOMPARE(wallet->set_address_book_calls, 0);

    // Saving with an unchanged note (e.g. an amount-only edit) must not
    // rewrite the book label either.
    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("Book label"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QCOMPARE(wallet->set_address_book_calls, 0);
}

void WalletQmlModelTests::amountOnlyRequestEditPreservesAddressBookLabel()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_address_result = true;

    // Creating the request labels its address.
    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("Request label"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QCOMPARE(wallet->last_set_address_book_label, std::string{"Request label"});

    // The address is then relabeled independently on the Addresses page.
    wallet->get_address_label = "Independent label";
    const int calls_before = wallet->set_address_book_calls;

    // Editing only the amount must not re-assert the request note over the
    // independent one; the save changed no label.
    model->currentPaymentRequest()->amount()->setSatoshi(12'345);
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QCOMPARE(wallet->set_address_book_calls, calls_before);

    // Editing the request note itself still writes it back.
    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("Renamed request"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QVERIFY(wallet->set_address_book_calls > calls_before);
    QCOMPARE(wallet->last_set_address_book_label, std::string{"Renamed request"});
}

void WalletQmlModelTests::editedAddressBookLabelSyncsRequestNote()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_address_result = true;

    // Create a request; its address carries the private note.
    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("Old label"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString address = model->currentPaymentRequest()->address();
    QVERIFY(!address.isEmpty());

    TransactionActivityModel* activity = model->transactionActivityModel();
    QTRY_COMPARE(activity->rowCount(), 1);
    QCOMPARE(activity->data(activity->index(0), TransactionActivityModel::PaymentRequestsRole).toList().first().toMap().value("noteSelf").toString(),
             QStringLiteral("Old label"));

    // Editing the label on the Addresses page must propagate to the matching
    // request, so the request record and its Activity row do not diverge from
    // the address book (the reverse of editedRequestSyncsAddressBookLabel).
    QVERIFY(CompleteReceive(*model, model->setAddressLabel(address, QStringLiteral("New label"))));

    QCOMPARE(activity->data(activity->index(0), TransactionActivityModel::PaymentRequestsRole).toList().first().toMap().value("noteSelf").toString(),
             QStringLiteral("New label"));
    const QVariantList matches = model->receiveRequests()->matchingEntriesForAddress(address);
    QCOMPARE(matches.size(), 1);
    QCOMPARE(matches.at(0).toMap().value(QStringLiteral("noteSelf")).toString(),
             QStringLiteral("New label"));
}

// Core supports multiple receive requests for one address, each with its own
// note. Saving one request writes its note to the address book but must not
// fan it out to the sibling requests; only an Addresses page edit
// (setAddressLabel) deliberately rewrites every request for the address.
void WalletQmlModelTests::requestSaveLeavesSiblingRequestNotesAlone()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_address_result = true;

    // Two requests on the same address (the fake wallet hands out one
    // destination), with their own labels.
    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("Request A"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString request_a_id = model->currentPaymentRequest()->id();
    const QString address = model->currentPaymentRequest()->address();

    model->currentPaymentRequest()->clear();
    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("Request B"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString request_b_id = model->currentPaymentRequest()->id();
    QVERIFY(request_a_id != request_b_id);
    QCOMPARE(model->currentPaymentRequest()->address(), address);

    // Editing request A's note updates the address book but leaves request
    // B's persisted note alone.
    QVERIFY(model->loadPaymentRequest(request_a_id));
    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("Edited A"));
    const int b_writes_before = static_cast<int>(
        std::count(wallet->receive_request_ids.begin(), wallet->receive_request_ids.end(),
                   request_b_id.toStdString()));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    QCOMPARE(wallet->last_set_address_book_label, std::string{"Edited A"});

    const int b_writes_after = static_cast<int>(
        std::count(wallet->receive_request_ids.begin(), wallet->receive_request_ids.end(),
                   request_b_id.toStdString()));
    QCOMPARE(b_writes_after, b_writes_before);
    const auto sibling = model->receiveRequests()->entryById(request_b_id);
    QVERIFY(sibling.has_value());
    QCOMPARE(QString::fromStdString(sibling->recipient.noteSelf), QStringLiteral("Request B"));
}

// A label sync write that fails to persist must not update the in-memory
// request models: they would show a label the wallet does not hold, and a
// reload would silently revert it.
void WalletQmlModelTests::labelSyncSkipsInMemoryUpdateWhenPersistFails()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_address_result = true;

    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("Old label"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString request_id = model->currentPaymentRequest()->id();
    const QString address = model->currentPaymentRequest()->address();

    wallet->set_address_receive_request_result = false;
    QVERIFY(CompleteReceive(*model, model->setAddressLabel(address, QStringLiteral("New label"))));

    const auto entry = model->receiveRequests()->entryById(request_id);
    QVERIFY(entry.has_value());
    QCOMPARE(QString::fromStdString(entry->recipient.noteSelf), QStringLiteral("Old label"));
    TransactionActivityModel* activity = model->transactionActivityModel();
    QTRY_COMPARE(activity->rowCount(), 1);
    QCOMPARE(activity->data(activity->index(0), TransactionActivityModel::PaymentRequestsRole).toList().first().toMap().value("noteSelf").toString(),
             QStringLiteral("Old label"));
}

void WalletQmlModelTests::editedAddressBookLabelUpdatesHeldRequestObjects()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->get_address_result = true;

    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("Old label"));
    QVERIFY(CompleteReceive(*model, model->commitPaymentRequest()));
    const QString address = model->currentPaymentRequest()->address();
    const QString request_id = model->currentPaymentRequest()->id();
    QVERIFY(!address.isEmpty());
    QVERIFY(model->loadPaymentRequestDetail(request_id));
    const QString public_uri = model->detailPaymentRequest()->qrPayload();

    // A held-open detail page or locked editor keeps reading these objects,
    // so an Addresses page label edit must refresh them too, not only the
    // stored request and its Activity row.
    QVERIFY(CompleteReceive(*model, model->setAddressLabel(address, QStringLiteral("New label"))));
    QCOMPARE(model->detailPaymentRequest()->noteSelf(), QStringLiteral("New label"));
    QCOMPARE(model->currentPaymentRequest()->noteSelf(), QStringLiteral("New label"));
    QCOMPARE(model->detailPaymentRequest()->qrPayload(), public_uri);
    QVERIFY(model->detailPaymentRequest()->label().isEmpty());

    // While the editor is mid-edit its unsaved draft must survive the sync;
    // the detail object still follows.
    model->currentPaymentRequest()->edit();
    model->currentPaymentRequest()->setNoteSelf(QStringLiteral("Unsaved draft"));
    QVERIFY(CompleteReceive(*model, model->setAddressLabel(address, QStringLiteral("Renamed again"))));
    QCOMPARE(model->currentPaymentRequest()->noteSelf(), QStringLiteral("Unsaved draft"));
    QCOMPARE(model->detailPaymentRequest()->noteSelf(), QStringLiteral("Renamed again"));
}

void WalletQmlModelTests::prepareTransactionOnLockedWalletRequiresPassword()
{
    auto [wallet, model] = MakePasswordWalletModel();
    SetPasswordRecipient(*model, 1'000);

    QVERIFY(!model->prepareTransaction());
    QVERIFY(model->isEncrypted());
    QVERIFY(model->isLocked());
    QVERIFY(model->transactionNeedsUnlock());
    QCOMPARE(model->transactionError(), QString("Enter your wallet password to prepare this transaction."));
    QVERIFY(wallet->create_transaction_sign_args.empty());
    QCOMPARE(wallet->unlock_calls, 0);
    QCOMPARE(wallet->lock_calls, 0);
}

void WalletQmlModelTests::prepareTransactionWithPrivateKeysDisabledDoesNotRequirePassword()
{
    auto [wallet, model] = MakePasswordWalletModel();
    SetPasswordRecipient(*model, 1'000);
    wallet->private_keys_disabled = true;

    QVERIFY(model->prepareTransaction());
    QVERIFY(model->isEncrypted());
    QVERIFY(model->isLocked());
    QVERIFY(!model->transactionNeedsUnlock());
    QVERIFY(wallet->create_transaction_sign_args == std::vector<bool>{false});
    QCOMPARE(wallet->unlock_calls, 0);
    QCOMPARE(wallet->lock_calls, 0);
}

void WalletQmlModelTests::sendRecipientRejectsDustAmount()
{
    auto [wallet, model] = MakePasswordWalletModel();
    auto* recipient = model->sendRecipientList()->currentRecipient();
    QVERIFY(recipient != nullptr);

    recipient->address()->setAddress(VALID_MAINNET_ADDRESS, 0);
    recipient->amount()->setSatoshi(1);

    QVERIFY(!recipient->isValid());
    QCOMPARE(recipient->amountError(), QStringLiteral("Amount is too small to send."));
    QVERIFY(!model->sendRecipientList()->allValid());
}

void WalletQmlModelTests::sendRecipientUsesNodeDustRelayFee()
{
    MockNode node;
    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    node.get_dust_relay_fee_fn = [] { return CFeeRate{10'000}; };
    node.ExpectAtLeast(node.calls.getDustRelayFee, 1);
    auto [wallet, model] = MakePasswordWalletModel(&node);
    auto* recipient = model->sendRecipientList()->currentRecipient();
    QVERIFY(recipient != nullptr);

    recipient->address()->setAddress(VALID_MAINNET_ADDRESS, 0);
    recipient->amount()->setSatoshi(600);

    QVERIFY(!recipient->isValid());
    QCOMPARE(recipient->amountError(), QStringLiteral("Amount is too small to send."));
    QVERIFY(!model->sendRecipientList()->allValid());
}

void WalletQmlModelTests::prepareTransactionRejectsDuplicateRecipientsBeforeUnlock()
{
    auto [wallet, model] = MakePasswordWalletModel();
    SetPasswordRecipient(*model, 1'000);

    model->sendRecipientList()->add();
    auto* second = model->sendRecipientList()->currentRecipient();
    QVERIFY(second != nullptr);
    second->address()->setAddress(VALID_MAINNET_ADDRESS, 0);
    second->amount()->setSatoshi(2'000);
    QVERIFY(second->isValid());

    QVERIFY(!model->sendRecipientList()->allValid());
    QCOMPARE(model->sendRecipientList()->validationError(), QString("Recipient addresses must be unique."));

    QVERIFY(!model->prepareTransactionWithPassphrase("secret"));
    QCOMPARE(model->transactionError(), QString("Recipient addresses must be unique."));
    QCOMPARE(wallet->unlock_calls, 0);
    QCOMPARE(wallet->lock_calls, 0);
    QVERIFY(wallet->create_transaction_sign_args.empty());
}

void WalletQmlModelTests::prepareTransactionWithPassphraseForwardsUtf8Bytes()
{
    auto [wallet, model] = MakePasswordWalletModel();
    SetPasswordRecipient(*model, 1'000);

    const QString passphrase{QString::fromUtf8("pässwörd-₿")};
    const std::string expected_passphrase{passphrase.toUtf8().toStdString()};

    QVERIFY(model->prepareTransactionWithPassphrase(passphrase));
    QCOMPARE(wallet->unlock_calls, 1);
    QCOMPARE(wallet->unlock_passphrases.size(), size_t{1});
    QCOMPARE(wallet->unlock_passphrases.front(), expected_passphrase);
    QCOMPARE(wallet->lock_calls, 1);
}

void WalletQmlModelTests::prepareTransactionWithPassphraseRelocksWhenRecipientsInvalid()
{
    auto [wallet, model] = MakePasswordWalletModel();
    auto* recipient = model->sendRecipientList()->currentRecipient();
    QVERIFY(recipient != nullptr);
    recipient->amount()->setSatoshi(1'000);
    QVERIFY(!recipient->isValid());

    QVERIFY(!model->sendRecipientList()->allValid());
    QVERIFY(model->sendRecipientList()->validationError().isEmpty());

    QVERIFY(!model->prepareTransactionWithPassphrase("secret"));
    QVERIFY(wallet->locked);
    QVERIFY(model->transactionError().isEmpty());
    QCOMPARE(wallet->unlock_calls, 0);
    QCOMPARE(wallet->lock_calls, 0);
    QVERIFY(wallet->create_transaction_sign_args.empty());
}

void WalletQmlModelTests::prepareTransactionWithPassphraseRequiresCompleteMultiRecipient()
{
    auto [wallet, model] = MakePasswordWalletModel();
    SetPasswordRecipient(*model, 1'000);

    model->sendRecipientList()->add();
    auto* second = model->sendRecipientList()->currentRecipient();
    QVERIFY(second != nullptr);
    QVERIFY(!second->isValid());

    QVERIFY(!model->sendRecipientList()->allValid());
    QCOMPARE(model->sendRecipientList()->validationError(), QString("Complete every recipient before continuing."));

    QVERIFY(!model->prepareTransactionWithPassphrase("secret"));
    QVERIFY(wallet->locked);
    QCOMPARE(model->transactionError(), QString("Complete every recipient before continuing."));
    QCOMPARE(wallet->unlock_calls, 0);
    QCOMPARE(wallet->lock_calls, 0);
    QVERIFY(wallet->create_transaction_sign_args.empty());
}

void WalletQmlModelTests::prepareTransactionWithPassphraseRelocksWhenCustomFeeInvalid()
{
    auto [wallet, model] = MakePasswordWalletModel();
    SetPasswordRecipient(*model, 1'000);
    model->setCustomFeeEnabled(true);
    model->setCustomFeeRate(QStringLiteral("not-a-fee"));

    QVERIFY(!model->prepareTransactionWithPassphrase("secret"));
    QVERIFY(wallet->locked);
    QCOMPARE(wallet->unlock_calls, 1);
    QCOMPARE(wallet->lock_calls, 1);
    QVERIFY(wallet->create_transaction_sign_args.empty());
}

void WalletQmlModelTests::prepareTransactionWithPassphraseReportsCreateErrorAndRelocks()
{
    auto [wallet, model] = MakePasswordWalletModel();
    SetPasswordRecipient(*model, 1'000);

    wallet->create_transaction_fn = [](const std::vector<wallet::CRecipient>&,
                                       const wallet::CCoinControl&,
                                       bool,
                                       int&,
                                       CAmount&) -> util::Result<CTransactionRef> {
        return util::Error{Untranslated("Transaction needs a change address, but we can't generate it. Error: Keypool ran out, please call keypoolrefill first")};
    };

    QVERIFY(!model->prepareTransactionWithPassphrase("secret"));
    QVERIFY(model->isEncrypted());
    QVERIFY(model->isLocked());
    QVERIFY(!model->transactionNeedsUnlock());
    QCOMPARE(model->transactionError(), QString("Transaction needs a change address, but we can't generate it. Error: Keypool ran out, please call keypoolrefill first"));
    QVERIFY(wallet->create_transaction_sign_args == std::vector<bool>{true});
    QCOMPARE(wallet->unlock_calls, 1);
    QCOMPARE(wallet->lock_calls, 1);
}

void WalletQmlModelTests::sendTransactionCommitsPreparedTransactionWithoutUnlockingAgain()
{
    auto [wallet, model] = MakePasswordWalletModel();
    SetPasswordRecipient(*model, 1'000);

    QVERIFY(model->prepareTransactionWithPassphrase("secret"));
    QVERIFY(wallet->locked);
    QCOMPARE(wallet->unlock_calls, 1);
    QCOMPARE(wallet->lock_calls, 1);

    QVERIFY(model->sendTransaction());
    QCOMPARE(wallet->unlock_calls, 1);
    QCOMPARE(wallet->lock_calls, 1);
    QCOMPARE(wallet->commit_calls, 1);
    QVERIFY(wallet->locked);
    QVERIFY(wallet->fill_psbt_sign_args.empty());
    QVERIFY(model->transactionError().isEmpty());
    QVERIFY(!model->transactionNeedsUnlock());
}

void WalletQmlModelTests::sendTransactionClearsSelectedCoins()
{
    auto [wallet, model] = MakePasswordWalletModel();
    SetPasswordRecipient(*model, 1'000);
    const COutPoint selected_outpoint{Txid::FromUint256(uint256::ONE), 1};

    model->selectCoin(selected_outpoint);
    QCOMPARE(model->listSelectedCoins().size(), size_t{1});

    QVERIFY(model->prepareTransactionWithPassphrase("secret"));
    QVERIFY(model->sendTransaction());
    QVERIFY(model->listSelectedCoins().empty());
}

void WalletQmlModelTests::clearingRecipientsClearsSelectedCoins()
{
    auto [wallet, model] = MakePasswordWalletModel();
    const COutPoint selected_outpoint{Txid::FromUint256(uint256::ONE), 1};

    model->selectCoin(selected_outpoint);
    QCOMPARE(model->listSelectedCoins().size(), size_t{1});

    model->sendRecipientList()->clear();
    QVERIFY(model->listSelectedCoins().empty());
}

void WalletQmlModelTests::saveCurrentTransactionAsPsbt_savesUnsignedPreparedTransaction()
{
    auto [wallet, model] = MakePasswordWalletModel();
    SetPasswordRecipient(*model, 1'000);

    const std::vector<unsigned char> script_sig_bytes{0x51};
    const std::vector<unsigned char> witness_bytes{0x02, 0x03};
    wallet->create_transaction_fn = [script_sig_bytes, witness_bytes](const std::vector<wallet::CRecipient>&,
                                                                      const wallet::CCoinControl&,
                                                                      bool,
                                                                      int& change_pos,
                                                                      CAmount& fee) -> util::Result<CTransactionRef> {
        CMutableTransaction mtx;
        mtx.vin.emplace_back(COutPoint{Txid::FromUint256(uint256::ONE), 0});
        mtx.vin[0].scriptSig = CScript{script_sig_bytes.begin(), script_sig_bytes.end()};
        mtx.vin[0].scriptWitness.stack.push_back(witness_bytes);
        mtx.vout.emplace_back(900, CScript{});
        change_pos = -1;
        fee = 100;
        return MakeTransactionRef(std::move(mtx));
    };

    QVERIFY(model->prepareTransactionWithPassphrase("secret"));

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{temp_dir.filePath(QStringLiteral("prepared.psbt"))};
    QCOMPARE(model->saveCurrentTransactionAsPsbt(path), QString());

    QFile file{path};
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray bytes{file.readAll()};
    std::vector<std::byte> raw;
    raw.reserve(bytes.size());
    for (const char byte : bytes) {
        raw.push_back(static_cast<std::byte>(static_cast<unsigned char>(byte)));
    }

    const auto decoded{DecodeRawPSBT(std::span<const std::byte>{raw.data(), raw.size()})};
    QVERIFY(decoded.has_value());
    const auto decoded_tx{decoded->GetUnsignedTx()};
    QVERIFY(decoded_tx.has_value());
    QCOMPARE(decoded_tx->vin.size(), size_t{1});
    QVERIFY(decoded_tx->vin[0].scriptSig.empty());
    QVERIFY(decoded_tx->vin[0].scriptWitness.IsNull());
    QCOMPARE(decoded->inputs.size(), size_t{1});
    QVERIFY(decoded->inputs[0].final_script_sig.empty());
    QVERIFY(decoded->inputs[0].final_script_witness.IsNull());
}

void WalletQmlModelTests::importPsbtFromFile_opensOwnedUnsignedPsbtWithoutSigning()
{
    auto [wallet, model] = MakePasswordWalletModel();

    const COutPoint owned_outpoint{Txid::FromUint256(uint256::ONE), 0};
    wallet->txin_is_mine_fn = [owned_outpoint](const CTxIn& txin) {
        return txin.prevout == owned_outpoint;
    };
    wallet->fill_psbt_fn = [wallet](const common::PSBTFillOptions& options,
                                    size_t* n_signed,
                                    PartiallySignedTransaction&,
                                    bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        if (n_signed) {
            *n_signed = 1;
        }
        complete = sign;
        return std::nullopt;
    };

    CMutableTransaction mtx;
    mtx.vin.emplace_back(owned_outpoint);
    mtx.vout.emplace_back(1'500, GetScriptForDestination(DecodeDestination(VALID_MAINNET_ADDRESS.toStdString())));
    PartiallySignedTransaction psbt{mtx, /*version=*/2};
    psbt.inputs[0].witness_utxo = CTxOut{2'000, CScript{}};

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{temp_dir.filePath(QStringLiteral("unsigned.psbt"))};
    QFile file{path};
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray raw{PsbtQmlModel::SerializePsbtRaw(psbt)};
    QCOMPARE(file.write(raw), raw.size());
    file.close();

    QVERIFY(!model->broadcastCurrentTransaction());
    QVERIFY(!model->transactionError().isEmpty());
    QCOMPARE(model->importPsbtFromFile(path), WalletQmlModel::PsbtImportResult::WalletCanSign);
    QVERIFY(model->transactionError().isEmpty());
    QVERIFY(!wallet->fill_psbt_sign_args.empty());
    QVERIFY(std::none_of(wallet->fill_psbt_sign_args.begin(), wallet->fill_psbt_sign_args.end(), [](bool sign) {
        return sign;
    }));
    QVERIFY(model->currentTransaction() != nullptr);
    QVERIFY(model->currentTransaction()->getWtx() != nullptr);
    QCOMPARE(model->currentTransaction()->getWtx()->vin.size(), size_t{1});
    QVERIFY(model->currentTransaction()->getWtx()->vin[0].scriptSig.empty());
    QVERIFY(model->currentTransaction()->getWtx()->vin[0].scriptWitness.IsNull());
    QCOMPARE(model->sendRecipientList()->count(), 1);
    QCOMPARE(model->sendRecipientList()->currentRecipient()->address()->address(), VALID_MAINNET_ADDRESS);
    QCOMPARE(model->sendRecipientList()->currentRecipient()->amount()->satoshi(), 1'500);
    QVERIFY(model->currentTransactionCanSend());
    QVERIFY(!model->currentTransactionCanBroadcast());
    QVERIFY(model->currentTransactionReviewMessage().isEmpty());
}

void WalletQmlModelTests::importPsbtFromFile_opensForeignUnsignedPsbtForReviewOnly()
{
    auto [wallet, model] = MakePasswordWalletModel();

    wallet->fill_psbt_fn = [wallet](const common::PSBTFillOptions& options,
                                    size_t* n_signed,
                                    PartiallySignedTransaction&,
                                    bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        if (n_signed) {
            *n_signed = 1;
        }
        complete = false;
        return std::nullopt;
    };

    CMutableTransaction mtx;
    mtx.vin.emplace_back(COutPoint{Txid::FromUint256(uint256::ONE), 0});
    mtx.vout.emplace_back(1'500, GetScriptForDestination(DecodeDestination(VALID_MAINNET_ADDRESS.toStdString())));
    PartiallySignedTransaction psbt{mtx, /*version=*/2};
    psbt.inputs[0].witness_utxo = CTxOut{2'000, CScript{}};

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{temp_dir.filePath(QStringLiteral("foreign-unsigned.psbt"))};
    QFile file{path};
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray raw{PsbtQmlModel::SerializePsbtRaw(psbt)};
    QCOMPARE(file.write(raw), raw.size());
    file.close();

    QCOMPARE(model->importPsbtFromFile(path), WalletQmlModel::PsbtImportResult::WalletCannotSign);
    QVERIFY(!wallet->fill_psbt_sign_args.empty());
    QVERIFY(std::none_of(wallet->fill_psbt_sign_args.begin(), wallet->fill_psbt_sign_args.end(), [](bool sign) {
        return sign;
    }));
    QVERIFY(model->currentTransaction() != nullptr);
    QVERIFY(model->currentTransaction()->getWtx() != nullptr);
    QCOMPARE(model->sendRecipientList()->count(), 1);
    QCOMPARE(model->sendRecipientList()->currentRecipient()->address()->address(), VALID_MAINNET_ADDRESS);
    QCOMPARE(model->sendRecipientList()->currentRecipient()->amount()->satoshi(), 1'500);
    QVERIFY(!model->currentTransactionCanSend());
    QVERIFY(!model->currentTransactionCanBroadcast());
    QCOMPARE(model->currentTransactionReviewMessage(), QString("This wallet does not have the keys to sign this transaction."));
    QVERIFY(!model->importedPsbt()->loaded());

    QVERIFY(!model->sendTransaction());
    QCOMPARE(wallet->commit_calls, 0);
    QCOMPARE(model->transactionError(), QString("This wallet does not have the keys to sign this transaction."));
}

void WalletQmlModelTests::saveReviewOnlyPsbt_preservesOriginalWithoutDerivationMetadata()
{
    auto [wallet, model] = MakePasswordWalletModel();

    PartiallySignedTransaction psbt{MakeReviewPsbt()};
    psbt.unknown[{0x50}] = {0x01};
    const QByteArray original{PsbtQmlModel::SerializePsbtRaw(psbt)};
    std::vector<bool> bip32_derivation_requests;
    wallet->fill_psbt_fn = [wallet, &bip32_derivation_requests](const common::PSBTFillOptions& options,
                                                               size_t* n_signed,
                                                               PartiallySignedTransaction& psbtx,
                                                               bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        const bool bip32derivs{options.bip32_derivs};
        bip32_derivation_requests.push_back(bip32derivs);
        if (bip32derivs) {
            psbtx.unknown[{0x53}] = {0x04};
        }
        if (n_signed) {
            *n_signed = 1;
        }
        complete = false;
        return std::nullopt;
    };

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString source_path{WritePsbt(psbt, temp_dir, QStringLiteral("review-only-source.psbt"))};
    QVERIFY(!source_path.isEmpty());

    QCOMPARE(model->importPsbtFromFile(source_path), WalletQmlModel::PsbtImportResult::WalletCannotSign);
    QCOMPARE(bip32_derivation_requests, std::vector<bool>({false}));

    const QString saved_path{temp_dir.filePath(QStringLiteral("review-only-saved.psbt"))};
    QCOMPARE(model->saveCurrentTransactionAsPsbt(saved_path), QString{});
    QCOMPARE(bip32_derivation_requests, std::vector<bool>({false}));

    QFile saved_file{saved_path};
    QVERIFY(saved_file.open(QIODevice::ReadOnly));
    QCOMPARE(saved_file.readAll(), original);
}

void WalletQmlModelTests::discardCurrentTransaction_clearsReviewState()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->fill_psbt_fn = [wallet](const common::PSBTFillOptions& options,
                                    size_t* n_signed,
                                    PartiallySignedTransaction&,
                                    bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        if (n_signed) {
            *n_signed = 0;
        }
        complete = false;
        return std::nullopt;
    };

    const PartiallySignedTransaction psbt{MakeReviewPsbt()};
    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{WritePsbt(psbt, temp_dir, QStringLiteral("discard-review.psbt"))};
    QVERIFY(!path.isEmpty());
    QCOMPARE(model->importPsbtFromFile(path), WalletQmlModel::PsbtImportResult::WalletCannotSign);
    QVERIFY(!model->sendTransaction());
    QVERIFY(!model->transactionError().isEmpty());

    QSignalSpy transaction_changed{model.get(), &WalletQmlModel::currentTransactionChanged};
    model->discardCurrentTransaction();

    QCOMPARE(transaction_changed.count(), 1);
    QVERIFY(model->currentTransaction() == nullptr);
    QVERIFY(!model->currentTransactionCanSend());
    QVERIFY(model->currentTransactionReviewMessage().isEmpty());
    QVERIFY(model->transactionError().isEmpty());
    QCOMPARE(model->sendRecipientList()->count(), 1);
    QVERIFY(model->sendRecipientList()->currentRecipient()->address()->address().isEmpty());
    QCOMPARE(model->sendRecipientList()->currentRecipient()->amount()->satoshi(), CAmount{0});
}

void WalletQmlModelTests::importPsbtFromFile_opensWatchOnlyUnsignedPsbtForReviewOnly()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->private_keys_disabled = true;

    const PartiallySignedTransaction psbt{MakeReviewPsbt()};
    const COutPoint owned_outpoint{FirstInputPrevout(psbt)};
    wallet->txin_is_mine_fn = [owned_outpoint](const CTxIn& txin) {
        return txin.prevout == owned_outpoint;
    };
    wallet->fill_psbt_fn = [wallet](const common::PSBTFillOptions& options,
                                    size_t* n_signed,
                                    PartiallySignedTransaction&,
                                    bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        if (n_signed) {
            *n_signed = 0;
        }
        complete = false;
        return std::nullopt;
    };

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{WritePsbt(psbt, temp_dir, QStringLiteral("watch-only.psbt"))};
    QVERIFY(!path.isEmpty());

    QCOMPARE(model->importPsbtFromFile(path), WalletQmlModel::PsbtImportResult::WalletCannotSign);
    QVERIFY(model->currentTransaction() != nullptr);
    QVERIFY(!model->currentTransactionCanSend());
    QCOMPARE(model->currentTransactionReviewMessage(), QString("This wallet does not have the keys to sign this transaction."));
}

void WalletQmlModelTests::saveCurrentTransactionAsPsbt_preservesImportedMetadata()
{
    auto [wallet, model] = MakePasswordWalletModel();

    PartiallySignedTransaction psbt{MakeReviewPsbt()};
    psbt.unknown[{0x50}] = {0x01};
    psbt.inputs[0].unknown[{0x51}] = {0x02};
    psbt.outputs[0].unknown[{0x52}] = {0x03};
    const QByteArray original{PsbtQmlModel::SerializePsbtRaw(psbt)};
    const COutPoint owned_outpoint{FirstInputPrevout(psbt)};
    wallet->txin_is_mine_fn = [owned_outpoint](const CTxIn& txin) {
        return txin.prevout == owned_outpoint;
    };
    wallet->fill_psbt_fn = [wallet](const common::PSBTFillOptions& options,
                                    size_t* n_signed,
                                    PartiallySignedTransaction&,
                                    bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        if (n_signed) {
            *n_signed = 1;
        }
        complete = false;
        return std::nullopt;
    };

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString source_path{WritePsbt(psbt, temp_dir, QStringLiteral("source.psbt"))};
    QVERIFY(!source_path.isEmpty());
    QCOMPARE(model->importPsbtFromFile(source_path), WalletQmlModel::PsbtImportResult::WalletCanSign);
    const auto fill_calls_after_import{wallet->fill_psbt_sign_args.size()};

    const QString saved_path{temp_dir.filePath(QStringLiteral("saved.psbt"))};
    QCOMPARE(model->saveCurrentTransactionAsPsbt(saved_path), QString{});
    QCOMPARE(wallet->fill_psbt_sign_args.size(), fill_calls_after_import);

    QFile saved_file{saved_path};
    QVERIFY(saved_file.open(QIODevice::ReadOnly));
    const QByteArray bytes{saved_file.readAll()};
    QCOMPARE(bytes, original);
    std::vector<std::byte> raw;
    raw.reserve(bytes.size());
    for (const char byte : bytes) {
        raw.push_back(static_cast<std::byte>(static_cast<unsigned char>(byte)));
    }

    const auto saved{DecodeRawPSBT(std::span<const std::byte>{raw.data(), raw.size()})};
    QVERIFY(saved.has_value());
    QCOMPARE(saved->unknown, psbt.unknown);
    QCOMPARE(saved->inputs[0].unknown, psbt.inputs[0].unknown);
    QCOMPARE(saved->outputs[0].unknown, psbt.outputs[0].unknown);
}

void WalletQmlModelTests::sendImportedPsbtWithPassphraseSignsOnceAndRelocks()
{
    auto [wallet, model] = MakePasswordWalletModel();

    const PartiallySignedTransaction psbt{MakeReviewPsbt()};
    const COutPoint owned_outpoint{FirstInputPrevout(psbt)};
    wallet->txin_is_mine_fn = [owned_outpoint](const CTxIn& txin) {
        return txin.prevout == owned_outpoint;
    };
    wallet->fill_psbt_fn = [wallet](const common::PSBTFillOptions& options,
                                    size_t* n_signed,
                                    PartiallySignedTransaction& psbt,
                                    bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        if (n_signed) {
            *n_signed = 1;
        }
        if (sign) {
            CompleteReviewPsbt(psbt);
        }
        complete = sign;
        return std::nullopt;
    };

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{WritePsbt(psbt, temp_dir, QStringLiteral("locked.psbt"))};
    QVERIFY(!path.isEmpty());
    QCOMPARE(model->importPsbtFromFile(path), WalletQmlModel::PsbtImportResult::WalletCanSign);

    QVERIFY(!model->sendTransaction());
    QVERIFY(model->transactionNeedsUnlock());
    QCOMPARE(wallet->unlock_calls, 0);
    QCOMPARE(std::count(wallet->fill_psbt_sign_args.begin(), wallet->fill_psbt_sign_args.end(), true), 0);

    QVERIFY(model->sendTransactionWithPassphrase(QStringLiteral("secret")));
    QCOMPARE(wallet->unlock_calls, 1);
    QCOMPARE(wallet->lock_calls, 1);
    QVERIFY(wallet->locked);
    QCOMPARE(wallet->commit_calls, 1);
    QCOMPARE(std::count(wallet->fill_psbt_sign_args.begin(), wallet->fill_psbt_sign_args.end(), true), 1);
}

void WalletQmlModelTests::externalSignerApprovalSignsImportedPsbtOnlyOnce()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->private_keys_disabled = true;
    wallet->external_signer = true;

    const PartiallySignedTransaction psbt{MakeReviewPsbt()};
    const COutPoint owned_outpoint{FirstInputPrevout(psbt)};
    wallet->txin_is_mine_fn = [owned_outpoint](const CTxIn& txin) {
        return txin.prevout == owned_outpoint;
    };
    wallet->fill_psbt_fn = [wallet](const common::PSBTFillOptions& options,
                                    size_t* n_signed,
                                    PartiallySignedTransaction& psbt,
                                    bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        if (n_signed) {
            *n_signed = 1;
        }
        if (sign) {
            CompleteReviewPsbt(psbt);
        }
        complete = false;
        return std::nullopt;
    };

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{WritePsbt(psbt, temp_dir, QStringLiteral("external.psbt"))};
    QVERIFY(!path.isEmpty());
    QCOMPARE(model->importPsbtFromFile(path), WalletQmlModel::PsbtImportResult::WalletCanSign);

    QSignalSpy succeeded_spy{model.get(), &WalletQmlModel::externalSignerApprovalSucceeded};
    model->approveExternalSignerTransaction();
    QCOMPARE(succeeded_spy.count(), 1);
    QCOMPARE(std::count(wallet->fill_psbt_sign_args.begin(), wallet->fill_psbt_sign_args.end(), true), 1);

    QVERIFY(model->sendTransaction());
    QCOMPARE(wallet->commit_calls, 1);
    QCOMPARE(std::count(wallet->fill_psbt_sign_args.begin(), wallet->fill_psbt_sign_args.end(), true), 1);
}

void WalletQmlModelTests::externalSignerApprovalKeepsIncompleteSignedPsbt()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->private_keys_disabled = true;
    wallet->external_signer = true;

    const PartiallySignedTransaction psbt{MakeReviewPsbt()};
    const COutPoint owned_outpoint{FirstInputPrevout(psbt)};
    wallet->txin_is_mine_fn = [owned_outpoint](const CTxIn& txin) {
        return txin.prevout == owned_outpoint;
    };

    const std::vector<unsigned char> signer_key{0x53};
    const std::vector<unsigned char> signer_value{0x99};
    wallet->fill_psbt_fn = [wallet, signer_key, signer_value](const common::PSBTFillOptions& options,
                                                              size_t* n_signed,
                                                              PartiallySignedTransaction& psbt,
                                                              bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        if (n_signed) {
            *n_signed = 1;
        }
        if (sign) {
            psbt.inputs[0].unknown[signer_key] = signer_value;
        }
        complete = false;
        return std::nullopt;
    };

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{WritePsbt(psbt, temp_dir, QStringLiteral("incomplete-external.psbt"))};
    QVERIFY(!path.isEmpty());
    QCOMPARE(model->importPsbtFromFile(path), WalletQmlModel::PsbtImportResult::WalletCanSign);

    QSignalSpy succeeded_spy{model.get(), &WalletQmlModel::externalSignerApprovalSucceeded};
    QSignalSpy partially_succeeded_spy{model.get(), &WalletQmlModel::externalSignerApprovalPartiallySucceeded};
    QSignalSpy failed_spy{model.get(), &WalletQmlModel::externalSignerApprovalFailed};
    model->approveExternalSignerTransaction();

    QCOMPARE(succeeded_spy.count(), 0);
    QCOMPARE(partially_succeeded_spy.count(), 1);
    QCOMPARE(failed_spy.count(), 0);
    QVERIFY(!model->currentTransactionCanSend());
    QVERIFY(!model->currentTransactionCanBroadcast());
    QCOMPARE(model->currentTransactionReviewMessage(), QString("Signed on external signer. More signatures are required."));
    QCOMPARE(std::count(wallet->fill_psbt_sign_args.begin(), wallet->fill_psbt_sign_args.end(), true), 1);

    const QString saved_path{temp_dir.filePath(QStringLiteral("saved-incomplete-external.psbt"))};
    QCOMPARE(model->saveCurrentTransactionAsPsbt(saved_path), QString{});

    CMutableTransaction empty_tx;
    PartiallySignedTransaction saved{empty_tx, /*version=*/2};
    QCOMPARE(PsbtQmlModel::LoadPsbtFromFile(saved_path, saved), QString{});
    QVERIFY(saved.inputs[0].unknown.contains(signer_key));
    QCOMPARE(saved.inputs[0].unknown.at(signer_key), signer_value);
}

void WalletQmlModelTests::importPsbtFromFile_broadcastsCompleteForeignMultisigPsbt()
{
    MockNode node;
    auto [wallet, model] = MakePasswordWalletModel(&node);

    wallet->fill_psbt_fn = [wallet](const common::PSBTFillOptions& options,
                                    size_t* n_signed,
                                    PartiallySignedTransaction&,
                                    bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        if (n_signed) {
            *n_signed = 0;
        }
        complete = false;
        return std::nullopt;
    };

    CKey key1;
    CKey key2;
    key1.MakeNewKey(true);
    key2.MakeNewKey(true);
    const CScript witness_script{GetScriptForMultisig(2, {key1.GetPubKey(), key2.GetPubKey()})};

    CMutableTransaction mtx;
    mtx.vin.emplace_back(COutPoint{Txid::FromUint256(uint256::ONE), 0});
    mtx.vout.emplace_back(1'500, GetScriptForDestination(DecodeDestination(VALID_MAINNET_ADDRESS.toStdString())));
    PartiallySignedTransaction psbt{mtx, /*version=*/2};
    psbt.inputs[0].witness_utxo = CTxOut{2'000, GetScriptForDestination(WitnessV0ScriptHash(witness_script))};
    psbt.inputs[0].witness_script = witness_script;
    QVERIFY(PsbtQmlModel::IsMultisigPsbtInput(psbt, 0));

    FillableSigningProvider provider;
    QVERIFY(provider.AddCScript(witness_script));
    QVERIFY(provider.AddKey(key1));
    QVERIFY(provider.AddKey(key2));
    const auto txdata{PrecomputePSBTData(psbt)};
    QVERIFY(txdata.has_value());
    QVERIFY(SignPSBTInput(provider, psbt, 0, &*txdata, /*options=*/{}).has_value());
    QVERIFY(FinalizePSBT(psbt));

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{temp_dir.filePath(QStringLiteral("complete-multisig.psbt"))};
    QFile file{path};
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray raw{PsbtQmlModel::SerializePsbtRaw(psbt)};
    QCOMPARE(file.write(raw), raw.size());
    file.close();

    QCOMPARE(model->importPsbtFromFile(path), WalletQmlModel::PsbtImportResult::WalletCannotSign);
    QVERIFY(!model->currentTransactionCanSend());
    QVERIFY(model->currentTransactionCanBroadcast());
    QVERIFY(model->currentTransactionReviewMessage().isEmpty());
    QCOMPARE(wallet->commit_calls, 0);

    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    node.broadcast_transaction_fn = [](CTransactionRef, CAmount, CFeeRate, std::string&) { return node::TransactionError::OK; };
    node.ExpectExactly(node.calls.broadcastTransaction, 1);
    QVERIFY(model->broadcastCurrentTransaction());
    QCOMPARE(wallet->commit_calls, 0);
    QVERIFY(!model->currentTransactionCanBroadcast());
    QVERIFY(model->transactionError().isEmpty());
}

void WalletQmlModelTests::saveCompleteBroadcastableImportedPsbt_preservesOriginalPsbt()
{
    MockNode node;
    auto [wallet, model] = MakePasswordWalletModel(&node);

    wallet->fill_psbt_fn = [wallet](const common::PSBTFillOptions& options,
                                    size_t* n_signed,
                                    PartiallySignedTransaction&,
                                    bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        if (n_signed) {
            *n_signed = 0;
        }
        complete = false;
        return std::nullopt;
    };

    CKey key1;
    CKey key2;
    key1.MakeNewKey(true);
    key2.MakeNewKey(true);
    const CScript witness_script{GetScriptForMultisig(2, {key1.GetPubKey(), key2.GetPubKey()})};

    CMutableTransaction mtx;
    mtx.vin.emplace_back(COutPoint{Txid::FromUint256(uint256::ONE), 0});
    mtx.vout.emplace_back(1'500, GetScriptForDestination(DecodeDestination(VALID_MAINNET_ADDRESS.toStdString())));

    PartiallySignedTransaction psbt{mtx, /*version=*/2};
    psbt.inputs[0].witness_utxo = CTxOut{2'000, GetScriptForDestination(WitnessV0ScriptHash(witness_script))};
    psbt.inputs[0].witness_script = witness_script;

    FillableSigningProvider provider;
    QVERIFY(provider.AddCScript(witness_script));
    QVERIFY(provider.AddKey(key1));
    QVERIFY(provider.AddKey(key2));

    const auto txdata{PrecomputePSBTData(psbt)};
    QVERIFY(txdata.has_value());
    QVERIFY(SignPSBTInput(provider, psbt, 0, &*txdata, {.finalize = false}).has_value());

    QVERIFY(!psbt.inputs[0].partial_sigs.empty());
    QVERIFY(!psbt.inputs[0].witness_script.empty());
    QVERIFY(psbt.inputs[0].final_script_witness.IsNull());

    PartiallySignedTransaction finalized_copy{psbt};
    QVERIFY(FinalizePSBT(finalized_copy));
    QVERIFY(finalized_copy.inputs[0].partial_sigs.empty());
    QVERIFY(finalized_copy.inputs[0].witness_script.empty());
    QVERIFY(!finalized_copy.inputs[0].final_script_witness.IsNull());

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString source_path{WritePsbt(psbt, temp_dir, QStringLiteral("complete-unfinalized.psbt"))};
    QVERIFY(!source_path.isEmpty());

    QCOMPARE(model->importPsbtFromFile(source_path), WalletQmlModel::PsbtImportResult::WalletCannotSign);
    QVERIFY(!model->currentTransactionCanSend());
    QVERIFY(model->currentTransactionCanBroadcast());

    const QString saved_path{temp_dir.filePath(QStringLiteral("saved.psbt"))};
    QCOMPARE(model->saveCurrentTransactionAsPsbt(saved_path), QString{});

    CMutableTransaction empty_tx;
    PartiallySignedTransaction saved{empty_tx, /*version=*/2};
    QCOMPARE(PsbtQmlModel::LoadPsbtFromFile(saved_path, saved), QString{});

    QCOMPARE(saved.inputs[0].partial_sigs.size(), psbt.inputs[0].partial_sigs.size());
    QVERIFY(saved.inputs[0].witness_script == psbt.inputs[0].witness_script);
    QVERIFY(saved.inputs[0].final_script_witness.IsNull());
    QCOMPARE(PsbtQmlModel::SerializePsbtRaw(saved), PsbtQmlModel::SerializePsbtRaw(psbt));
}

void WalletQmlModelTests::importPsbtFromFile_skipsZeroValueOpReturnOutputs()
{
    auto [wallet, model] = MakePasswordWalletModel();

    wallet->fill_psbt_fn = [wallet](const common::PSBTFillOptions& options,
                                    size_t* n_signed,
                                    PartiallySignedTransaction&,
                                    bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        if (n_signed) {
            *n_signed = 0;
        }
        complete = false;
        return std::nullopt;
    };

    const PartiallySignedTransaction base_psbt{MakeReviewPsbt()};
    CMutableTransaction psbt_tx{UnsignedTx(base_psbt)};
    psbt_tx.vout.emplace_back(0, CScript{} << OP_RETURN << std::vector<unsigned char>{0x01, 0x02});
    PartiallySignedTransaction psbt{psbt_tx, /*version=*/2};
    psbt.inputs[0] = base_psbt.inputs[0];
    CompleteReviewPsbt(psbt);
    const QByteArray original{PsbtQmlModel::SerializePsbtRaw(psbt)};

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString source_path{WritePsbt(psbt, temp_dir, QStringLiteral("op-return.psbt"))};
    QVERIFY(!source_path.isEmpty());

    QCOMPARE(model->importPsbtFromFile(source_path), WalletQmlModel::PsbtImportResult::WalletCannotSign);
    QVERIFY(model->currentTransaction() != nullptr);
    QVERIFY(model->currentTransactionCanBroadcast());
    QCOMPARE(model->sendRecipientList()->count(), 1);
    QCOMPARE(model->sendRecipientList()->currentRecipient()->address()->address(), VALID_MAINNET_ADDRESS);
    QCOMPARE(model->sendRecipientList()->currentRecipient()->amount()->satoshi(), CAmount{1'500});

    const QString saved_path{temp_dir.filePath(QStringLiteral("op-return-saved.psbt"))};
    QCOMPARE(model->saveCurrentTransactionAsPsbt(saved_path), QString{});

    QFile saved_file{saved_path};
    QVERIFY(saved_file.open(QIODevice::ReadOnly));
    QCOMPARE(saved_file.readAll(), original);
}

void WalletQmlModelTests::importPsbtFromFile_opensUnsignedMultisigPsbtForReviewOnly()
{
    auto [wallet, model] = MakePasswordWalletModel();

    wallet->fill_psbt_fn = [wallet](const common::PSBTFillOptions& options,
                                    size_t* n_signed,
                                    PartiallySignedTransaction&,
                                    bool& complete) {
        const bool sign{options.sign};
        wallet->fill_psbt_sign_args.push_back(sign);
        if (n_signed) {
            *n_signed = 0;
        }
        complete = false;
        return std::nullopt;
    };

    CKey key1;
    CKey key2;
    CKey key3;
    key1.MakeNewKey(true);
    key2.MakeNewKey(true);
    key3.MakeNewKey(true);
    const CScript witness_script{GetScriptForMultisig(2, {key1.GetPubKey(), key2.GetPubKey(), key3.GetPubKey()})};

    CMutableTransaction mtx;
    mtx.vin.emplace_back(COutPoint{Txid::FromUint256(uint256::ONE), 0});
    mtx.vout.emplace_back(1'500, GetScriptForDestination(DecodeDestination(VALID_MAINNET_ADDRESS.toStdString())));
    PartiallySignedTransaction psbt{mtx, /*version=*/2};
    psbt.inputs[0].witness_utxo = CTxOut{2'000, GetScriptForDestination(WitnessV0ScriptHash(witness_script))};
    psbt.inputs[0].witness_script = witness_script;

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{WritePsbt(psbt, temp_dir, QStringLiteral("unsigned-multisig.psbt"))};
    QVERIFY(!path.isEmpty());

    QCOMPARE(model->importPsbtFromFile(path), WalletQmlModel::PsbtImportResult::WalletCannotSign);
    QVERIFY(model->currentTransaction() != nullptr);
    QVERIFY(!model->currentTransactionCanSend());
    QVERIFY(!model->currentTransactionCanBroadcast());
    QCOMPARE(model->currentTransactionReviewMessage(), QString("This transaction requires 2 of 3 signatures."));
}

void WalletQmlModelTests::importPsbtFromFile_blocksBroadcastWhenFeeIsInvalid()
{
    MockNode node;
    auto [wallet, model] = MakePasswordWalletModel(&node);

    CKey key1;
    CKey key2;
    key1.MakeNewKey(true);
    key2.MakeNewKey(true);
    const CScript witness_script{GetScriptForMultisig(2, {key1.GetPubKey(), key2.GetPubKey()})};

    CMutableTransaction mtx;
    mtx.vin.emplace_back(COutPoint{Txid::FromUint256(uint256::ONE), 0});
    mtx.vout.emplace_back(2'500, GetScriptForDestination(DecodeDestination(VALID_MAINNET_ADDRESS.toStdString())));
    PartiallySignedTransaction psbt{mtx, /*version=*/2};
    psbt.inputs[0].witness_utxo = CTxOut{2'000, GetScriptForDestination(WitnessV0ScriptHash(witness_script))};
    psbt.inputs[0].witness_script = witness_script;

    FillableSigningProvider provider;
    QVERIFY(provider.AddCScript(witness_script));
    QVERIFY(provider.AddKey(key1));
    QVERIFY(provider.AddKey(key2));
    const auto txdata{PrecomputePSBTData(psbt)};
    QVERIFY(txdata.has_value());
    QVERIFY(SignPSBTInput(provider, psbt, 0, &*txdata, /*options=*/{}).has_value());
    QVERIFY(FinalizePSBT(psbt));

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{WritePsbt(psbt, temp_dir, QStringLiteral("complete-with-invalid-fee.psbt"))};
    QVERIFY(!path.isEmpty());

    QCOMPARE(model->importPsbtFromFile(path), WalletQmlModel::PsbtImportResult::WalletCannotSign);
    QVERIFY(!model->currentTransactionCanSend());
    QVERIFY(!model->currentTransactionCanBroadcast());
    QCOMPARE(
        model->currentTransactionReviewMessage(),
        QString("The transaction fee is missing or invalid. Add valid input information before broadcasting."));

    [[maybe_unused]] auto verify_node = node.VerifyOnExit();
    node.ExpectNoCalls(node.calls.broadcastTransaction);
    QVERIFY(!model->broadcastCurrentTransaction());
    QCOMPARE(model->transactionError(), QString("This transaction is not ready to broadcast."));
}

void WalletQmlModelTests::importPsbtFromFile_returnsTransactionAlreadyKnownWhenTxIsInWallet()
{
    auto [wallet, model] = MakePasswordWalletModel();

    CMutableTransaction mtx;
    mtx.vin.emplace_back(COutPoint{Txid::FromUint256(uint256::ONE), 0});
    mtx.vout.emplace_back(1'500, GetScriptForDestination(DecodeDestination(VALID_MAINNET_ADDRESS.toStdString())));
    PartiallySignedTransaction psbt{mtx, /*version=*/2};
    psbt.inputs[0].witness_utxo = CTxOut{2'000, CScript{}};

    const Txid psbt_txid{UnsignedTx(psbt).GetHash()};
    wallet->known_txids.insert(psbt_txid);
    wallet->fill_psbt_sign_args.clear();

    QTemporaryDir temp_dir;
    QVERIFY(temp_dir.isValid());
    const QString path{WritePsbt(psbt, temp_dir, QStringLiteral("already-known.psbt"))};
    QVERIFY(!path.isEmpty());

    QCOMPARE(model->importPsbtFromFile(path), WalletQmlModel::PsbtImportResult::TransactionAlreadyKnown);
    QCOMPARE(model->importedPsbt()->matchedTxid(), QString::fromStdString(psbt_txid.GetHex()));

    // The review flow must be skipped entirely.
    QVERIFY(wallet->fill_psbt_sign_args.empty());
    QVERIFY(model->currentTransaction() == nullptr);
    QCOMPARE(model->sendRecipientList()->count(), 1);
    QVERIFY(model->sendRecipientList()->currentRecipient()->address()->address().isEmpty());
}

void WalletQmlModelTests::bumpTransactionOnLockedWalletRequiresPassword()
{
    auto [wallet, model] = MakePasswordWalletModel();
    auto* bump_model = model->bumpModel();

    bump_model->prepareFeeBump(QString::fromStdString(Txid::FromUint256(uint256::ONE).GetHex()), 1);
    QCOMPARE(bump_model->state(), BumpTransactionModel::NeedsConfirmation);

    QVERIFY(!bump_model->confirmFeeBump());
    QCOMPARE(bump_model->state(), BumpTransactionModel::NeedsConfirmation);
    QVERIFY(bump_model->needsUnlock());
    QCOMPARE(bump_model->errorText(), QString("Enter your wallet password to update this transaction."));
    QCOMPARE(wallet->unlock_calls, 0);
    QCOMPARE(wallet->sign_bump_calls, 0);
    QCOMPARE(wallet->commit_bump_calls, 0);
}

void WalletQmlModelTests::bumpTransactionWithPassphraseUnlocksCommitsAndRelocks()
{
    auto [wallet, model] = MakePasswordWalletModel();
    auto* bump_model = model->bumpModel();

    bump_model->prepareFeeBump(QString::fromStdString(Txid::FromUint256(uint256::ONE).GetHex()), 1);
    QCOMPARE(bump_model->state(), BumpTransactionModel::NeedsConfirmation);

    QVERIFY(bump_model->confirmFeeBumpWithPassphrase(QStringLiteral("secret")));
    QCOMPARE(bump_model->state(), BumpTransactionModel::Succeeded);
    QVERIFY(!bump_model->newTxid().isEmpty());
    QVERIFY(!bump_model->needsUnlock());
    QCOMPARE(wallet->unlock_calls, 1);
    QCOMPARE(wallet->unlock_passphrases.size(), size_t{1});
    QCOMPARE(wallet->unlock_passphrases.front(), std::string{"secret"});
    QCOMPARE(wallet->lock_calls, 1);
    QCOMPARE(wallet->sign_bump_calls, 1);
    QCOMPARE(wallet->commit_bump_calls, 1);
    QVERIFY(wallet->locked);
}

void WalletQmlModelTests::bumpTransactionWithWrongPassphraseDoesNotSign()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->unlock_fn = [wallet](const SecureString& passphrase) {
        ++wallet->unlock_calls;
        wallet->unlock_passphrases.emplace_back(passphrase.begin(), passphrase.end());
        return util::Unexpected{wallet::WalletError{wallet::WalletErrorCode::PassphraseIncorrect, Untranslated("")}};
    };
    auto* bump_model = model->bumpModel();

    bump_model->prepareFeeBump(QString::fromStdString(Txid::FromUint256(uint256::ONE).GetHex()), 1);
    QCOMPARE(bump_model->state(), BumpTransactionModel::NeedsConfirmation);

    QVERIFY(!bump_model->confirmFeeBumpWithPassphrase(QStringLiteral("wrong")));
    QCOMPARE(bump_model->state(), BumpTransactionModel::NeedsConfirmation);
    QVERIFY(bump_model->needsUnlock());
    QCOMPARE(bump_model->errorText(), QString("The wallet password you entered was incorrect."));
    QCOMPARE(wallet->unlock_calls, 1);
    QCOMPARE(wallet->lock_calls, 0);
    QCOMPARE(wallet->sign_bump_calls, 0);
    QCOMPARE(wallet->commit_bump_calls, 0);
    QVERIFY(wallet->locked);
}

void WalletQmlModelTests::signVerifyMessageRejectsNonP2PKHAddress()
{
    auto [wallet, model] = MakePasswordWalletModel();
    auto* sign_verify = model->signVerifyMessageModel();

    QVERIFY(!sign_verify->isLegacyP2PKHAddress(QString::fromLatin1(NON_P2PKH_ADDRESS)));
    QVERIFY(!CompleteSigning(*sign_verify, sign_verify->signMessage(QString::fromLatin1(NON_P2PKH_ADDRESS), "message")));
    QCOMPARE(sign_verify->signingError(), QString("Enter a legacy P2PKH bitcoin address."));
    QCOMPARE(wallet->sign_message_calls, 0);
}

void WalletQmlModelTests::signVerifyMessageSignsWithLegacyP2PKHAddress()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->encrypted = false;
    wallet->locked = false;
    auto* sign_verify = model->signVerifyMessageModel();

    QVERIFY(sign_verify->isLegacyP2PKHAddress(VALID_MAINNET_ADDRESS));
    QVERIFY(CompleteSigning(*sign_verify, sign_verify->signMessage(VALID_MAINNET_ADDRESS, "hello")));
    QCOMPARE(wallet->sign_message_calls, 1);
    QCOMPARE(wallet->last_signed_message, std::string("hello"));
    QCOMPARE(sign_verify->signature(), QString("fake-signature"));
    QVERIFY(sign_verify->signingError().isEmpty());
    QVERIFY(!sign_verify->signingNeedsUnlock());
}

void WalletQmlModelTests::signVerifyMessageWithPassphraseUnlocksSignsAndRelocks()
{
    auto [wallet, model] = MakePasswordWalletModel();
    auto* sign_verify = model->signVerifyMessageModel();

    QVERIFY(!CompleteSigning(*sign_verify, sign_verify->signMessage(VALID_MAINNET_ADDRESS, "hello")));
    QVERIFY(sign_verify->signingNeedsUnlock());
    QCOMPARE(wallet->unlock_calls, 0);

    QVERIFY(CompleteSigning(*sign_verify, sign_verify->signMessageWithPassphrase(VALID_MAINNET_ADDRESS, "hello", "secret")));
    QCOMPARE(wallet->unlock_calls, 1);
    QCOMPARE(wallet->lock_calls, 1);
    QVERIFY(wallet->locked);
    QCOMPARE(sign_verify->signature(), QString("fake-signature"));
}

void WalletQmlModelTests::signVerifyMessageSurfacesSigningFailure()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->encrypted = false;
    wallet->locked = false;
    wallet->sign_message_fn = [](const std::string&, const PKHash&, std::string&) {
        return SigningResult::PRIVATE_KEY_NOT_AVAILABLE;
    };
    auto* sign_verify = model->signVerifyMessageModel();

    QVERIFY(!CompleteSigning(*sign_verify, sign_verify->signMessage(VALID_MAINNET_ADDRESS, "hello")));
    QVERIFY(sign_verify->signature().isEmpty());
    QCOMPARE(sign_verify->signingError(), QString("Private key not available"));
}

void WalletQmlModelTests::signVerifyMessageVerifiesValidSignature()
{
    CKey key;
    key.MakeNewKey(true);
    const QString address{QString::fromStdString(EncodeDestination(PKHash(key.GetPubKey())))};
    const QString message{"hello"};
    std::string signature;
    QVERIFY(MessageSign(key, message.toStdString(), signature));

    auto [wallet, model] = MakePasswordWalletModel();
    auto* sign_verify = model->signVerifyMessageModel();

    QVERIFY(sign_verify->isLegacyP2PKHAddress(address));
    QVERIFY(CompleteVerification(*sign_verify, sign_verify->verifyMessage(address, message, QString::fromStdString(signature))));
    QVERIFY(!CompleteVerification(*sign_verify, sign_verify->verifyMessage(address, message + "!", QString::fromStdString(signature))));
    QVERIFY(!CompleteVerification(*sign_verify, sign_verify->verifyMessage(QString::fromLatin1(NON_P2PKH_ADDRESS), message, QString::fromStdString(signature))));
}

void WalletQmlModelTests::signVerifyMessageSignsEmptyMessage()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->encrypted = false;
    wallet->locked = false;
    auto* sign_verify = model->signVerifyMessageModel();

    QVERIFY(CompleteSigning(*sign_verify, sign_verify->signMessage(VALID_MAINNET_ADDRESS, QString())));
    QCOMPARE(wallet->sign_message_calls, 1);
    QCOMPARE(wallet->last_signed_message, std::string{});
    QCOMPARE(sign_verify->signature(), QString("fake-signature"));
    QVERIFY(sign_verify->signingError().isEmpty());
}

void WalletQmlModelTests::signVerifyMessageWrongPassphraseSurfacesErrorAndDoesNotRelock()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->unlock_fn = [wallet](const SecureString& passphrase) {
        ++wallet->unlock_calls;
        wallet->unlock_passphrases.emplace_back(passphrase.begin(), passphrase.end());
        return util::Unexpected{wallet::WalletError{wallet::WalletErrorCode::PassphraseIncorrect, Untranslated("")}};
    };
    auto* sign_verify = model->signVerifyMessageModel();

    QVERIFY(!CompleteSigning(*sign_verify, sign_verify->signMessageWithPassphrase(VALID_MAINNET_ADDRESS, "hello", "wrong")));
    QCOMPARE(wallet->unlock_calls, 1);
    QCOMPARE(wallet->lock_calls, 0);
    QCOMPARE(wallet->sign_message_calls, 0);
    QCOMPARE(sign_verify->signingError(), QString("The wallet password you entered was incorrect."));
    QVERIFY(sign_verify->signature().isEmpty());
}

void WalletQmlModelTests::signVerifyMessageWithoutWalletSurfacesError()
{
    SignVerifyMessageModel sign_verify{nullptr};

    QVERIFY(!sign_verify.signMessage(VALID_MAINNET_ADDRESS, "hello"));
    QCOMPARE(sign_verify.signingError(), QString("No wallet is selected."));
    QVERIFY(sign_verify.signature().isEmpty());
}

void WalletQmlModelTests::signVerifyMessageClearResetsState()
{
    auto [wallet, model] = MakePasswordWalletModel();
    wallet->encrypted = false;
    wallet->locked = false;
    auto* sign_verify = model->signVerifyMessageModel();

    QVERIFY(CompleteSigning(*sign_verify, sign_verify->signMessage(VALID_MAINNET_ADDRESS, "hello")));
    QVERIFY(!sign_verify->signature().isEmpty());

    QVERIFY(!CompleteSigning(*sign_verify, sign_verify->signMessage(QString::fromLatin1(NON_P2PKH_ADDRESS), "hello")));
    QVERIFY(!sign_verify->signingError().isEmpty());
    QVERIFY(sign_verify->signature().isEmpty());

    sign_verify->clear();
    QVERIFY(sign_verify->signature().isEmpty());
    QVERIFY(sign_verify->signingError().isEmpty());
    QVERIFY(!sign_verify->signingNeedsUnlock());
}

void WalletQmlModelTests::signVerifyMessageVerifyRejectsEmptySignature()
{
    auto [wallet, model] = MakePasswordWalletModel();
    auto* sign_verify = model->signVerifyMessageModel();

    QVERIFY(!CompleteVerification(*sign_verify, sign_verify->verifyMessage(VALID_MAINNET_ADDRESS, "hello", QString())));
    QVERIFY(!CompleteVerification(*sign_verify, sign_verify->verifyMessage(VALID_MAINNET_ADDRESS, "hello", QStringLiteral("   "))));
}

void WalletQmlModelTests::sendTransactionWithPrivateKeysDisabledDoesNotCommit()
{
    auto [wallet, model] = MakePasswordWalletModel();
    SetPasswordRecipient(*model, 1'000);
    wallet->private_keys_disabled = true;

    QVERIFY(model->prepareTransaction());
    QVERIFY(wallet->locked);

    QVERIFY(!model->sendTransaction());
    QCOMPARE(model->transactionError(), QString("This wallet cannot sign transactions."));
    QCOMPARE(wallet->commit_calls, 0);
    QVERIFY(wallet->fill_psbt_sign_args.empty());
}

#ifdef BITCOINQML_NO_TEST_MAIN
#include <test/qt_test_registry.h>
BITCOINQML_REGISTER_QT_TEST(WalletQmlModelTests)
#else
QTEST_MAIN(WalletQmlModelTests)
#endif
#include "test_walletqmlmodel.moc"
