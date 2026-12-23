
// Copyright (c) 2024-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/walletqmlmodel.h>
#include <qml/guithread.h>

#include <common/messages.h>
#include <qml/bitcoinamount.h>
#include <qml/models/addresslistmodel.h>
#include <qml/models/paymentrequest.h>
#include <qml/models/preferencesstore.h>
#include <qml/models/psbtqmlmodel.h>
#include <qml/models/receiverequestentry.h>
#include <qml/models/receiverequesthistorymodel.h>
#include <qml/models/sendrecipient.h>
#include <qml/models/sendrecipientslistmodel.h>
#include <qml/models/signverifymessagemodel.h>
#include <qml/models/walletunlock.h>
#include <qml/models/walletqmlmodeltransaction.h>
#include <qml/models/transactionflow.h>
#include <qml/util.h>

#include <chainparams.h>
#include <common/types.h>
#include <consensus/amount.h>
#include <interfaces/chain.h>
#include <interfaces/node.h>
#include <consensus/tx_check.h>
#include <consensus/validation.h>
#include <interfaces/wallet.h>
#include <key_io.h>
#include <node/psbt.h>
#include <node/transaction.h>
#include <node/types.h>
#include <addresstype.h>
#include <outputtype.h>
#include <policy/feerate.h>
#include <policy/policy.h>
#include <policy/truc_policy.h>
#include <primitives/transaction.h>
#include <psbt.h>
#include <qml/bitcoinunits.h>
#include <script/solver.h>
#include <support/allocators/secure.h>
#include <univalue.h>
#include <util/result.h>
#include <util/rbf.h>
#include <util/threadnames.h>
#include <util/translation.h>
#include <wallet/coincontrol.h>
#include <wallet/fees.h>
#include <wallet/scriptpubkeyman.h>
#include <wallet/spend.h>
#include <wallet/types.h>
#include <wallet/wallet.h>

#include <QDateTime>
#include <QMetaObject>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QVariantList>
#include <QVariantMap>

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <tuple>
#include <variant>
#include <vector>

namespace {
constexpr unsigned int DEFAULT_STANDARD_FEE_TARGET{6};
constexpr int FEE_ESTIMATE_DEBOUNCE_MS{250};
constexpr unsigned int FEE_RATE_BASIS_VBYTES{1000};
constexpr std::array<unsigned int, 3> STANDARD_FEE_TARGETS{2, DEFAULT_STANDARD_FEE_TARGET, 10};
constexpr std::array<unsigned int, 7> CUSTOM_FEE_TARGETS{2, 3, 4, 6, 10, 25, 50};
const QRegularExpression CUSTOM_FEE_RATE_PATTERN{QStringLiteral(R"(^(?:[0-9]+(?:\.[0-9]{0,3})?|\.[0-9]{1,3})$)")};

struct ReceiveRequestPaymentScan {
    std::map<Txid, std::map<QString, CAmount>> payments;
    std::map<QString, CAmount> totals;
    std::map<QString, std::set<Txid>> txids_by_address;
    std::set<Txid> unconfirmed_txids;
    std::set<QString> observed_addresses;
    bool receiving_address_paid{false};
};

struct UnconfirmedReceiveRequestPaymentCheck {
    std::set<Txid> inactive;
    std::set<Txid> confirmed;
};

QString GetAddressLabelOnStrand(interfaces::Wallet& wallet, const QString& address)
{
    if (address.isEmpty()) return {};
    const CTxDestination destination = DecodeDestination(address.toStdString());
    if (!IsValidDestination(destination)) return {};
    std::string label;
    if (wallet.getAddress(destination, &label, nullptr) && !label.empty()) {
        return QString::fromStdString(label);
    }
    for (const interfaces::WalletAddress& wallet_address : wallet.getAddresses()) {
        if (wallet_address.dest == destination) {
            return QString::fromStdString(wallet_address.name);
        }
    }
    return {};
}

bool WriteAddressBookLabelOnStrand(interfaces::Wallet& wallet, const QString& address, const QString& label)
{
    if (address.isEmpty()) return false;
    const CTxDestination destination{DecodeDestination(address.toStdString())};
    if (!IsValidDestination(destination)) return false;
    wallet::AddressPurpose purpose{wallet::AddressPurpose::RECEIVE};
    if (!wallet.getAddress(destination, nullptr, &purpose)) return false;
    return wallet.setAddressBook(destination, label.toStdString(), purpose);
}

void SyncAddressBookLabelForRequestOnStrand(
    interfaces::Wallet& wallet,
    const QString& address,
    const QString& note,
    const std::optional<QString>& previous_note)
{
    // Address book labels are private. Never copy public payment metadata
    // into them, or fan a request's note out to other requests on the address.
    const bool note_edited = !previous_note.has_value() || note != *previous_note;
    const QString address_label = GetAddressLabelOnStrand(wallet, address);
    if (note_edited && note != address_label &&
        (!note.isEmpty() || (previous_note && address_label == *previous_note))) {
        WriteAddressBookLabelOnStrand(wallet, address, note);
    }
}

bool TxPaysAddress(const interfaces::WalletTx& tx, const QString& target_address)
{
    if (!tx.tx || target_address.isEmpty()) return false;
    for (size_t i = 0; i < tx.tx->vout.size(); ++i) {
        const auto& output = tx.tx->vout[i];
        if (output.nValue <= 0 || i >= tx.txout_is_mine.size() || !tx.txout_is_mine[i]) continue;
        CTxDestination destination;
        if (!ExtractDestination(output.scriptPubKey, destination)) continue;
        if (QString::fromStdString(EncodeDestination(destination)) == target_address) return true;
    }
    return false;
}

void PersistPaidRequestsOnStrand(interfaces::Wallet& wallet,
                                 std::vector<QmlRecentRequestEntry>& entries,
                                 const std::set<QString>& observed_addresses)
{
    for (auto& entry : entries) {
        if (entry.payment_received) continue;
        const QString addr = QString::fromStdString(entry.recipient.address);
        if (!observed_addresses.contains(addr)) continue;
        entry.payment_received = true;
        const auto destination = DecodeDestination(entry.recipient.address);
        // Keep the in-memory lock even if persistence fails.
        wallet.setAddressReceiveRequest(destination, QString::number(entry.id).toStdString(),
            ReceiveRequestHistoryModel::SerializeEntry(entry));
    }
}

std::map<QString, CAmount> ScanReceiveRequestTransaction(const interfaces::WalletTx& tx,
    interfaces::Wallet& wallet, const QSet<QString>& request_addresses, std::set<QString>& observed, bool& unconfirmed)
{
    std::map<QString, CAmount> received;
    unconfirmed = false;
    if (!tx.tx) return received;
    for (size_t i = 0; i < tx.tx->vout.size(); ++i) {
        const auto& output = tx.tx->vout[i];
        if (output.nValue <= 0 || i >= tx.txout_is_mine.size() || !tx.txout_is_mine[i]) continue;
        CTxDestination destination;
        if (!ExtractDestination(output.scriptPubKey, destination)) continue;
        const QString address = QString::fromStdString(EncodeDestination(destination));
        if (!request_addresses.contains(address)) continue;
        observed.insert(address);
        received[address] += output.nValue;
    }
    if (received.empty()) return received;

    interfaces::WalletTxStatus status{};
    std::vector<std::string> messages;
    std::vector<std::string> payment_requests;
    bool in_mempool{false};
    int num_blocks{0};
    wallet.getWalletTxDetails(tx.tx->GetHash(), status, messages, payment_requests, in_mempool, num_blocks);
    const bool replaced{tx.replaced_by_txid.has_value()};
    // The receiver's wallet has no replacement marker on the original tx.
    // An unconfirmed transaction that left the mempool must not add to the
    // received total, but its address remains locked against reuse.
    if (status.depth_in_main_chain < 0 || status.is_abandoned ||
        (status.depth_in_main_chain == 0 && (!in_mempool || replaced))) received.clear();
    else unconfirmed = status.depth_in_main_chain == 0;
    return received;
}

int FallbackFeeMultiplier(const unsigned int target)
{
    for (size_t i = 0; i < STANDARD_FEE_TARGETS.size(); ++i) {
        if (STANDARD_FEE_TARGETS[i] == target) {
            return static_cast<int>(STANDARD_FEE_TARGETS.size() - i);
        }
    }

    return 1;
}

QString FormatFeeEstimate(CAmount amount)
{
    BitcoinAmount bitcoin_amount;
    bitcoin_amount.setSatoshi(amount);
    return bitcoin_amount.displayWithUnit();
}

bool AmountPlusFeeExceedsBalance(const CAmount amount, const CAmount fee, const CAmount balance)
{
    if (amount > balance) {
        return true;
    }
    return fee > balance - amount;
}

void ClearTransactionInputScripts(CMutableTransaction& tx)
{
    for (CTxIn& input : tx.vin) {
        input.scriptSig.clear();
        input.scriptWitness = {};
    }
}

void ApplySelectedInputsPolicy(wallet::CCoinControl& coin_control, bool avoid_reuse = false)
{
    // Manually selected coins should be the only wallet inputs used.
    coin_control.m_allow_other_inputs = !coin_control.HasSelected();
    if (avoid_reuse) coin_control.m_avoid_address_reuse = true;
}

bool CheckCommittedTxAccepted(interfaces::Wallet& wallet, const Txid& txid)
{
    interfaces::WalletTxStatus status{};
    std::vector<std::string> messages;
    std::vector<std::string> payment_requests;
    bool in_mempool{false};
    int num_blocks{0};
    const auto details = wallet.getWalletTxDetails(txid, status, messages, payment_requests, in_mempool, num_blocks);
    // Unit mocks that do not implement getWalletTxDetails return an empty tx.
    if (!details.tx) return true;
    return status.depth_in_main_chain > 0 || in_mempool;
}

CAmount MinimumCustomFeeRatePerKvB(const WalletSession* session)
{
    return session ? session->minimumRelayFeePerKvB() : DEFAULT_MIN_RELAY_TX_FEE;
}

std::optional<CAmount> ParseCustomFeeRatePerKvB(const QString& custom_fee_rate, CAmount minimum_fee_rate_per_kvb)
{
    const QString trimmed = custom_fee_rate.trimmed();
    if (trimmed.isEmpty() || !CUSTOM_FEE_RATE_PATTERN.match(trimmed).hasMatch()) {
        return std::nullopt;
    }

    const QStringList parts = trimmed.split('.');
    bool whole_ok{false};
    const CAmount whole_part{parts.at(0).isEmpty() ? (whole_ok = true, CAmount{0}) : parts.at(0).toLongLong(&whole_ok)};
    if (!whole_ok || whole_part < 0) {
        return std::nullopt;
    }

    QString fractional_part = parts.size() == 2 ? parts.at(1) : QString{};
    while (fractional_part.size() < 3) {
        fractional_part += QLatin1Char{'0'};
    }

    bool fractional_ok{false};
    const CAmount fractional_value{
        fractional_part.isEmpty() ? 0 : fractional_part.toLongLong(&fractional_ok)};
    if (!fractional_part.isEmpty() && (!fractional_ok || fractional_value < 0)) {
        return std::nullopt;
    }

    if (whole_part > (MAX_MONEY - fractional_value) / FEE_RATE_BASIS_VBYTES) {
        return std::nullopt;
    }
    const CAmount fee_rate_per_kvb = (whole_part * FEE_RATE_BASIS_VBYTES) + fractional_value;
    if (fee_rate_per_kvb < minimum_fee_rate_per_kvb || !MoneyRange(fee_rate_per_kvb)) {
        return std::nullopt;
    }

    return fee_rate_per_kvb;
}

std::optional<CTxDestination> PreviewChangeDestination(const OutputType change_type)
{
    const uint160 dummy_key_hash{};
    switch (change_type) {
    case OutputType::BECH32M:
        return WitnessV1Taproot{XOnlyPubKey::NUMS_H};
    case OutputType::BECH32:
        return WitnessV0KeyHash{dummy_key_hash};
    case OutputType::P2SH_SEGWIT:
        return ScriptHash{GetScriptForDestination(WitnessV0KeyHash{dummy_key_hash})};
    case OutputType::LEGACY:
        return PKHash{dummy_key_hash};
    case OutputType::UNKNOWN:
        return std::nullopt;
    }
    return std::nullopt;
}

void ApplyPreviewChangeDestination(wallet::CCoinControl& coin_control, const OutputType change_type)
{
    if (const auto destination = PreviewChangeDestination(change_type)) {
        coin_control.destChange = *destination;
    }
}

void ApplyRegtestStaticFeeOverride(wallet::CCoinControl& coin_control)
{
    if (Params().GetChainType() != ChainType::REGTEST) {
        return;
    }

    // Regtest commonly runs without fee estimation, so use a fixed static fee
    // rate instead of target-based estimation.
    coin_control.m_confirm_target.reset();
    coin_control.m_feerate = CFeeRate{wallet::DEFAULT_TRANSACTION_MINFEE};
}

// Use the same available input set for automatic sendall and sweep detection.
// Clear manual selections because AvailableCoins otherwise omits those outputs.
std::vector<wallet::COutput> AvailableSendAllCoins(const wallet::CWallet& wallet, wallet::CCoinControl control)
    EXCLUSIVE_LOCKS_REQUIRED(wallet.cs_wallet)
{
    control.UnSelectAll();
    wallet::CoinFilterParams filter;
    filter.min_amount = 0;
    filter.skip_locked = true;
    return wallet::AvailableCoins(wallet, &control, std::nullopt, filter).All();
}

bool TransactionSweepsAvailableFunds(interfaces::Wallet& wallet_interface, const CTransaction& tx, const wallet::CCoinControl& control)
{
    auto* wallet = wallet_interface.wallet();
    if (!wallet) return false;
    LOCK(wallet->cs_wallet);
    // Selecting every coin is not a sweep if funds return to the wallet.
    for (const auto& output : tx.vout) {
        if (wallet->IsMine(output)) return false;
    }
    const auto available = AvailableSendAllCoins(*wallet, control);
    return !available.empty() && std::all_of(available.begin(), available.end(), [&tx](const auto& coin) {
        return std::any_of(tx.vin.begin(), tx.vin.end(), [&coin](const auto& input) {
            return input.prevout == coin.outpoint;
        });
    });
}

// Build the no-change transaction using the same rules as Core's sendall RPC.
// Calling the RPC itself would also sign (including invoking external signers),
// which must not happen while the user is editing the form or previewing fees.
util::Result<wallet::CreatedTransactionResult> CreateSendAllTransaction(
    interfaces::Wallet& wallet_interface,
    const std::vector<wallet::CRecipient>& recipients,
    const wallet::CCoinControl& control, int remainder_index, bool sign)
{
    auto* wallet = wallet_interface.wallet();
    if (!wallet || remainder_index < 0 || static_cast<size_t>(remainder_index) >= recipients.size()) {
        return util::Error{Untranslated("Unable to prepare a send-all transaction.")};
    }
    LOCK(wallet->cs_wallet);
    const wallet::MinimumFeeRateResult min_fee_rate_result{wallet::GetMinimumFeeRate(*wallet, control)};
    if (control.m_feerate && min_fee_rate_result.fee_rate > *control.m_feerate) {
        return util::Error{Untranslated("Fee rate is below the minimum fee rate.")};
    }
    if (min_fee_rate_result.fee_reason == FeeReason::FALLBACK && !wallet->m_allow_fallback_fee) {
        return util::Error{Untranslated("Fee estimation failed. Fallbackfee is disabled.")};
    }
    // Explicit selections restrict sendall; otherwise use all available coins
    // without changing the form's coin-control selection.
    auto inputs = control.ListSelected();
    if (inputs.empty()) {
        for (const auto& coin : AvailableSendAllCoins(*wallet, control)) {
            inputs.push_back(coin.outpoint);
        }
    }
    if (inputs.empty()) return util::Error{Untranslated("No available inputs to use maximum.")};
    CMutableTransaction tx;
    tx.version = control.m_version;
    CAmount total{0};
    for (const auto& input : inputs) {
        const auto* source = wallet->GetWalletTx(input.hash);
        if (!source || input.n >= source->GetTx()->vout.size() || wallet->IsSpent(input)
            || !wallet->IsMine(source->GetTx()->vout[input.n])) {
            return util::Error{Untranslated("A selected input is no longer available.")};
        }
        if (wallet->GetTxDepthInMainChain(*source) == 0 && source->GetTx()->version == TRUC_VERSION) {
            return util::Error{Untranslated("Cannot spend an unconfirmed version 3 input in this transaction.")};
        }
        total += source->GetTx()->vout[input.n].nValue;
        const uint32_t sequence = wallet->m_signal_rbf ? MAX_BIP125_RBF_SEQUENCE : CTxIn::MAX_SEQUENCE_NONFINAL;
        tx.vin.emplace_back(input, CScript{}, sequence);
    }
    CAmount fixed_amount{0};
    std::set<CTxDestination> destinations;
    for (size_t i = 0; i < recipients.size(); ++i) {
        const auto& recipient = recipients[i];
        if (!destinations.insert(recipient.dest).second) {
            return util::Error{Untranslated("Each recipient must have a different address when using maximum.")};
        }
        const CAmount amount = static_cast<int>(i) == remainder_index ? 0 : recipient.nAmount;
        fixed_amount += amount;
        tx.vout.emplace_back(amount, GetScriptForDestination(recipient.dest));
    }
    const auto size = wallet::CalculateMaximumSignedTxSize(CTransaction(tx), wallet);
    if (size.vsize < 0) return util::Error{Untranslated("Unable to determine the transaction size.")};
    if (size.weight > MAX_STANDARD_TX_WEIGHT) return util::Error{Untranslated("Transaction too large.")};
    const CAmount fee = min_fee_rate_result.fee_rate.GetFee(size.vsize)
        + wallet->chain().calculateCombinedBumpFee(inputs, min_fee_rate_result.fee_rate).value_or(0);
    if (fee > wallet->m_max_tx_fee) return util::Error{Untranslated("Transaction fee exceeds the maximum configured fee.")};
    if (fee > wallet->m_max_tx_fee_rate.GetFee(size.vsize)) {
        return util::Error{Untranslated("Transaction fee rate exceeds the maximum configured fee rate.")};
    }
    if (total <= fee || fixed_amount > total - fee) {
        return util::Error{Untranslated("Selected inputs do not cover the amount plus fee")};
    }
    tx.vout[remainder_index].nValue = total - fee - fixed_amount;
    for (const auto& output : tx.vout) {
        if (IsDust(output, wallet->chain().relayDustFee())) {
            return util::Error{Untranslated("The amount after fees is below the dust threshold.")};
        }
    }
    FastRandomContext rng;
    wallet::DiscourageFeeSniping(tx, rng, wallet->chain(), wallet->GetLastBlockHash(), wallet->GetLastBlockHeight());
    if (sign && !wallet->SignTransaction(tx)) return util::Error{Untranslated("Signing transaction failed.")};
    return wallet::CreatedTransactionResult{MakeTransactionRef(std::move(tx)), fee, std::nullopt, min_fee_rate_result.fee_reason};
}

// A failed fixed-amount preview can still report the fee needed to spend
// selected inputs when even a transaction without change is unaffordable.
std::optional<SendFeePreview> EstimateInsufficientSelectedInputsFee(
    interfaces::Wallet& wallet_interface, const std::vector<wallet::CRecipient>& recipients,
    const wallet::CCoinControl& control)
{
    auto* wallet = wallet_interface.wallet();
    if (!wallet || !control.HasSelected() || control.m_allow_other_inputs) return std::nullopt;

    LOCK(wallet->cs_wallet);
    const wallet::MinimumFeeRateResult min_fee_rate_result{wallet::GetMinimumFeeRate(*wallet, control)};
    if (min_fee_rate_result.fee_rate.GetFeePerK() <= 0
        || (control.m_feerate && min_fee_rate_result.fee_rate > *control.m_feerate)
        || (min_fee_rate_result.fee_reason == FeeReason::FALLBACK && !wallet->m_allow_fallback_fee)) {
        return std::nullopt;
    }

    CMutableTransaction tx;
    tx.version = control.m_version;
    CAmount input_amount{0};
    const auto inputs = control.ListSelected();
    for (const auto& input : inputs) {
        const auto* source = wallet->GetWalletTx(input.hash);
        if (!source || input.n >= source->GetTx()->vout.size() || wallet->IsSpent(input)
            || !wallet->IsMine(source->GetTx()->vout[input.n])) {
            return std::nullopt;
        }
        input_amount += source->GetTx()->vout[input.n].nValue;
        tx.vin.emplace_back(input);
    }

    CAmount send_amount{0};
    for (const auto& recipient : recipients) {
        send_amount += recipient.nAmount;
        tx.vout.emplace_back(recipient.nAmount, GetScriptForDestination(recipient.dest));
    }
    const auto size = wallet::CalculateMaximumSignedTxSize(CTransaction(tx), wallet, &control);
    if (size.vsize < 0) return std::nullopt;
    const CAmount fee = min_fee_rate_result.fee_rate.GetFee(size.vsize)
        + wallet->chain().calculateCombinedBumpFee(inputs, min_fee_rate_result.fee_rate).value_or(0);
    if (!AmountPlusFeeExceedsBalance(send_amount, fee, input_amount)) return std::nullopt;
    return SendFeePreview{fee, static_cast<int>(inputs.size()), min_fee_rate_result.fee_rate.GetFeePerK(), std::nullopt, false};
}

std::optional<SendFeePreview> TryPreviewFee(interfaces::Wallet& wallet,
                                     const std::vector<wallet::CRecipient>& recipients,
                                     const wallet::CCoinControl& coin_control, int remainder_index = -1)
{
    const auto result = remainder_index >= 0
        ? CreateSendAllTransaction(wallet, recipients, coin_control, remainder_index, /*sign=*/false)
        : wallet.createTransaction(recipients, coin_control, /*sign=*/false, /*change_pos=*/std::nullopt);
    if (!result) {
        return remainder_index < 0
            ? EstimateInsufficientSelectedInputsFee(wallet, recipients, coin_control)
            : std::nullopt;
    }

    const CAmount rate = coin_control.m_feerate
        ? coin_control.m_feerate->GetFeePerK()
        : wallet.getMinimumFee(FEE_RATE_BASIS_VBYTES, coin_control, nullptr, nullptr);
    return SendFeePreview{result->fee, result->tx ? static_cast<int>(result->tx->vin.size()) : 0, rate,
        remainder_index >= 0 ? std::make_optional(result->tx->vout[remainder_index].nValue) : std::nullopt,
        result->tx && !result->change_pos && TransactionSweepsAvailableFunds(wallet, *result->tx, coin_control)};
}

std::optional<SendFeePreview> EstimatePreviewFee(interfaces::Wallet& wallet,
                                          const std::vector<wallet::CRecipient>& recipients,
                                          const wallet::CCoinControl& base_coin_control,
                                          const OutputType preview_change_type,
                                          const unsigned int target, int remainder_index = -1)
{
    wallet::CCoinControl coin_control{base_coin_control};
    ApplySelectedInputsPolicy(coin_control);
    coin_control.m_feerate.reset();
    coin_control.m_confirm_target = target;
    ApplyPreviewChangeDestination(coin_control, preview_change_type);
    ApplyRegtestStaticFeeOverride(coin_control);

    if (const auto fee = TryPreviewFee(wallet, recipients, coin_control, remainder_index)) {
        return fee;
    }

    // A maximum amount must use the same fee policy as final construction.
    // Do not fill an amount using a made-up rate if sendall cannot be estimated.
    if (remainder_index >= 0 || Params().GetChainType() == ChainType::REGTEST) {
        return std::nullopt;
    }

    const CAmount required_fee_per_k = wallet.getRequiredFee(FEE_RATE_BASIS_VBYTES);
    if (required_fee_per_k <= 0) {
        return std::nullopt;
    }

    wallet::CCoinControl fallback_coin_control{coin_control};
    fallback_coin_control.m_confirm_target.reset();
    // Keep fallback previews distinct across presets even when the backend can
    // only provide a minimum required feerate.
    fallback_coin_control.m_feerate = CFeeRate{required_fee_per_k * FallbackFeeMultiplier(target)};

    if (const auto fee = TryPreviewFee(wallet, recipients, fallback_coin_control, remainder_index)) {
        return fee;
    }

    return std::nullopt;
}

std::optional<SendFeePreview> EstimateCustomPreviewFee(interfaces::Wallet& wallet,
                                                const std::vector<wallet::CRecipient>& recipients,
                                                const wallet::CCoinControl& base_coin_control,
                                                const OutputType preview_change_type,
                                                const CAmount fee_rate_per_kvb, int remainder_index = -1)
{
    wallet::CCoinControl coin_control{base_coin_control};
    ApplySelectedInputsPolicy(coin_control);
    coin_control.m_confirm_target.reset();
    coin_control.m_feerate = CFeeRate{fee_rate_per_kvb};
    // An explicit custom rate may be below the wallet's automatic minimum.
    coin_control.fOverrideFeeRate = true;
    ApplyPreviewChangeDestination(coin_control, preview_change_type);

    if (const auto fee = TryPreviewFee(wallet, recipients, coin_control, remainder_index)) {
        return fee;
    }

    return std::nullopt;
}

std::optional<std::vector<wallet::CRecipient>> BuildRecipients(const SendRecipientsListModel& recipients, const SendRecipient* maximum_recipient = nullptr)
{
    std::vector<wallet::CRecipient> vec_send;
    vec_send.reserve(recipients.recipients().size());

    for (auto* recipient : recipients.recipients()) {
        if (recipient == nullptr || (recipient != maximum_recipient && !recipient->isValid())) {
            return std::nullopt;
        }

        const CTxDestination destination = DecodeDestination(recipient->address()->address().toStdString());
        if (!IsValidDestination(destination)) {
            return std::nullopt;
        }

        vec_send.push_back({destination, recipient->cAmount(), false});
    }

    if (vec_send.empty()) {
        return std::nullopt;
    }

    return vec_send;
}

bool WalletUsesMultiKeyDescriptor(const wallet::CWallet& wallet)
{
    for (const auto* spk_man : wallet.GetActiveScriptPubKeyMans()) {
        const auto* descriptor_spk_man = dynamic_cast<const wallet::DescriptorScriptPubKeyMan*>(spk_man);
        if (!descriptor_spk_man) {
            continue;
        }

        std::string descriptor;
        if (descriptor_spk_man->GetDescriptorString(descriptor, /*priv=*/false) &&
            descriptor.find("multi(") != std::string::npos) {
            return true;
        }
    }

    return false;
}

QString LocalizedString(const bilingual_str& value)
{
    return QString::fromStdString(value.translated.empty() ? value.original : value.translated);
}

QString OutputTypeId(OutputType type)
{
    return QString::fromStdString(FormatOutputType(type));
}

QString OutputTypeIdFromDestination(const CTxDestination& destination)
{
    if (std::get_if<PKHash>(&destination)) return OutputTypeId(OutputType::LEGACY);
    if (std::get_if<ScriptHash>(&destination)) return OutputTypeId(OutputType::P2SH_SEGWIT);
    if (std::get_if<WitnessV0KeyHash>(&destination) || std::get_if<WitnessV0ScriptHash>(&destination)) return OutputTypeId(OutputType::BECH32);
    if (std::get_if<WitnessV1Taproot>(&destination)) return OutputTypeId(OutputType::BECH32M);
    return {};
}

QString OutputTypeLabel(OutputType type)
{
    switch (type) {
    case OutputType::BECH32M:
        return QObject::tr("Bech32m (Taproot)");
    case OutputType::BECH32:
        return QObject::tr("Bech32 (SegWit)");
    case OutputType::P2SH_SEGWIT:
        return QObject::tr("Base58 (P2SH-SegWit)");
    case OutputType::LEGACY:
        return QObject::tr("Base58 (Legacy)");
    case OutputType::UNKNOWN:
        return {};
    }
    return {};
}

QString OutputTypeDescription(OutputType type)
{
    switch (type) {
    case OutputType::BECH32M:
        return QObject::tr("Lower fees · Better privacy");
    case OutputType::BECH32:
        return QObject::tr("Lower fees · Widely supported");
    case OutputType::P2SH_SEGWIT:
        return QObject::tr("Higher fees · Backward compatible");
    case OutputType::LEGACY:
        return QObject::tr("Higher fees · Not recommended");
    case OutputType::UNKNOWN:
        return {};
    }
    return {};
}

void SaveSentRecipientLabelsOnStrand(interfaces::Wallet& wallet, const QMap<QString, QString>& recipient_labels)
{
    // Activity resolves outgoing notes through the address book, as the Qt
    // wallet does. Persist only user-provided notes after the transaction is
    // committed; do not relabel payment requests or write generated headings.
    for (auto it = recipient_labels.cbegin(); it != recipient_labels.cend(); ++it) {
        const CTxDestination destination{DecodeDestination(it.key().toStdString())};
        if (!IsValidDestination(destination)) continue;
        std::string old_label;
        const bool exists = wallet.getAddress(destination, &old_label, nullptr);
        const std::string label{it.value().toStdString()};
        if (exists && old_label == label) continue;
        // Preserve an existing address's purpose, including owned recipients.
        wallet.setAddressBook(destination, label,
            exists ? std::nullopt : std::optional{wallet::AddressPurpose::SEND});
    }
}

QVariantMap BuildRawTransactionFlowOnStrand(
    interfaces::Wallet& wallet,
    const CTransactionRef& tx,
    const PartiallySignedTransaction* psbt,
    const QSet<QString>& reviewed_recipients)
{
    if (!tx) return {};
    interfaces::WalletTx preview{};
    preview.tx = tx;
    preview.debit = 0;
    std::vector<std::optional<CTxOut>> prevouts;
    prevouts.reserve(tx->vin.size());
    for (size_t i = 0; i < tx->vin.size(); ++i) {
        const auto& input = tx->vin[i];
        preview.txin_is_mine.push_back(wallet.txinIsMine(input));
        preview.debit += wallet.getDebit(input);
        const auto parent = wallet.getTx(input.prevout.hash);
        if (parent && input.prevout.n < parent->vout.size()) {
            prevouts.emplace_back(parent->vout[input.prevout.n]);
        } else if (psbt && i < psbt->inputs.size()
                   && !psbt->inputs[i].witness_utxo.IsNull()) {
            prevouts.emplace_back(psbt->inputs[i].witness_utxo);
        } else if (psbt && i < psbt->inputs.size()
                   && psbt->inputs[i].non_witness_utxo
                   && input.prevout.n < psbt->inputs[i].non_witness_utxo->vout.size()) {
            prevouts.emplace_back(psbt->inputs[i].non_witness_utxo->vout[input.prevout.n]);
        } else {
            prevouts.emplace_back(std::nullopt);
        }
    }
    for (const auto& output : tx->vout) {
        const bool owned = wallet.txoutIsMine(output);
        preview.txout_is_mine.push_back(owned);
        CTxDestination destination;
        const QString address = ExtractDestination(output.scriptPubKey, destination)
            ? QString::fromStdString(EncodeDestination(destination)) : QString{};
        const bool reviewed_recipient = reviewed_recipients.contains(address);
        preview.txout_is_change.push_back(owned && !reviewed_recipient);
    }
    QVariantMap flow = BuildTransactionFlow(preview, prevouts);
    if (flow.isEmpty()) return flow;
    QVariantList inputs = flow.value(QStringLiteral("inputs")).toList();
    for (QVariant& value : inputs) {
        QVariantMap entry = value.toMap();
        if (entry.value(QStringLiteral("ownership")).toString() == QStringLiteral("wallet")) {
            const QString label = GetAddressLabelOnStrand(wallet, entry.value(QStringLiteral("address")).toString());
            if (!label.isEmpty()) entry.insert(QStringLiteral("label"), label);
        }
        value = entry;
    }
    flow.insert(QStringLiteral("inputs"), inputs);
    return flow;
}

} // namespace

WalletQmlModel::WalletQmlModel(std::shared_ptr<WalletSession> session, QObject* parent)
    : QObject(parent)
    , m_session(std::move(session))
    , m_node_session(m_session ? m_session->nodeSession() : nullptr)
{
    m_receive_requests = new ReceiveRequestHistoryModel(this);
    m_receive_payment_poll_timer.setInterval(1000);
    connect(&m_receive_payment_poll_timer, &QTimer::timeout, this, &WalletQmlModel::pollUnconfirmedReceiveRequestPayments);
    initializeBackend();
    if (m_session) {
        reloadReceiveRequests();
    }
    m_address_list_model = new AddressListModel(this);
    m_security_model = new WalletSecurityModel(m_session, this);
    connect(m_security_model, &WalletSecurityModel::securityStateChanged, this, &WalletQmlModel::securityStateChanged);
    connect(m_security_model, &WalletSecurityModel::errorChanged, this, [this] {
        if (!m_security_model->error().isEmpty()) setSettingsError(m_security_model->error());
    });
    m_backup_model = new WalletBackupModel(m_session, this);
    connect(m_backup_model, &WalletBackupModel::errorChanged, this, [this] {
        if (!m_backup_model->error().isEmpty()) setSettingsError(m_backup_model->error());
    });
    m_bump_transaction_model = new BumpTransactionModel(m_session, this);
    m_bump_transaction_model->setSecurityStateChangedFn([this]() { refreshSecurityState(); });
    m_coins_list_model = new CoinsListModel(this);
    m_send_recipients = new SendRecipientsListModel(this);
    connect(m_send_recipients, &SendRecipientsListModel::totalAmountChanged,
            this, &WalletQmlModel::sendAmountExhaustsBalanceChanged);
    connect(m_send_recipients, &SendRecipientsListModel::validationChanged,
            this, &WalletQmlModel::sendAmountExhaustsBalanceChanged);
    m_sign_verify_message_model = new SignVerifyMessageModel(m_session, this);
    m_sign_verify_message_model->setSecurityStateChangedFn([this]() { refreshSecurityState(); });
    m_current_payment_request = new PaymentRequest(this);
    m_receiving_address = new PaymentRequest(this);
    m_detail_payment_request = new PaymentRequest(this);
    m_imported_psbt_model = new PsbtQmlModel(m_session, m_node_session, this);
    initializeFeeEstimator();
    if (m_session) {
        refreshSecurityState();
        subscribeToWalletSignals();
    }
}

WalletQmlModel::WalletQmlModel(QObject* parent)
    : WalletQmlModel(std::shared_ptr<WalletSession>{}, parent)
{
}

WalletQmlModel::~WalletQmlModel()
{
    beginShutdown();
    if (m_fee_estimation_timer) {
        m_fee_estimation_timer->stop();
    }
    delete m_transaction_activity_model;
    delete m_address_list_model;
    delete m_coins_list_model;
    delete m_send_recipients;
    delete m_sign_verify_message_model;
    delete m_current_payment_request;
    delete m_detail_payment_request;
    delete m_receive_requests;
    delete m_imported_psbt_model;
    if (m_current_transaction) {
        delete m_current_transaction;
    }
}

TransactionActivityModel* WalletQmlModel::transactionActivityModel()
{
    // Instantiate when the activity screen first asks for it.
    if (!m_transaction_activity_model) m_transaction_activity_model = new TransactionActivityModel(this);
    return m_transaction_activity_model;
}

void WalletQmlModel::setNodeSession(NodeSession* node_session)
{
    m_node_session = node_session;
    if (m_node_session && m_session) {
        const QPointer<WalletQmlModel> guard{this};
        m_node_session->postNode([guard](interfaces::Node& node) {
            const CFeeRate fee = node.getDustRelayFee();
            guithread::PostToGui([guard, fee] {
                if (guard) guard->m_dust_relay_fee = fee;
            });
        });
    }
    if (m_imported_psbt_model) {
        m_imported_psbt_model->setNodeSession(m_node_session);
    }
}

void WalletQmlModel::initializeBackend()
{
    if (m_session) {
        m_dust_relay_fee = m_session->dustRelayFee();
        m_cached_balance = m_session->initialBalance();
        m_cached_available_balance = m_session->initialAvailableBalance();
        m_saved_receive_address_type = m_session->savedReceiveAddressType();
        m_balance_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(), execution::SingleFlightPolicy::Coalesce);
        m_fee_estimate_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(), execution::SingleFlightPolicy::CancelPrevious);
        m_external_signer_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(), execution::SingleFlightPolicy::RejectIfBusy);
        m_receive_reload_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(), execution::SingleFlightPolicy::Coalesce);
        m_send_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(), execution::SingleFlightPolicy::RejectIfBusy);
        m_psbt_save_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(), execution::SingleFlightPolicy::RejectIfBusy);
        if (auto* prefs = m_session->preferences()) {
            const QString key = persistedReceiveAddressTypeKey();
            const QPointer<WalletQmlModel> guard{this};
            prefs->post([key, guard](QSettings& settings) {
                const QString saved = settings.value(key).toString();
                guithread::PostToGui([guard, saved] {
                    if (guard && guard->m_persisted_receive_address.isEmpty()) {
                        guard->m_persisted_receive_address = saved;
                    }
                });
            });
        }
    }
}

void WalletQmlModel::savePersistedReceiveAddress(const QString& address)
{
    m_persisted_receive_address = address;
    if (!m_session || !m_session->preferences()) return;
    const QString key = persistedReceiveAddressTypeKey();
    m_session->preferences()->post([key, address](QSettings& settings) {
        if (address.isEmpty()) settings.remove(key);
        else settings.setValue(key, address);
        settings.sync();
    });
}

void WalletQmlModel::refreshBalance()
{
    if (m_stopping || !m_session || !m_balance_task) return;
    const bool has_selected = m_coin_control.HasSelected();
    const bool avoid_reuse = m_session->avoidReuse();
    wallet::CCoinControl selected_control{m_coin_control};
    ApplySelectedInputsPolicy(selected_control, avoid_reuse);
    const quint64 selected_revision = m_selected_balance_revision;

    struct BalanceSnapshot {
        CAmount balance{0};
        CAmount available_balance{0};
        std::optional<CAmount> selected_available_balance;
    };

    m_session->run(*m_balance_task, [has_selected, selected_control](interfaces::Wallet& wallet) -> BalanceSnapshot {
        BalanceSnapshot snap;
        snap.balance = wallet.getBalance();
        snap.available_balance = wallet.getAvailableBalance(wallet::CCoinControl{});
        if (has_selected) {
            snap.selected_available_balance = wallet.getAvailableBalance(selected_control);
        }
        return snap;
    }, [this, selected_revision](BalanceSnapshot snap) {
        if (m_stopping) return;
        const bool balances_changed = (m_cached_balance != snap.balance || m_cached_available_balance != snap.available_balance);
        bool selected_changed{false};
        if (selected_revision == m_selected_balance_revision && snap.selected_available_balance.has_value()) {
            selected_changed = (m_cached_selected_available_balance != snap.selected_available_balance);
            m_cached_selected_available_balance = snap.selected_available_balance;
        }
        if (balances_changed) {
            m_cached_balance = snap.balance;
            m_cached_available_balance = snap.available_balance;
            Q_EMIT balanceChanged();
        }
        if (balances_changed || selected_changed) {
            Q_EMIT sendAmountExhaustsBalanceChanged();
            if (m_maximum_recipient && m_maximum_recipient->address()->address().isEmpty()) {
                CAmount remainder = availableBalanceForCurrentControl();
                for (const auto* recipient : m_send_recipients->recipients()) {
                    if (recipient != m_maximum_recipient) remainder -= recipient->cAmount();
                }
                QScopedValueRollback<bool> updating{m_updating_maximum, true};
                m_maximum_recipient->amount()->setSatoshi(std::max(CAmount{0}, remainder));
            }
        }
    });
}

void WalletQmlModel::refreshSelectedBalance()
{
    if (m_stopping || !m_session) return;
    const quint64 revision = ++m_selected_balance_revision;
    const bool has_selected = m_coin_control.HasSelected();
    wallet::CCoinControl coin_control{m_coin_control};
    ApplySelectedInputsPolicy(coin_control, m_session->avoidReuse());
    if (!has_selected) {
        m_cached_selected_available_balance.reset();
    }
    const QPointer<WalletQmlModel> guard{this};
    m_session->postCore([guard, revision, has_selected, coin_control](interfaces::Wallet& wallet) {
        const CAmount available = wallet.getAvailableBalance(coin_control);
        guithread::PostToGui([guard, revision, has_selected, available] {
            if (!guard || guard->m_stopping || revision != guard->m_selected_balance_revision) return;
            bool changed{false};
            if (has_selected) {
                changed = (guard->m_cached_selected_available_balance != available);
                guard->m_cached_selected_available_balance = available;
            } else {
                changed = (guard->m_cached_available_balance != available);
                guard->m_cached_available_balance = available;
            }
            if (changed) {
                Q_EMIT guard->sendAmountExhaustsBalanceChanged();
                if (guard->m_maximum_recipient && guard->m_maximum_recipient->address()->address().isEmpty()) {
                    CAmount remainder = available;
                    for (const auto* recipient : guard->m_send_recipients->recipients()) {
                        if (recipient != guard->m_maximum_recipient) remainder -= recipient->cAmount();
                    }
                    QScopedValueRollback<bool> updating{guard->m_updating_maximum, true};
                    guard->m_maximum_recipient->amount()->setSatoshi(std::max(CAmount{0}, remainder));
                }
            }
        });
    });
}

CAmount WalletQmlModel::availableBalanceForCurrentControl() const
{
    if (!m_coin_control.HasSelected()) {
        return m_cached_available_balance;
    }
    if (m_cached_selected_available_balance.has_value()) {
        return *m_cached_selected_available_balance;
    }
    return m_coins_list_model ? m_coins_list_model->totalSelectedSatoshi() : 0;
}

void WalletQmlModel::beginShutdown(bool remove_wallet)
{
    if (m_stopping) return;
    m_stopping = true;
    const bool was_available{available()};
    m_unload_requested->store(true);
    if (was_available) Q_EMIT availableChanged();
    m_receive_payment_poll_timer.stop();
    if (m_transaction_activity_model) m_transaction_activity_model->stop();
    if (m_address_list_model) m_address_list_model->stop();
    if (m_coins_list_model) m_coins_list_model->stop();
    if (m_fee_estimation_timer) m_fee_estimation_timer->stop();
    if (m_balance_task) m_balance_task->stop();
    if (m_fee_estimate_task) m_fee_estimate_task->stop();
    if (m_external_signer_task) m_external_signer_task->stop();
    if (m_receive_reload_task) m_receive_reload_task->stop();
    if (m_send_task) m_send_task->stop();
    if (m_psbt_save_task) m_psbt_save_task->stop();
    if (m_bump_transaction_model) m_bump_transaction_model->detachWallet();
    if (m_security_model) m_security_model->stop();
    if (m_backup_model) m_backup_model->stop();
    if (m_imported_psbt_model) m_imported_psbt_model->detachWallet();
    m_sign_verify_message_model->detachWallet();
    m_sign_verify_message_model->setSecurityStateChangedFn({});
    if (m_session) {
        auto session = m_session;
        const QPointer<WalletQmlModel> guard{this};
        session->close(remove_wallet, [guard] {
            if (guard) Q_EMIT guard->shutdownFinished();
        });
    } else {
        const QPointer<WalletQmlModel> guard{this};
        guithread::PostToGui([guard] {
            if (guard) Q_EMIT guard->shutdownFinished();
        });
    }
}

void WalletQmlModel::initializeFeeEstimator()
{
    m_fee_estimation_timer = new QTimer(this);
    m_fee_estimation_timer->setSingleShot(true);
    m_fee_estimation_timer->setInterval(FEE_ESTIMATE_DEBOUNCE_MS);
    connect(m_fee_estimation_timer, &QTimer::timeout, this, &WalletQmlModel::requestFeeEstimatesNow);
}

QString WalletQmlModel::balance() const
{
    if (!m_session) {
        return "0";
    }
    return QmlBitcoinUnits::formatForDisplay(QmlBitcoinUnits::fromDisplayUnit(m_display_unit), m_cached_balance);
}

qint64 WalletQmlModel::balanceSatoshi() const
{
    if (!m_session) {
        return 0;
    }
    return m_cached_balance;
}

QString WalletQmlModel::estimatedFee() const
{
    if (m_custom_fee_enabled) {
        return customFeeRateValid() && m_custom_fee_estimate.has_value()
            ? FormatFeeEstimate(m_custom_fee_estimate->fee)
            : QString{};
    }
    return estimatedFeeForTarget(feeTargetBlocks());
}

std::optional<SendFeePreview> WalletQmlModel::selectedFeePreview() const
{
    if (m_custom_fee_enabled) return customFeeRateValid() ? m_custom_fee_estimate : std::nullopt;
    const auto it = m_fee_estimates.constFind(feeTargetBlocks());
    return it == m_fee_estimates.constEnd() ? std::nullopt : std::make_optional(it.value());
}

std::optional<CAmount> WalletQmlModel::selectedFeeEstimate() const
{
    const auto preview = selectedFeePreview();
    return preview ? std::make_optional(preview->fee) : std::nullopt;
}

qint64 WalletQmlModel::estimatedFeeSatoshi() const
{
    return selectedFeeEstimate().value_or(-1);
}

QString WalletQmlModel::estimatedFeeRate() const
{
    const auto preview = selectedFeePreview();
    return preview && preview->rate_per_kvb > 0
        ? QString::number(preview->rate_per_kvb / 1000.0, 'f', 3).remove(QRegularExpression("0+$")).remove(QRegularExpression("\\.$"))
        : QString{};
}

int WalletQmlModel::estimatedInputCount() const
{
    const auto preview = selectedFeePreview();
    return preview ? preview->inputs : 0;
}

qint64 WalletQmlModel::sendTotalSatoshi() const
{
    if (!m_send_recipients) return 0;
    const auto fee = selectedFeeEstimate();
    return m_send_recipients->totalAmountSatoshi()
        + (fee ? *fee : 0);
}

qint64 WalletQmlModel::availableSendBalanceSatoshi() const
{
    return m_session ? m_cached_available_balance : 0;
}

bool WalletQmlModel::sendDraftSweepsWallet() const
{
    const auto preview = selectedFeePreview();
    return preview && preview->sweeps_wallet;
}

void WalletQmlModel::useMaximum()
{
    if (!m_session || !m_send_recipients || !m_send_recipients->currentRecipient()) return;
    setMaximumRecipient(m_send_recipients->currentRecipient());
    refreshBalance();
    scheduleFeeEstimates();
}

void WalletQmlModel::setMaximumRecipient(SendRecipient* recipient)
{
    if (m_maximum_recipient == recipient) return;
    QObject::disconnect(m_maximum_amount_connection);
    QObject::disconnect(m_maximum_recipient_destroyed_connection);
    m_maximum_recipient = recipient;
    if (recipient) {
        m_maximum_amount_connection = connect(recipient->amount(), &BitcoinAmount::amountChanged, this, [this] {
            // Editing the prefilled amount switches back to a fixed-amount payment.
            if (!m_updating_maximum) setMaximumRecipient(nullptr);
        });
        m_maximum_recipient_destroyed_connection = connect(recipient, &QObject::destroyed, this, [this] {
            m_maximum_recipient.clear();
            Q_EMIT maximumRecipientChanged();
        });
    }
    Q_EMIT maximumRecipientChanged();
}

void WalletQmlModel::updateMaximumAmount()
{
    const auto preview = selectedFeePreview();
    if (!m_maximum_recipient || !preview || !preview->maximum_amount) return;
    QScopedValueRollback<bool> updating{m_updating_maximum, true};
    m_maximum_recipient->amount()->setSatoshi(*preview->maximum_amount);
}

void WalletQmlModel::setCustomFeeTarget(unsigned int target)
{
    if (!m_session || target < 1 || target > 1008) return;
    wallet::CCoinControl control{m_coin_control};
    control.m_feerate.reset();
    control.m_confirm_target = target;
    ApplyRegtestStaticFeeOverride(control);
    setCustomFeeEnabled(true);
    // Explicit slider selection takes precedence over an inferred target when
    // several targets currently have the same estimated fee rate.
    setFeeTargetBlocks(target);
    if (control.m_feerate) {
        const CAmount rate = control.m_feerate->GetFeePerK();
        ++m_custom_fee_lookup_id;
        const bool was_valid = customFeeRateValid();
        const QString formatted = rate > 0 ? QString::number(rate / 1000.0, 'f', 3) : QString{};
        if (m_custom_fee_rate != formatted) {
            m_custom_fee_rate = formatted;
            m_custom_fee_estimate.reset();
            Q_EMIT customFeeRateChanged();
            if (was_valid != customFeeRateValid()) Q_EMIT customFeeRateValidChanged();
            Q_EMIT estimatedFeeChanged();
            Q_EMIT sendAmountExhaustsBalanceChanged();
            scheduleFeeEstimates();
        }
        return;
    }

    const quint64 lookup_id = ++m_custom_fee_lookup_id;
    const QPointer<WalletQmlModel> guard{this};
    m_session->postCore([guard, lookup_id, control](interfaces::Wallet& wallet) {
        const CAmount rate = wallet.getMinimumFee(FEE_RATE_BASIS_VBYTES, control, nullptr, nullptr);
        guithread::PostToGui([guard, lookup_id, rate] {
            if (!guard || guard->m_stopping || lookup_id != guard->m_custom_fee_lookup_id) return;
            const bool was_valid = guard->customFeeRateValid();
            // Leave an unavailable estimate blank instead of suggesting a zero fee.
            const QString formatted = rate > 0 ? QString::number(rate / 1000.0, 'f', 3) : QString{};
            if (guard->m_custom_fee_rate != formatted) {
                guard->m_custom_fee_rate = formatted;
                guard->m_custom_fee_estimate.reset();
                Q_EMIT guard->customFeeRateChanged();
                if (was_valid != guard->customFeeRateValid()) Q_EMIT guard->customFeeRateValidChanged();
                Q_EMIT guard->estimatedFeeChanged();
                Q_EMIT guard->sendAmountExhaustsBalanceChanged();
                guard->scheduleFeeEstimates();
            }
        });
    });
}

CFeeRate WalletQmlModel::dustRelayFee() const
{
    return m_dust_relay_fee;
}

bool WalletQmlModel::sendAmountExhaustsBalance() const
{
    if (!m_session || !m_send_recipients || !m_send_recipients->allValid()) {
        return false;
    }

    const CAmount balance{availableBalanceForCurrentControl()};
    const CAmount total_amount{m_send_recipients->totalAmountSatoshi()};
    if (total_amount > balance) {
        return true;
    }
    if (const auto fee = selectedFeeEstimate()) {
        return AmountPlusFeeExceedsBalance(total_amount, *fee, balance);
    }

    // Without an estimate, a fixed-amount send cannot safely spend the full
    // balance because prepareTransaction() will still need to add a fee.
    return total_amount >= balance;
}

bool WalletQmlModel::customFeeRateValid() const
{
    return ParseCustomFeeRatePerKvB(m_custom_fee_rate, MinimumCustomFeeRatePerKvB(m_session.get())).has_value();
}

double WalletQmlModel::minimumCustomFeeRate() const
{
    return static_cast<double>(MinimumCustomFeeRatePerKvB(m_session.get())) / FEE_RATE_BASIS_VBYTES;
}

QString WalletQmlModel::estimatedFeeForTarget(const unsigned int target_blocks) const
{
    const auto estimate = m_fee_estimates.constFind(target_blocks);
    if (estimate != m_fee_estimates.constEnd()) {
        return FormatFeeEstimate(estimate.value().fee);
    }

    return {};
}

int WalletQmlModel::feeTargetIndex(const unsigned int target_blocks) const
{
    for (size_t i = 0; i < STANDARD_FEE_TARGETS.size(); ++i) {
        if (STANDARD_FEE_TARGETS[i] == target_blocks) {
            return static_cast<int>(i);
        }
    }

    return 1;
}

QString WalletQmlModel::name() const
{
    return m_session ? m_session->walletName() : QString();
}

QString WalletQmlModel::displayName() const
{
    if (!m_display_name.isEmpty()) {
        return m_display_name;
    }
    return name();
}

void WalletQmlModel::setDisplayName(const QString& display_name)
{
    if (m_display_name != display_name) {
        m_display_name = display_name;
        Q_EMIT displayNameChanged();
    }
}

QString WalletQmlModel::keyScheme() const
{
    if (!m_session) {
        return {};
    }
    return keySchemeDisplayText(keySchemeKind());
}

WalletQmlModel::KeyScheme WalletQmlModel::keySchemeKind() const
{
    if (!m_session) {
        return KeyScheme::SingleKey;
    }
    if (m_session->isExternalSignerKeyScheme()) {
        return KeyScheme::ExternalSigner;
    }
    if (m_session->privateKeysDisabled()) {
        return KeyScheme::WatchOnly;
    }
    if (m_session->isMultiKey()) {
        return KeyScheme::MultiKey;
    }
    return KeyScheme::SingleKey;
}

WalletQmlModel::KeyScheme WalletQmlModel::keySchemeForWallet(interfaces::Wallet& wallet)
{
    const wallet::CWallet* raw_wallet = wallet.wallet();
    if (raw_wallet) {
        LOCK(raw_wallet->cs_wallet);
        if (raw_wallet->IsWalletFlagSet(wallet::WALLET_FLAG_EXTERNAL_SIGNER)) {
            return KeyScheme::ExternalSigner;
        }
        if (raw_wallet->IsWalletFlagSet(wallet::WALLET_FLAG_DISABLE_PRIVATE_KEYS)) {
            return KeyScheme::WatchOnly;
        }
        if (WalletUsesMultiKeyDescriptor(*raw_wallet)) {
            return KeyScheme::MultiKey;
        }
        return KeyScheme::SingleKey;
    }
    if (wallet.privateKeysDisabled()) {
        return KeyScheme::WatchOnly;
    }
    return KeyScheme::SingleKey;
}

QString WalletQmlModel::keySchemeDisplayText(KeyScheme scheme)
{
    switch (scheme) {
    case KeyScheme::WatchOnly:
        return tr("Watch-only");
    case KeyScheme::MultiKey:
        return tr("Multi-key");
    case KeyScheme::ExternalSigner:
        return tr("External signer");
    case KeyScheme::SingleKey:
        return tr("Single-key");
    } // no default case, so the compiler can warn about missing cases
    return tr("Single-key");
}

QString WalletQmlModel::privateKeysStatus() const
{
    if (!m_session) {
        return {};
    }
    return m_session->privateKeysDisabled() ? tr("Disabled") : tr("Enabled");
}

QString WalletQmlModel::externalSignerStatus() const
{
    if (!m_session) {
        return {};
    }
    return m_session->hasExternalSigner() ? tr("Enabled") : tr("None");
}

bool WalletQmlModel::canManagePassphrase() const
{
    return m_session && !m_session->privateKeysDisabled();
}

bool WalletQmlModel::encryptWallet(const QString& passphrase)
{
    clearSettingsError();
    if (!m_session || !m_security_model) {
        setSettingsError(tr("No wallet is selected."));
        return false;
    }
    if (!available()) {
        setSettingsError(tr("This wallet is closing."));
        return false;
    }
    if (passphrase.isEmpty()) {
        setSettingsError(tr("Enter a new wallet password."));
        return false;
    }
    return m_security_model->encryptWallet(passphrase);
}

bool WalletQmlModel::changeWalletPassphrase(const QString& old_passphrase, const QString& new_passphrase)
{
    clearSettingsError();
    if (!m_session || !m_security_model) {
        setSettingsError(tr("No wallet is selected."));
        return false;
    }
    if (!available()) {
        setSettingsError(tr("This wallet is closing."));
        return false;
    }
    if (old_passphrase.isEmpty()) {
        setSettingsError(tr("Enter the current wallet password."));
        return false;
    }
    if (new_passphrase.isEmpty()) {
        setSettingsError(tr("Enter a new wallet password."));
        return false;
    }
    return m_security_model->changeWalletPassphrase(old_passphrase, new_passphrase);
}

bool WalletQmlModel::backupWallet(const QString& path)
{
    clearSettingsError();
    if (!m_session || !m_backup_model) {
        setSettingsError(tr("No wallet is selected."));
        return false;
    }
    if (!available()) {
        setSettingsError(tr("This wallet is closing."));
        return false;
    }
    if (path.trimmed().isEmpty()) {
        setSettingsError(tr("Choose a location for the wallet backup."));
        return false;
    }
    return m_backup_model->backupWallet(path);
}

void WalletQmlModel::clearSettingsError()
{
    setSettingsError(QString());
}

QVariantList WalletQmlModel::availableReceiveAddressTypes() const
{
    if (!m_session) {
        return {};
    }

    QVariantList types;
    for (const OutputType type : m_session->supportedReceiveAddressTypes()) {
        QVariantMap item;
        item.insert(QStringLiteral("id"), OutputTypeId(type));
        item.insert(QStringLiteral("label"), OutputTypeLabel(type));
        item.insert(QStringLiteral("description"), OutputTypeDescription(type));
        types.append(item);
    }
    return types;
}

QString WalletQmlModel::defaultReceiveAddressType() const
{
    const QVariantList available_types = availableReceiveAddressTypes();
    auto supports = [&](const QString& id) {
        return !id.isEmpty() && std::any_of(available_types.begin(), available_types.end(), [&](const QVariant& item) {
            return item.toMap().value(QStringLiteral("id")).toString() == id;
        });
    };

    if (supports(m_saved_receive_address_type)) {
        return m_saved_receive_address_type;
    }
    if (m_session && m_session->configuredAddressType().has_value()) {
        QString configured_id = OutputTypeId(*m_session->configuredAddressType());
        if (supports(configured_id)) {
            return configured_id;
        }
    }

    // The list starts with Taproot, falling back to the first supported type.
    return available_types.empty()
        ? QString{}
        : available_types.front().toMap().value(QStringLiteral("id")).toString();
}

void WalletQmlModel::setDefaultReceiveAddressType(const QString& address_type)
{
    for (const QVariant& item : availableReceiveAddressTypes()) {
        const QVariantMap type{item.toMap()};
        if (type.value(QStringLiteral("id")).toString() == address_type) {
            m_saved_receive_address_type = address_type;
            if (!m_node_session) return;
            const std::string wallet_name = name().toStdString();
            const std::string type_str = address_type.toStdString();
            const QPointer<WalletQmlModel> guard{this};
            m_node_session->postNode([guard, wallet_name, type_str](interfaces::Node& node) {
                QString error;
                try {
                    auto preferences = node.getPersistentSetting("qml_receive_address_types");
                    if (!preferences.isObject()) preferences = common::SettingsValue{UniValue::VOBJ};
                    preferences.pushKV(wallet_name, type_str);
                    node.updateRwSetting("qml_receive_address_types", preferences);
                } catch (const std::exception& e) {
                    error = QString::fromUtf8(e.what());
                }
                guithread::PostToGui([guard, error] {
                    if (guard && !guard->m_stopping) {
                        guard->setSettingsError(error);
                    }
                });
            });
            return;
        }
    }
}

QString WalletQmlModel::receiveAddressTypeLabel(const QString& address_type) const
{
    for (const QVariant& item : availableReceiveAddressTypes()) {
        const QVariantMap type{item.toMap()};
        if (type.value(QStringLiteral("id")).toString() == address_type) {
            return type.value(QStringLiteral("label")).toString();
        }
    }
    return {};
}

bool WalletQmlModel::setCurrentPaymentRequestAddress(QString address)
{
    if (!m_session || !m_current_payment_request || address.isEmpty()) {
        return false;
    }

    const CTxDestination destination{DecodeDestination(address.toStdString())};
    if (!IsValidDestination(destination)) {
        return false;
    }

    // A request already saved for this address is loaded for editing, not
    // duplicated: reopening the action on such an address means changing
    // the saved request, and silently minting a second request for the
    // same address multiplies rows that all describe one ask.
    if (m_receive_requests) {
        const QVariantList existing = m_receive_requests->matchingEntriesForAddress(address);
        if (!existing.isEmpty()) {
            const QString request_id = existing.first().toMap().value(QStringLiteral("requestId")).toString();
            if (!loadPaymentRequest(request_id)) {
                return false;
            }
            m_current_payment_request->setIsEditing(true);
            return true;
        }
    }

    m_current_payment_request->clear();
    m_current_payment_request->setDestination(destination);
    m_current_payment_request->setIsEditing(false);
    m_current_payment_request->setIsEditing(true);
    // The explicit Receive action in Addresses must keep the chosen address.
    m_receiving_address->clear();
    m_receiving_address->setDestination(destination);
    savePersistedReceiveAddress(address);

    const QPointer<WalletQmlModel> guard{this};
    m_session->postCore([address, guard](interfaces::Wallet& wallet) {
        const QString label = GetAddressLabelOnStrand(wallet, address);
        if (label.isEmpty()) return;
        guithread::PostToGui([guard, address, label] {
            if (!guard || guard->m_stopping || !guard->m_current_payment_request) return;
            if (guard->m_current_payment_request->id().isEmpty() &&
                guard->m_current_payment_request->address() == address &&
                guard->m_current_payment_request->noteSelf().isEmpty()) {
                guard->m_current_payment_request->setNoteSelf(label);
            }
        });
    });
    return true;
}

bool WalletQmlModel::ensureReceivingAddress(bool next, const QString& address_type)
{
    return ensureReceivingAddressInternal(std::nullopt, next, address_type);
}

bool WalletQmlModel::ensureReceivingAddressWithPassphrase(const QString& passphrase, bool next, const QString& address_type)
{
    return ensureReceivingAddressInternal(
        std::optional<SecureString>{QmlUtil::SecureStringFromQString(passphrase)},
        next, address_type);
}

bool WalletQmlModel::ensureReceivingAddressInternal(std::optional<SecureString> passphrase, bool next, const QString& address_type)
{
    auto clear_pass = [&] {
        if (passphrase.has_value()) {
            QmlUtil::ClearSecureString(*passphrase);
            passphrase.reset();
        }
    };
    if (!available() || !m_session || !m_receiving_address) {
        clear_pass();
        return false;
    }
    const QString type = address_type.isEmpty() ? defaultReceiveAddressType() : address_type;
    const auto available_types = availableReceiveAddressTypes();
    if (std::none_of(available_types.begin(), available_types.end(), [&](const QVariant& item) {
        return item.toMap().value(QStringLiteral("id")).toString() == type;
    })) {
        clear_pass();
        return false;
    }
    const auto parsed = ParseOutputType(type.toStdString());
    if (!parsed) {
        clear_pass();
        return false;
    }

    const QString current_address = m_receiving_address->address();
    const CTxDestination current_dest = m_receiving_address->destination();
    const bool current_paid = m_receiving_address->paymentReceived();
    const QString persisted_address = m_persisted_receive_address;
    const bool explicit_type = !address_type.isEmpty();
    auto secure_pass = passphrase
        ? std::make_shared<SecureString>(std::move(*passphrase))
        : std::shared_ptr<SecureString>{};

    struct EnsureResult {
        bool ok{false};
        bool generated{false};
        bool restored{false};
        bool paid{false};
        bool needs_unlock{false};
        bool security_changed{false};
        QString unlock_error;
        QString type;
        std::optional<CTxDestination> destination;
    };

    const QPointer<WalletQmlModel> guard{this};
    const bool posted = m_session->postCore(
        [guard, secure_pass, next, type, explicit_type, output_type = *parsed,
         current_address, current_dest, current_paid, persisted_address](interfaces::Wallet& wallet) mutable {
            EnsureResult out;
            out.type = type;
            bool relock{false};
            if (secure_pass) {
                const auto unlock_res = TryUnlockWithPassphrase(wallet, *secure_pass);
                QmlUtil::ClearSecureString(*secure_pass);
                if (unlock_res == WalletUnlockResult::IncorrectPassphrase) {
                    out.needs_unlock = true;
                    out.unlock_error = tr("The wallet password you entered was incorrect.");
                    guithread::PostToGui([guard, out = std::move(out)]() mutable {
                        if (!guard || guard->m_stopping || !guard->m_receiving_address) return;
                        guard->m_receiving_address->setUnlockError(out.unlock_error);
                        Q_EMIT guard->receivingAddressFinished(false, true, out.unlock_error);
                    });
                    return;
                }
                relock = unlock_res == WalletUnlockResult::UnlockedNowRelockRequired;
                out.security_changed = relock;
            }
            WalletRelockGuard relock_guard{wallet, [&] { out.security_changed = true; }, relock};

            QString active_address = current_address;
            CTxDestination active_dest = current_dest;
            if (active_address.isEmpty() && !next && !persisted_address.isEmpty()) {
                const auto destination = DecodeDestination(persisted_address.toStdString());
                wallet::AddressPurpose purpose{};
                if (IsValidDestination(destination) && wallet.getAddress(destination, nullptr, &purpose)
                    && purpose == wallet::AddressPurpose::RECEIVE) {
                    active_dest = destination;
                    active_address = persisted_address;
                    out.restored = true;
                }
            }
            bool paid = current_paid;
            if (!active_address.isEmpty()) {
                if (!paid) {
                    for (const auto& tx : wallet.getWalletTxs()) {
                        if (TxPaysAddress(tx, active_address)) {
                            paid = true;
                            break;
                        }
                    }
                }
                const bool same_type = !explicit_type || OutputTypeIdFromDestination(active_dest) == type;
                if (!next && !paid && same_type) {
                    out.ok = true;
                    out.destination = active_dest;
                    relock_guard.relock();
                    guithread::PostToGui([guard, out = std::move(out)]() mutable {
                        if (!guard || guard->m_stopping || !guard->m_receiving_address) return;
                        if (out.security_changed) guard->refreshSecurityState();
                        if (out.restored && out.destination) {
                            guard->m_receiving_address->setDestination(*out.destination);
                        }
                        guard->m_receiving_address->setNeedsUnlock(false);
                        guard->m_receiving_address->setUnlockError(QString{});
                        Q_EMIT guard->receivingAddressFinished(true, false, QString{});
                    });
                    return;
                }
            }
            out.paid = paid;
            const auto destination = wallet.getNewDestination(output_type, "");
            if (!destination || !IsValidDestination(*destination)) {
                out.needs_unlock = wallet.isCrypted() && wallet.isLocked();
            } else {
                out.ok = true;
                out.generated = true;
                out.destination = *destination;
            }
            relock_guard.relock();
            guithread::PostToGui([guard, explicit_type, out = std::move(out)]() mutable {
                if (!guard || guard->m_stopping || !guard->m_receiving_address) return;
                if (out.security_changed) guard->refreshSecurityState();
                if (!out.ok) {
                    if (out.paid) guard->m_receiving_address->setPaymentReceived(true);
                    guard->m_receiving_address->setNeedsUnlock(out.needs_unlock);
                    guard->m_receiving_address->setUnlockError(out.unlock_error);
                    Q_EMIT guard->receivingAddressFinished(false, out.needs_unlock, out.unlock_error);
                    return;
                }
                guard->m_receiving_address->clear();
                guard->m_receiving_address->setDestination(*out.destination);
                guard->savePersistedReceiveAddress(guard->m_receiving_address->address());
                if (explicit_type) guard->setDefaultReceiveAddressType(out.type);
                Q_EMIT guard->receivingAddressFinished(true, false, QString{});
            });
        });
    if (!posted && secure_pass) QmlUtil::ClearSecureString(*secure_pass);
    return posted;
}

bool WalletQmlModel::commitReceivingPaymentRequest()
{
    return commitPaymentRequestInternal(std::nullopt, /*from_receiving=*/true);
}

bool WalletQmlModel::commitPaymentRequest()
{
    return commitPaymentRequestInternal(std::nullopt, /*from_receiving=*/false);
}

bool WalletQmlModel::commitPaymentRequestWithPassphrase(const QString& passphrase)
{
    return commitPaymentRequestInternal(
        std::optional<SecureString>{QmlUtil::SecureStringFromQString(passphrase)},
        /*from_receiving=*/false);
}

bool WalletQmlModel::commitPaymentRequestInternal(std::optional<SecureString> passphrase, bool from_receiving)
{
    auto clear_pass = [&] {
        if (passphrase.has_value()) {
            QmlUtil::ClearSecureString(*passphrase);
            passphrase.reset();
        }
    };
    if (!available() || !m_session || !m_current_payment_request) {
        clear_pass();
        return false;
    }
    if (!MoneyRange(m_current_payment_request->amount()->satoshi())) {
        clear_pass();
        return false;
    }
    if (from_receiving) {
        if (!m_receiving_address || !m_current_payment_request->id().isEmpty() ||
            m_receiving_address->address().isEmpty() || m_receiving_address->paymentReceived()) {
            clear_pass();
            return false;
        }
    }

    const bool is_update = !m_current_payment_request->id().isEmpty();
    if (is_update && (receiveRequestReconciliationPending() || m_receive_request_notifications_pending->load() > 0)) {
        clear_pass();
        return false;
    }

    const QString request_id_text = is_update
        ? m_current_payment_request->id()
        : QString::number(nextPaymentRequestId());
    bool parse_ok{false};
    const int64_t request_id{request_id_text.toLongLong(&parse_ok)};
    if (!parse_ok || request_id <= 0) {
        clear_pass();
        return false;
    }

    std::optional<QString> previous_note;
    bool existing_payment_received{false};
    QDateTime entry_date = is_update ? m_current_payment_request->created() : QDateTime::currentDateTime();
    if (is_update) {
        if (!m_receive_requests) {
            clear_pass();
            return false;
        }
        const auto existing = m_receive_requests->entryById(request_id_text);
        if (!existing || m_current_payment_request->address().toStdString() != existing->recipient.address) {
            clear_pass();
            return false;
        }
        previous_note = QString::fromStdString(existing->recipient.noteSelf);
        existing_payment_received = existing->payment_received;
        if (existing->payment_received &&
            (m_current_payment_request->amount()->satoshi() != existing->recipient.amount ||
             m_current_payment_request->label().toStdString() != existing->recipient.label ||
             m_current_payment_request->message().toStdString() != existing->recipient.message)) {
            clear_pass();
            return false;
        }
        entry_date = existing->date;
    }

    QString initial_address = from_receiving
        ? m_receiving_address->address()
        : m_current_payment_request->address();
    CTxDestination initial_dest = from_receiving
        ? m_receiving_address->destination()
        : m_current_payment_request->destination();

    OutputType output_type = m_session->defaultAddressType();
    if (initial_address.isEmpty()) {
        const QString address_type_id = m_current_payment_request->addressType().isEmpty()
            ? defaultReceiveAddressType()
            : m_current_payment_request->addressType();
        if (!address_type_id.isEmpty()) {
            const auto parsed_type = ParseOutputType(address_type_id.toStdString());
            if (!parsed_type) {
                clear_pass();
                return false;
            }
            output_type = *parsed_type;
        }
    }

    QmlRecentRequestEntry request_entry;
    request_entry.id = request_id;
    request_entry.date = entry_date;
    request_entry.payment_received = existing_payment_received;
    request_entry.recipient.address = initial_address.toStdString();
    request_entry.recipient.label = m_current_payment_request->label().toStdString();
    request_entry.recipient.amount = m_current_payment_request->amount()->satoshi();
    request_entry.recipient.message = m_current_payment_request->message().toStdString();
    request_entry.recipient.noteSelf = m_current_payment_request->noteSelf().toStdString();

    auto secure_pass = passphrase
        ? std::make_shared<SecureString>(std::move(*passphrase))
        : std::shared_ptr<SecureString>{};

    struct CommitResult {
        bool ok{false};
        bool from_receiving{false};
        bool receiving_paid{false};
        bool is_update{false};
        bool needs_unlock{false};
        bool security_changed{false};
        bool generated_destination{false};
        QString unlock_error;
        QString address_type;
        CTxDestination destination{CNoDestination{}};
        QmlRecentRequestEntry entry;
    };

    const QPointer<WalletQmlModel> guard{this};
    const bool posted = m_session->postCore(
        [guard, secure_pass, from_receiving, is_update, request_id_text,
         initial_address, initial_dest, output_type, previous_note,
         request_entry = std::move(request_entry)](interfaces::Wallet& wallet) mutable {
            CommitResult out;
            out.from_receiving = from_receiving;
            out.is_update = is_update;
            out.entry = request_entry;
            out.destination = initial_dest;

            bool relock{false};
            if (secure_pass) {
                const auto unlock_res = TryUnlockWithPassphrase(wallet, *secure_pass);
                QmlUtil::ClearSecureString(*secure_pass);
                if (unlock_res == WalletUnlockResult::IncorrectPassphrase) {
                    out.needs_unlock = true;
                    out.unlock_error = tr("The wallet password you entered was incorrect.");
                    guithread::PostToGui([guard, out = std::move(out)]() mutable {
                        if (!guard || guard->m_stopping || !guard->m_current_payment_request) return;
                        guard->m_current_payment_request->setUnlockError(out.unlock_error);
                        Q_EMIT guard->paymentRequestCommitted(false, QString{}, true, out.unlock_error);
                    });
                    return;
                }
                relock = unlock_res == WalletUnlockResult::UnlockedNowRelockRequired;
                out.security_changed = relock;
            }
            WalletRelockGuard relock_guard{wallet, [&] { out.security_changed = true; }, relock};

            if (from_receiving) {
                // Reconcile before committing: never silently attach a draft to a
                // different address if a payment landed while the user was editing.
                for (const auto& tx : wallet.getWalletTxs()) {
                    if (TxPaysAddress(tx, initial_address)) {
                        out.receiving_paid = true;
                        break;
                    }
                }
                if (out.receiving_paid) {
                    relock_guard.relock();
                    guithread::PostToGui([guard, out = std::move(out)]() mutable {
                        if (!guard || guard->m_stopping) return;
                        if (out.security_changed) guard->refreshSecurityState();
                        if (guard->m_receiving_address) guard->m_receiving_address->setPaymentReceived(true);
                        Q_EMIT guard->paymentRequestCommitted(false, QString{}, false, QString{});
                    });
                    return;
                }
            }

            QString final_address = initial_address;
            if (final_address.isEmpty()) {
                const auto destination = wallet.getNewDestination(output_type, out.entry.recipient.noteSelf);
                if (!destination || !IsValidDestination(*destination)) {
                    out.needs_unlock = wallet.isCrypted() && wallet.isLocked();
                    relock_guard.relock();
                    guithread::PostToGui([guard, out = std::move(out)]() mutable {
                        if (!guard || guard->m_stopping || !guard->m_current_payment_request) return;
                        if (out.security_changed) guard->refreshSecurityState();
                        if (out.needs_unlock) guard->m_current_payment_request->setNeedsUnlock(true);
                        Q_EMIT guard->paymentRequestCommitted(false, QString{}, out.needs_unlock, QString{});
                    });
                    return;
                }
                out.destination = *destination;
                out.address_type = OutputTypeId(output_type);
                out.generated_destination = true;
                final_address = QString::fromStdString(EncodeDestination(*destination));
                out.entry.recipient.address = final_address.toStdString();
            }

            const bool saved = wallet.setAddressReceiveRequest(
                out.destination,
                request_id_text.toStdString(),
                ReceiveRequestHistoryModel::SerializeEntry(out.entry));
            if (saved) {
                out.ok = true;
                SyncAddressBookLabelForRequestOnStrand(
                    wallet, final_address, QString::fromStdString(out.entry.recipient.noteSelf), previous_note);
            }
            relock_guard.relock();

            guithread::PostToGui([guard, request_id_text, out = std::move(out)]() mutable {
                if (!guard || guard->m_stopping || !guard->m_current_payment_request) return;
                if (out.security_changed) guard->refreshSecurityState();
                if (!out.ok) {
                    Q_EMIT guard->paymentRequestCommitted(false, QString{}, out.needs_unlock, out.unlock_error);
                    return;
                }
                auto* req = guard->m_current_payment_request;
                if (out.from_receiving) {
                    req->setDestination(out.destination);
                } else if (out.generated_destination) {
                    req->setAddressType(out.address_type);
                    req->setDestination(out.destination);
                }
                if (!out.is_update) {
                    req->setCreated(out.entry.date);
                    req->setId(static_cast<unsigned int>(out.entry.id));
                }
                if (guard->m_receive_requests) {
                    guard->m_receive_requests->prependOrReplace(out.entry);
                    guard->m_receive_request_addresses.insert(req->address());
                    if (!out.is_update && guard->m_receive_reconciliation_pending) {
                        guard->m_receive_reconciliation_requested = true;
                    }
                }
                req->setIsEditing(false);
                req->setNeedsUnlock(false);
                req->setUnlockError(QString{});
                if (out.from_receiving && guard->m_receiving_address) {
                    guard->savePersistedReceiveAddress({});
                    guard->m_receiving_address->clear();
                }
                if (guard->m_detail_payment_request && guard->m_detail_payment_request->id() == req->id()) {
                    guard->loadPaymentRequestDetail(req->id());
                }
                Q_EMIT guard->paymentRequestCommitted(true, req->id(), false, QString{});
            });
        });
    if (!posted && secure_pass) QmlUtil::ClearSecureString(*secure_pass);
    return posted;
}

void WalletQmlModel::reloadReceiveRequests()
{
    if (!m_receive_requests) return;
    if (!m_session || !m_receive_reload_task) {
        m_receive_requests->setEntries({});
        m_receive_request_payments.clear();
        m_receive_request_totals.clear();
        m_receive_request_txids_by_address.clear();
        m_receive_request_unconfirmed_txids.clear();
        ++m_receive_payment_revision;
        m_receive_payment_poll_timer.stop();
        m_receive_request_addresses.clear();
        return;
    }

    struct LoadEntriesResult {
        std::vector<QmlRecentRequestEntry> entries;
        bool failed{false};
    };

    const bool was_pending = receiveRequestReconciliationPending();
    m_receive_reconciliation_pending = true;
    if (!was_pending) Q_EMIT receiveRequestReconciliationPendingChanged();

    m_session->run(*m_receive_reload_task, [](interfaces::Wallet& wallet) -> LoadEntriesResult {
        LoadEntriesResult out;
        try {
            out.entries = ReceiveRequestHistoryModel::DeserializeEntries(wallet.getAddressReceiveRequests());
        } catch (...) {
            out.failed = true;
        }
        return out;
    }, [this](LoadEntriesResult out) {
        if (out.failed || m_stopping) {
            m_receive_reconciliation_pending = false;
            Q_EMIT receiveRequestReconciliationPendingChanged();
            return;
        }
        m_receive_requests->setEntries(std::move(out.entries));
        m_receive_request_addresses = m_receive_requests->requestAddresses();
        m_receive_request_payments.clear();
        m_receive_request_totals.clear();
        m_receive_request_txids_by_address.clear();
        m_receive_request_unconfirmed_txids.clear();
        ++m_receive_payment_revision;
        m_receive_payment_poll_timer.stop();
        // Hand off directly into Stage 2 (history scan) without dropping
        // receiveRequestReconciliationPending in between.
        m_receive_reconciliation_pending = false;
        m_receive_reconciliation_requested = false;
        refreshReceiveRequestPayments();
        if (!receiveRequestReconciliationPending()) {
            Q_EMIT receiveRequestReconciliationPendingChanged();
        }
    });
}

bool WalletQmlModel::removeReceiveRequest(const QString& request_id)
{
    if (!available() || !m_session || !m_receive_requests) return false;
    const auto entry = m_receive_requests->entryById(request_id);
    if (!entry) return false;
    const CTxDestination destination = DecodeDestination(entry->recipient.address);
    if (!IsValidDestination(destination)) return false;

    const QPointer<WalletQmlModel> guard{this};
    return m_session->postCore([guard, destination, request_id](interfaces::Wallet& wallet) {
        const bool removed = wallet.setAddressReceiveRequest(destination, request_id.toStdString(), std::string{});
        guithread::PostToGui([guard, request_id, removed] {
            if (!guard || guard->m_stopping) return;
            if (removed && guard->m_receive_requests) {
                guard->m_receive_requests->removeByRequestId(request_id);
                guard->m_receive_request_addresses = guard->m_receive_requests->requestAddresses();
                guard->refreshReceiveRequestPayments();
            }
            Q_EMIT guard->paymentRequestRemoved(request_id, removed);
        });
    });
}

bool WalletQmlModel::loadPaymentRequest(const QString& request_id)
{
    if (!m_current_payment_request || !m_receive_requests) return false;
    const auto entry = m_receive_requests->entryById(request_id);
    if (!entry) return false;
    if (entry->id < 0 || entry->id > std::numeric_limits<unsigned int>::max()) return false;

    const CTxDestination destination = DecodeDestination(entry->recipient.address);
    if (!IsValidDestination(destination)) return false;

    m_current_payment_request->clear();
    m_current_payment_request->setDestination(destination);
    m_current_payment_request->setLabel(QString::fromStdString(entry->recipient.label));
    m_current_payment_request->setMessage(QString::fromStdString(entry->recipient.message));
    m_current_payment_request->setNoteSelf(QString::fromStdString(entry->recipient.noteSelf));
    m_current_payment_request->amount()->setSatoshi(entry->recipient.amount);
    m_current_payment_request->setId(static_cast<unsigned int>(entry->id));
    m_current_payment_request->setCreated(entry->date);
    m_current_payment_request->setReceivedAmountSatoshi(receivedPaymentRequestAmount(m_current_payment_request->address()));
    m_current_payment_request->setPaymentReceived(entry->payment_received);
    m_current_payment_request->setIsEditing(false);
    return true;
}

bool WalletQmlModel::loadPaymentRequestDetail(const QString& request_id)
{
    if (!m_detail_payment_request || !m_receive_requests) return false;
    const auto entry = m_receive_requests->entryById(request_id);
    if (!entry) return false;
    if (entry->id < 0 || entry->id > std::numeric_limits<unsigned int>::max()) return false;

    const CTxDestination destination = DecodeDestination(entry->recipient.address);
    if (!IsValidDestination(destination)) return false;

    m_detail_payment_request->clear();
    m_detail_payment_request->setDestination(destination);
    m_detail_payment_request->setLabel(QString::fromStdString(entry->recipient.label));
    m_detail_payment_request->setMessage(QString::fromStdString(entry->recipient.message));
    m_detail_payment_request->setNoteSelf(QString::fromStdString(entry->recipient.noteSelf));
    m_detail_payment_request->amount()->setSatoshi(entry->recipient.amount);
    m_detail_payment_request->setId(static_cast<unsigned int>(entry->id));
    m_detail_payment_request->setCreated(entry->date);
    m_detail_payment_request->setReceivedAmountSatoshi(receivedPaymentRequestAmount(m_detail_payment_request->address()));
    m_detail_payment_request->setPaymentReceived(entry->payment_received);
    m_detail_payment_request->setIsEditing(false);
    return true;
}

bool WalletQmlModel::updatePaymentRequest(const QString& request_id, qint64 amount,
                                          const QString& label, const QString& message, const QString& note)
{
    if (!available() || !m_session || !m_receive_requests || !MoneyRange(amount)) return false;
    if (receiveRequestReconciliationPending() || m_receive_request_notifications_pending->load() > 0) return false;
    const auto existing = m_receive_requests->entryById(request_id);
    if (!existing || existing->id <= 0 || existing->id > std::numeric_limits<unsigned int>::max()) return false;

    const std::string edited_label = label.toStdString();
    const std::string edited_message = message.toStdString();
    if (existing->payment_received &&
        (amount != existing->recipient.amount ||
         edited_label != existing->recipient.label ||
         edited_message != existing->recipient.message)) {
        return false;
    }

    const CTxDestination destination = DecodeDestination(existing->recipient.address);
    if (!IsValidDestination(destination)) return false;

    QmlRecentRequestEntry updated = *existing;
    updated.recipient.amount = amount;
    updated.recipient.label = edited_label;
    updated.recipient.message = edited_message;
    updated.recipient.noteSelf = note.toStdString();
    const QString address = QString::fromStdString(existing->recipient.address);
    const std::optional<QString> previous_note = QString::fromStdString(existing->recipient.noteSelf);

    const QPointer<WalletQmlModel> guard{this};
    return m_session->postCore(
        [guard, destination, request_id, address, note, previous_note,
         updated = std::move(updated)](interfaces::Wallet& wallet) mutable {
            const bool saved = wallet.setAddressReceiveRequest(
                destination,
                request_id.toStdString(),
                ReceiveRequestHistoryModel::SerializeEntry(updated));
            if (saved) {
                SyncAddressBookLabelForRequestOnStrand(wallet, address, note, previous_note);
            }
            guithread::PostToGui([guard, request_id, saved, updated = std::move(updated)]() mutable {
                if (!guard || guard->m_stopping) return;
                if (saved && guard->m_receive_requests) {
                    guard->m_receive_requests->prependOrReplace(updated);
                    guard->m_receive_request_addresses.insert(QString::fromStdString(updated.recipient.address));
                    if (guard->m_detail_payment_request && guard->m_detail_payment_request->id() == request_id) {
                        guard->loadPaymentRequestDetail(request_id);
                    }
                    if (guard->m_current_payment_request && guard->m_current_payment_request->id() == request_id) {
                        guard->loadPaymentRequest(request_id);
                    }
                }
                Q_EMIT guard->paymentRequestUpdated(request_id, saved);
            });
        });
}

void WalletQmlModel::refreshReceiveRequestPayments()
{
    if (m_stopping || !m_session || !m_receive_requests) return;
    if (m_receive_reconciliation_pending) {
        m_receive_reconciliation_requested = true;
        return;
    }
    if (m_receive_requests->count() == 0) {
        m_receive_request_payments.clear();
        m_receive_request_totals.clear();
        m_receive_request_txids_by_address.clear();
        m_receive_request_unconfirmed_txids.clear();
        ++m_receive_payment_revision;
        m_receive_payment_poll_timer.stop();
        updateReceivedPaymentRequestAmounts();
        return;
    }

    const auto addresses = m_receive_request_addresses;
    const QString active_receiving_address = m_receiving_address ? m_receiving_address->address() : QString{};
    std::vector<QmlRecentRequestEntry> current_entries;
    for (const QString& addr : addresses) {
        for (const auto& entry : m_receive_requests->entriesForAddress(addr)) {
            if (!entry.payment_received) current_entries.push_back(entry);
        }
    }

    const QPointer<WalletQmlModel> guard{this};
    m_receive_reconciliation_pending = true;
    m_session->postCore([addresses, active_receiving_address,
                         entries = std::move(current_entries), guard](interfaces::Wallet& wallet) mutable {
        ReceiveRequestPaymentScan scan;
        bool failed{false};
        try {
            for (const auto& tx : wallet.getWalletTxs()) {
                if (!active_receiving_address.isEmpty() && TxPaysAddress(tx, active_receiving_address)) {
                    scan.receiving_address_paid = true;
                }
                std::set<QString> observed;
                bool unconfirmed{false};
                auto received = ScanReceiveRequestTransaction(tx, wallet, addresses, observed, unconfirmed);
                scan.observed_addresses.insert(observed.begin(), observed.end());
                if (!received.empty()) {
                    const Txid txid = tx.tx->GetHash();
                    if (unconfirmed) scan.unconfirmed_txids.insert(txid);
                    for (const auto& [address, amount] : received) {
                        scan.totals[address] += amount;
                        scan.txids_by_address[address].insert(txid);
                    }
                    scan.payments.emplace(txid, std::move(received));
                }
            }
            PersistPaidRequestsOnStrand(wallet, entries, scan.observed_addresses);
        } catch (...) {
            failed = true;
        }
        guithread::PostToGui([guard, failed, scan = std::move(scan), entries = std::move(entries)]() mutable {
            if (!guard) return;
            guard->m_receive_reconciliation_pending = false;
            if (failed) {
                Q_EMIT guard->receiveRequestReconciliationPendingChanged();
                return;
            }
            if (guard->m_stopping) return;
            if (guard->m_receive_reconciliation_requested) {
                guard->m_receive_reconciliation_requested = false;
                guard->refreshReceiveRequestPayments();
                if (!guard->receiveRequestReconciliationPending()) Q_EMIT guard->receiveRequestReconciliationPendingChanged();
                return;
            }
            guard->m_receive_reconciliation_applying = true;
            guard->m_receive_request_payments = std::move(scan.payments);
            guard->m_receive_request_totals = std::move(scan.totals);
            guard->m_receive_request_txids_by_address = std::move(scan.txids_by_address);
            guard->m_receive_request_unconfirmed_txids = std::move(scan.unconfirmed_txids);
            ++guard->m_receive_payment_revision;
            if (scan.receiving_address_paid && guard->m_receiving_address) {
                guard->m_receiving_address->setPaymentReceived(true);
            }
            for (const auto& entry : entries) {
                if (!entry.payment_received) continue;
                const QString id = QString::number(entry.id);
                guard->m_receive_requests->prependOrReplace(entry);
                for (auto* held : {guard->m_current_payment_request, guard->m_detail_payment_request}) {
                    if (!held || held->id() != id) continue;
                    held->setPaymentReceived(true);
                    held->amount()->setSatoshi(entry.recipient.amount);
                    held->setLabel(QString::fromStdString(entry.recipient.label));
                    held->setMessage(QString::fromStdString(entry.recipient.message));
                }
            }
            guard->updateReceivedPaymentRequestAmounts();
            guard->updateReceivePaymentPollTimer();
            guard->m_receive_reconciliation_applying = false;
            Q_EMIT guard->receiveRequestReconciliationPendingChanged();
        });
    });
    Q_EMIT receiveRequestReconciliationPendingChanged();
}

void WalletQmlModel::handleReceiveTransactionUpdate(
    const Txid& id, ChangeType change, std::shared_ptr<std::atomic<int>> pending)
{
    if (m_stopping || !m_session || !m_receive_requests) {
        pending->fetch_sub(1);
        return;
    }

    if (m_receive_reconciliation_pending) {
        m_receive_reconciliation_requested = true;
    }

    if (change == CT_DELETED) {
        removeReceiveRequestPayment(id);
        updateReceivedPaymentRequestAmounts();
        Q_EMIT transactionChanged(QString::fromStdString(id.ToString()), change);
        refreshBalance();
        pending->fetch_sub(1);
        return;
    }

    const auto request_addresses = m_receive_request_addresses;
    const QString active_receiving_address = m_receiving_address ? m_receiving_address->address() : QString{};
    const auto txids_by_address = m_receive_request_txids_by_address;
    std::vector<QmlRecentRequestEntry> unpaid_entries;
    for (const QString& addr : request_addresses) {
        for (const auto& entry : m_receive_requests->entriesForAddress(addr)) {
            if (!entry.payment_received) unpaid_entries.push_back(entry);
        }
    }

    struct TxUpdateResult {
        std::map<QString, CAmount> received;
        std::set<Txid> inactive_related;
        std::vector<QmlRecentRequestEntry> newly_paid_entries;
        bool unconfirmed{false};
        bool receiving_address_paid{false};
    };

    const QPointer<WalletQmlModel> guard{this};
    const bool posted = m_session->postCore(
        [guard, pending, id, change, request_addresses, active_receiving_address,
         txids_by_address, unpaid_entries = std::move(unpaid_entries)](interfaces::Wallet& wallet) mutable {
            TxUpdateResult out;
            try {
                const auto tx = wallet.getWalletTx(id);
                if (tx.tx) {
                    if (!active_receiving_address.isEmpty() && TxPaysAddress(tx, active_receiving_address)) {
                        out.receiving_address_paid = true;
                    }
                    std::set<QString> observed;
                    out.received = ScanReceiveRequestTransaction(tx, wallet, request_addresses, observed, out.unconfirmed);
                    for (auto& entry : unpaid_entries) {
                        const QString addr = QString::fromStdString(entry.recipient.address);
                        if (!observed.contains(addr)) continue;
                        entry.payment_received = true;
                        const auto destination = DecodeDestination(entry.recipient.address);
                        wallet.setAddressReceiveRequest(destination, QString::number(entry.id).toStdString(),
                            ReceiveRequestHistoryModel::SerializeEntry(entry));
                        out.newly_paid_entries.push_back(entry);
                    }
                    // Recheck sibling unconfirmed/prior transactions on the same paid addresses
                    // (e.g., RBF replacement where Core doesn't notify the replaced tx).
                    std::set<Txid> related;
                    for (const auto& [address, amount] : out.received) {
                        Q_UNUSED(amount);
                        const auto it = txids_by_address.find(address);
                        if (it != txids_by_address.end()) related.insert(it->second.begin(), it->second.end());
                    }
                    related.erase(id);
                    for (const Txid& rel_id : related) {
                        interfaces::WalletTxStatus status{};
                        std::vector<std::string> messages;
                        std::vector<std::string> payment_requests;
                        bool in_mempool{false};
                        int num_blocks{0};
                        const auto rel_tx = wallet.getWalletTxDetails(rel_id, status, messages, payment_requests, in_mempool, num_blocks);
                        const bool replaced{rel_tx.replaced_by_txid.has_value()};
                        if (status.depth_in_main_chain < 0 || status.is_abandoned ||
                            (status.depth_in_main_chain == 0 && (!in_mempool || replaced))) {
                            out.inactive_related.insert(rel_id);
                        }
                    }
                }
            } catch (...) {
            }
            guithread::PostToGui([guard, pending, id, change, out = std::move(out)]() mutable {
                if (guard && !guard->m_stopping) {
                    guard->removeReceiveRequestPayment(id);
                    for (const Txid& rel_id : out.inactive_related) {
                        guard->removeReceiveRequestPayment(rel_id);
                    }
                    if (out.receiving_address_paid && guard->m_receiving_address) {
                        guard->m_receiving_address->setPaymentReceived(true);
                    }
                    for (const auto& entry : out.newly_paid_entries) {
                        const QString req_id = QString::number(entry.id);
                        if (guard->m_receive_requests) guard->m_receive_requests->prependOrReplace(entry);
                        for (auto* held : {guard->m_current_payment_request, guard->m_detail_payment_request}) {
                            if (!held || held->id() != req_id) continue;
                            held->setPaymentReceived(true);
                            held->amount()->setSatoshi(entry.recipient.amount);
                            held->setLabel(QString::fromStdString(entry.recipient.label));
                            held->setMessage(QString::fromStdString(entry.recipient.message));
                        }
                    }
                    if (!out.received.empty()) {
                        if (out.unconfirmed) guard->m_receive_request_unconfirmed_txids.insert(id);
                        ++guard->m_receive_payment_revision;
                        for (const auto& [address, amount] : out.received) {
                            guard->m_receive_request_totals[address] += amount;
                            guard->m_receive_request_txids_by_address[address].insert(id);
                        }
                        guard->m_receive_request_payments.emplace(id, std::move(out.received));
                        guard->updateReceivePaymentPollTimer();
                    }
                    guard->updateReceivedPaymentRequestAmounts();
                    Q_EMIT guard->transactionChanged(QString::fromStdString(id.ToString()), change);
                    guard->refreshBalance();
                }
                pending->fetch_sub(1);
            });
        });
    if (!posted) {
        pending->fetch_sub(1);
    }
}

void WalletQmlModel::removeReceiveRequestPayment(const Txid& txid)
{
    m_receive_request_unconfirmed_txids.erase(txid);
    ++m_receive_payment_revision;
    updateReceivePaymentPollTimer();
    const auto it = m_receive_request_payments.find(txid);
    if (it == m_receive_request_payments.end()) return;
    for (const auto& [address, amount] : it->second) {
        auto txids = m_receive_request_txids_by_address.find(address);
        if (txids != m_receive_request_txids_by_address.end()) {
            txids->second.erase(txid);
            if (txids->second.empty()) m_receive_request_txids_by_address.erase(txids);
        }
        auto total = m_receive_request_totals.find(address);
        if (total != m_receive_request_totals.end()) {
            total->second -= amount;
            if (total->second == 0) m_receive_request_totals.erase(total);
        }
    }
    m_receive_request_payments.erase(it);
}

void WalletQmlModel::updateReceivePaymentPollTimer()
{
    if (m_stopping || m_receive_request_unconfirmed_txids.empty()) m_receive_payment_poll_timer.stop();
    else if (!m_receive_payment_poll_timer.isActive()) m_receive_payment_poll_timer.start();
}

void WalletQmlModel::pollUnconfirmedReceiveRequestPayments()
{
    if (m_stopping || !m_session || m_receive_payment_poll_pending || receiveRequestReconciliationPending() ||
        m_receive_request_notifications_pending->load() > 0) return;
    const auto txids = m_receive_request_unconfirmed_txids;
    const auto revision = m_receive_payment_revision;
    const QPointer<WalletQmlModel> guard{this};
    m_receive_payment_poll_pending = true;
    m_session->postCore([txids, revision, guard](interfaces::Wallet& wallet) {
        UnconfirmedReceiveRequestPaymentCheck check;
        bool failed{false};
        try {
            for (const Txid& txid : txids) {
                interfaces::WalletTxStatus status{};
                std::vector<std::string> messages;
                std::vector<std::string> payment_requests;
                bool in_mempool{false};
                int num_blocks{0};
                const auto tx = wallet.getWalletTxDetails(txid, status, messages, payment_requests, in_mempool, num_blocks);
                const bool replaced{tx.replaced_by_txid.has_value()};
                if (!tx.tx || status.depth_in_main_chain < 0 || status.is_abandoned ||
                    (status.depth_in_main_chain == 0 && (!in_mempool || replaced))) check.inactive.insert(txid);
                else if (status.depth_in_main_chain > 0) check.confirmed.insert(txid);
            }
        } catch (...) {
            failed = true;
        }
        guithread::PostToGui([guard, revision, failed, check = std::move(check)]() mutable {
            if (!guard) return;
            guard->m_receive_payment_poll_pending = false;
            if (failed || guard->m_stopping) return;
            if (revision != guard->m_receive_payment_revision || guard->receiveRequestReconciliationPending() ||
                guard->m_receive_request_notifications_pending->load() > 0) return;
            for (const Txid& txid : check.inactive) guard->removeReceiveRequestPayment(txid);
            for (const Txid& txid : check.confirmed) guard->m_receive_request_unconfirmed_txids.erase(txid);
            guard->updateReceivePaymentPollTimer();
            if (!check.inactive.empty()) guard->updateReceivedPaymentRequestAmounts();
        });
    });
}

CAmount WalletQmlModel::receivedPaymentRequestAmount(const QString& address) const
{
    const auto it = m_receive_request_totals.find(address);
    return it == m_receive_request_totals.end() ? 0 : it->second;
}

void WalletQmlModel::updateReceivedPaymentRequestAmounts()
{
    for (auto* request : {m_current_payment_request, m_detail_payment_request}) {
        if (request && !request->id().isEmpty()) {
            request->setReceivedAmountSatoshi(receivedPaymentRequestAmount(request->address()));
        }
    }
}

void WalletQmlModel::usePaymentRequestAsTemplate(const QString& request_id)
{
    if (!m_current_payment_request || !m_receive_requests) return;
    const auto entry = m_receive_requests->entryById(request_id);
    if (!entry) return;
    const CTxDestination destination = DecodeDestination(entry->recipient.address);

    // A repeated request starts with a fresh receiving address, allocated by
    // the Receive page (including its normal wallet-unlock flow).
    m_receiving_address->clear();
    savePersistedReceiveAddress({});
    m_current_payment_request->clear();
    m_current_payment_request->setLabel(QString::fromStdString(entry->recipient.label));
    m_current_payment_request->setMessage(QString::fromStdString(entry->recipient.message));
    m_current_payment_request->setNoteSelf(QString::fromStdString(entry->recipient.noteSelf));
    m_current_payment_request->amount()->setSatoshi(entry->recipient.amount);
    m_current_payment_request->setAddressType(OutputTypeIdFromDestination(destination));

    // Toggle isEditing to re-trigger QML input sync with populated values
    m_current_payment_request->setIsEditing(false);
    m_current_payment_request->setIsEditing(true);
}

unsigned int WalletQmlModel::nextPaymentRequestId() const
{
    if (!m_receive_requests) return 1;
    const int64_t max_id = m_receive_requests->maxId();
    if (max_id <= 0 || max_id >= std::numeric_limits<unsigned int>::max() - 1) return 1;
    return static_cast<unsigned int>(max_id + 1);
}

void WalletQmlModel::applyPersistedPaymentRequestNoteUpdates(const std::vector<QmlRecentRequestEntry>& updated_entries)
{
    if (!m_receive_requests) return;
    for (const auto& entry : updated_entries) {
        const QString request_id = QString::number(entry.id);
        const QString label = QString::fromStdString(entry.recipient.noteSelf);
        m_receive_requests->prependOrReplace(entry);
        if (m_detail_payment_request && m_detail_payment_request->id() == request_id) {
            m_detail_payment_request->setNoteSelf(label);
        }
        if (m_current_payment_request && m_current_payment_request->id() == request_id &&
            !m_current_payment_request->isEditing()) {
            m_current_payment_request->setNoteSelf(label);
        }
    }
}

bool WalletQmlModel::setAddressLabel(const QString& address, const QString& label)
{
    if (!m_session || address.isEmpty()) return false;
    const CTxDestination destination{DecodeDestination(address.toStdString())};
    if (!IsValidDestination(destination)) return false;

    std::vector<QmlRecentRequestEntry> entries_to_sync;
    if (m_receive_requests) {
        for (QmlRecentRequestEntry entry : m_receive_requests->entriesForAddress(address)) {
            if (QString::fromStdString(entry.recipient.noteSelf) == label) continue;
            entry.recipient.noteSelf = label.toStdString();
            entries_to_sync.push_back(std::move(entry));
        }
    }

    const QPointer<WalletQmlModel> guard{this};
    return m_session->postCore(
        [guard, destination, address, label,
         entries = std::move(entries_to_sync)](interfaces::Wallet& wallet) mutable {
            if (!WriteAddressBookLabelOnStrand(wallet, address, label)) return;
            std::vector<QmlRecentRequestEntry> persisted;
            for (auto& entry : entries) {
                if (wallet.setAddressReceiveRequest(destination, QString::number(entry.id).toStdString(),
                                                    ReceiveRequestHistoryModel::SerializeEntry(entry))) {
                    persisted.push_back(std::move(entry));
                }
            }
            guithread::PostToGui([guard, persisted = std::move(persisted)]() mutable {
                if (!guard || guard->m_stopping) return;
                guard->applyPersistedPaymentRequestNoteUpdates(persisted);
                guard->refreshReceiveRequestPayments();
            });
        });
}

void WalletQmlModel::syncPaymentRequestNoteToAddress(const QString& address, const QString& label)
{
    if (!m_session || !m_receive_requests) return;
    const CTxDestination destination{DecodeDestination(address.toStdString())};
    if (!IsValidDestination(destination)) return;

    std::vector<QmlRecentRequestEntry> entries_to_sync;
    for (QmlRecentRequestEntry entry : m_receive_requests->entriesForAddress(address)) {
        if (QString::fromStdString(entry.recipient.noteSelf) == label) continue;
        entry.recipient.noteSelf = label.toStdString();
        entries_to_sync.push_back(std::move(entry));
    }

    refreshReceiveRequestPayments();
    if (entries_to_sync.empty()) return;

    const QPointer<WalletQmlModel> guard{this};
    m_session->postCore([guard, destination, entries = std::move(entries_to_sync)](interfaces::Wallet& wallet) mutable {
        std::vector<QmlRecentRequestEntry> persisted;
        for (auto& entry : entries) {
            if (wallet.setAddressReceiveRequest(destination, QString::number(entry.id).toStdString(),
                                                ReceiveRequestHistoryModel::SerializeEntry(entry))) {
                persisted.push_back(std::move(entry));
            }
        }
        if (persisted.empty()) return;
        guithread::PostToGui([guard, persisted = std::move(persisted)]() mutable {
            if (!guard || guard->m_stopping) return;
            guard->applyPersistedPaymentRequestNoteUpdates(persisted);
        });
    });
}

void WalletQmlModel::scheduleFeeEstimates()
{
    if (m_updating_maximum || m_fee_estimation_timer == nullptr) {
        return;
    }
    m_fee_estimation_timer->stop();

    // Until a destination is entered, show the gross remainder. A valid
    // address enables the sendall preview, which replaces it with the net amount.
    if (m_session && m_maximum_recipient && m_maximum_recipient->address()->address().isEmpty()) {
        CAmount remainder = availableBalanceForCurrentControl();
        for (const auto* recipient : m_send_recipients->recipients()) {
            if (recipient != m_maximum_recipient) remainder -= recipient->cAmount();
        }
        QScopedValueRollback<bool> updating{m_updating_maximum, true};
        m_maximum_recipient->amount()->setSatoshi(std::max(CAmount{0}, remainder));
        refreshBalance();
    }

    if (!m_session || !m_send_recipients || !BuildRecipients(*m_send_recipients, m_maximum_recipient).has_value()) {
        clearFeeEstimates();
        return;
    }

    ++m_fee_estimate_request_id;

    bool estimates_changed{!m_fee_estimates.isEmpty()};
    bool custom_estimate_changed{m_custom_fee_estimate.has_value()};
    if (estimates_changed) {
        m_fee_estimates.clear();
    }
    if (custom_estimate_changed) {
        m_custom_fee_estimate.reset();
    }
    if (estimates_changed || custom_estimate_changed) {
        Q_EMIT estimatedFeeChanged();
        Q_EMIT sendAmountExhaustsBalanceChanged();
    }

    bool pending_changed{!m_fee_estimate_pending};
    if (pending_changed) {
        m_fee_estimate_pending = true;
        Q_EMIT feeEstimatePendingChanged();
    }

    if (estimates_changed || custom_estimate_changed || pending_changed) {
        ++m_fee_estimate_revision;
        Q_EMIT feeEstimateRevisionChanged();
    }

    m_fee_estimation_timer->start();
}

void WalletQmlModel::requestFeeEstimatesNow()
{
    if (!m_session || !m_send_recipients) {
        clearFeeEstimates();
        return;
    }

    const auto recipients = BuildRecipients(*m_send_recipients, m_maximum_recipient);
    if (!recipients.has_value()) {
        clearFeeEstimates();
        return;
    }

    const int remainder_index = m_send_recipients->recipients().indexOf(m_maximum_recipient);
    const quint64 request_id = ++m_fee_estimate_request_id;
    const wallet::CCoinControl base_coin_control{m_coin_control};
    const OutputType preview_change_type{base_coin_control.m_change_type.value_or(m_session->defaultAddressType())};
    const bool custom_fee_enabled{m_custom_fee_enabled};
    const std::optional<CAmount> custom_fee_rate_per_kvb{
        ParseCustomFeeRatePerKvB(m_custom_fee_rate, MinimumCustomFeeRatePerKvB(m_session.get()))};
    if (!m_session || !m_fee_estimate_task) return;

    if (!m_fee_estimate_pending) {
        m_fee_estimate_pending = true;
        Q_EMIT feeEstimatePendingChanged();
        ++m_fee_estimate_revision;
        Q_EMIT feeEstimateRevisionChanged();
    }

    struct FeeEstimateResult {
        QHash<unsigned int, SendFeePreview> estimates;
        std::optional<SendFeePreview> custom_estimate;
        CAmount balance{0};
        CAmount available_balance{0};
        std::optional<CAmount> selected_available_balance;
    };

    const quint64 selected_revision = m_selected_balance_revision;
    m_session->run(*m_fee_estimate_task, [remainder_index, recipients = *recipients, base_coin_control, preview_change_type, custom_fee_enabled, custom_fee_rate_per_kvb](interfaces::Wallet& wallet, const std::atomic_bool& cancelled) {
        FeeEstimateResult out;

        if (cancelled.load(std::memory_order_acquire)) {
            return out;
        }

        out.balance = wallet.getBalance();
        out.available_balance = wallet.getAvailableBalance(wallet::CCoinControl{});
        if (base_coin_control.HasSelected()) {
            out.selected_available_balance = wallet.getAvailableBalance(base_coin_control);
        }

        for (const unsigned int target : STANDARD_FEE_TARGETS) {
            if (cancelled.load(std::memory_order_acquire)) break;
            if (const auto estimate = EstimatePreviewFee(wallet,
                                                         recipients,
                                                         base_coin_control,
                                                         preview_change_type,
                                                         target, remainder_index)) {
                out.estimates.insert(target, *estimate);
            }
        }

        if (!cancelled.load(std::memory_order_acquire) && custom_fee_enabled && custom_fee_rate_per_kvb.has_value()) {
            if (const auto estimate = EstimateCustomPreviewFee(wallet,
                                                               recipients,
                                                               base_coin_control,
                                                               preview_change_type,
                                                               *custom_fee_rate_per_kvb, remainder_index)) {
                out.custom_estimate = *estimate;
            }
        }

        return out;
    }, [this, request_id, selected_revision](FeeEstimateResult result) {
        bool balances_changed{false};
        bool selected_changed{false};
        if (request_id == m_fee_estimate_request_id) {
            balances_changed = (m_cached_balance != result.balance || m_cached_available_balance != result.available_balance);
            if (selected_revision == m_selected_balance_revision && result.selected_available_balance.has_value()) {
                selected_changed = (m_cached_selected_available_balance != result.selected_available_balance);
                m_cached_selected_available_balance = result.selected_available_balance;
            }
            if (balances_changed) {
                m_cached_balance = result.balance;
                m_cached_available_balance = result.available_balance;
            }
        }
        applyFeeEstimates(result.estimates, result.custom_estimate, request_id);
        if (balances_changed) {
            Q_EMIT balanceChanged();
        }
        if (balances_changed || selected_changed) {
            Q_EMIT sendAmountExhaustsBalanceChanged();
        }
    }, [this, request_id](std::exception_ptr) {
        applyFeeEstimates({}, {}, request_id);
    });
}

void WalletQmlModel::applyFeeEstimates(const QHash<unsigned int, SendFeePreview>& estimates,
                                       const std::optional<SendFeePreview>& custom_estimate,
                                       const quint64 request_id)
{
    if (request_id != m_fee_estimate_request_id) {
        return;
    }

    bool estimates_changed{m_fee_estimates != estimates};
    bool custom_estimate_changed{m_custom_fee_estimate != custom_estimate};
    if (estimates_changed) {
        m_fee_estimates = estimates;
    }
    if (custom_estimate_changed) {
        m_custom_fee_estimate = custom_estimate;
    }
    updateMaximumAmount();
    if (estimates_changed || custom_estimate_changed) {
        Q_EMIT estimatedFeeChanged();
        Q_EMIT sendAmountExhaustsBalanceChanged();
    }

    bool pending_changed{m_fee_estimate_pending};
    if (pending_changed) {
        m_fee_estimate_pending = false;
        Q_EMIT feeEstimatePendingChanged();
    }

    if (estimates_changed || custom_estimate_changed || pending_changed) {
        ++m_fee_estimate_revision;
        Q_EMIT feeEstimateRevisionChanged();
    }
}

void WalletQmlModel::clearFeeEstimates()
{
    ++m_fee_estimate_request_id;

    bool estimates_changed{!m_fee_estimates.isEmpty()};
    bool custom_estimate_changed{m_custom_fee_estimate.has_value()};
    if (estimates_changed) {
        m_fee_estimates.clear();
    }
    if (custom_estimate_changed) {
        m_custom_fee_estimate.reset();
    }
    if (estimates_changed || custom_estimate_changed) {
        Q_EMIT estimatedFeeChanged();
        Q_EMIT sendAmountExhaustsBalanceChanged();
    }

    bool pending_changed{m_fee_estimate_pending};
    if (pending_changed) {
        m_fee_estimate_pending = false;
        Q_EMIT feeEstimatePendingChanged();
    }

    if (estimates_changed || custom_estimate_changed || pending_changed) {
        ++m_fee_estimate_revision;
        Q_EMIT feeEstimateRevisionChanged();
    }
}

bool WalletQmlModel::prepareTransaction()
{
    return prepareTransactionInternal(std::nullopt);
}

bool WalletQmlModel::prepareTransactionWithPassphrase(const QString& passphrase)
{
    return prepareTransactionInternal(std::optional<SecureString>{QmlUtil::SecureStringFromQString(passphrase)});
}

bool WalletQmlModel::prepareTransactionInternal(std::optional<SecureString> passphrase)
{
    auto clear_passphrase = [&passphrase] {
        if (passphrase.has_value()) {
            QmlUtil::ClearSecureString(*passphrase);
            passphrase.reset();
        }
    };
    auto fail_sync = [this, &clear_passphrase](const QString& error, bool needs_unlock = false) {
        clear_passphrase();
        setTransactionStatus(error, needs_unlock);
        Q_EMIT prepareTransactionFinished(false, needs_unlock, error);
        return false;
    };

    clearTransactionStatus();
    if (m_session && !available()) {
        return fail_sync(tr("This wallet is closing."));
    }
    if (!m_session || !m_send_task || !m_send_recipients || m_send_recipients->recipients().empty()) {
        return fail_sync(tr("Enter at least one valid recipient to continue."));
    }
    if (!m_send_recipients->allValid()) {
        return fail_sync(m_send_recipients->validationError());
    }

    const auto vec_send = BuildRecipients(*m_send_recipients, m_maximum_recipient);
    if (!vec_send.has_value()) {
        return fail_sync(tr("Enter at least one valid recipient to continue."));
    }

    CAmount total = 0;
    for (const auto& recipient : *vec_send) {
        total += recipient.nAmount;
    }

    wallet::CCoinControl coin_control{m_coin_control};
    ApplySelectedInputsPolicy(coin_control, m_session->avoidReuse());
    if (m_custom_fee_enabled) {
        const auto custom_fee_rate_per_kvb = ParseCustomFeeRatePerKvB(m_custom_fee_rate, MinimumCustomFeeRatePerKvB(m_session.get()));
        if (!custom_fee_rate_per_kvb.has_value()) {
            return fail_sync(QString{});
        }
        coin_control.m_confirm_target.reset();
        coin_control.m_feerate = CFeeRate{*custom_fee_rate_per_kvb};
        coin_control.fOverrideFeeRate = true;
    } else {
        coin_control.m_feerate.reset();
        if (!coin_control.m_confirm_target.has_value()) {
            coin_control.m_confirm_target = DEFAULT_STANDARD_FEE_TARGET;
        }
        ApplyRegtestStaticFeeOverride(coin_control);
    }

    const int maximum_index = m_maximum_recipient ? m_send_recipients->recipients().indexOf(m_maximum_recipient) : -1;
    QSet<QString> reviewed_addresses;
    for (const auto* recipient : m_send_recipients->recipients()) {
        if (recipient) reviewed_addresses.insert(recipient->address()->address());
    }
    const unsigned int review_target_blocks = feeTargetBlocks();
    const QString review_fee_rate = estimatedFeeRate();

    struct PrepareResult {
        bool ok{false};
        bool needs_unlock{false};
        bool refresh_security{false};
        QString error;
        CTransactionRef tx;
        CAmount fee{0};
        std::optional<unsigned int> change_pos;
        bool sweeps_wallet{false};
        QVariantMap raw_flow;
    };

    const QPointer<WalletQmlModel> guard{this};
    auto secret = std::make_shared<std::optional<SecureString>>(std::move(passphrase));
    const bool accepted = m_session->run(*m_send_task,
        [guard, vec_send = *vec_send, coin_control, total, maximum_index,
         reviewed_addresses = std::move(reviewed_addresses), secret](interfaces::Wallet& wallet) mutable -> PrepareResult {
            PrepareResult out;
            if (!wallet.privateKeysDisabled() && wallet.isCrypted() && wallet.isLocked() && !secret->has_value()) {
                out.needs_unlock = true;
                out.refresh_security = true;
                out.error = tr("Enter your wallet password to prepare this transaction.");
                return out;
            }

            bool relock{false};
            if (secret->has_value()) {
                const auto unlock_res = TryUnlockWithPassphrase(wallet, **secret);
                secret->reset();
                if (unlock_res == WalletUnlockResult::IncorrectPassphrase) {
                    out.error = tr("The wallet password you entered was incorrect.");
                    return out;
                }
                if (unlock_res == WalletUnlockResult::UnlockedNowRelockRequired) {
                    relock = true;
                    out.refresh_security = true;
                }
            }
            WalletRelockGuard relock_guard{wallet, [guard] {
                guithread::PostToGui([guard] {
                    if (guard && !guard->m_stopping) guard->refreshSecurityState();
                });
            }, relock};

            const CAmount balance = wallet.getAvailableBalance(coin_control);
            if (maximum_index < 0 && balance < total) {
                relock_guard.relock();
                out.error = coin_control.HasSelected()
                    ? tr("Selected inputs do not cover the amount plus fee")
                    : tr("The wallet does not have enough balance for this transaction.");
                return out;
            }

            const bool sign = !wallet.privateKeysDisabled();
            const auto result = maximum_index >= 0
                ? CreateSendAllTransaction(wallet, vec_send, coin_control, maximum_index, sign)
                : wallet.createTransaction(vec_send, coin_control, sign, /*change_pos=*/std::nullopt);
            if (!result) {
                relock_guard.relock();
                out.error = LocalizedString(util::ErrorString(result));
                return out;
            }

            out.ok = true;
            out.tx = result->tx;
            out.fee = result->fee;
            out.change_pos = result->change_pos;
            out.sweeps_wallet = !result->change_pos && TransactionSweepsAvailableFunds(wallet, *result->tx, coin_control);
            out.raw_flow = BuildRawTransactionFlowOnStrand(wallet, result->tx, /*psbt=*/nullptr, reviewed_addresses);
            relock_guard.relock();
            return out;
        },
        [this, maximum_index, review_target_blocks, review_fee_rate](PrepareResult out) {
            if (m_stopping) return;
            if (out.refresh_security) refreshSecurityState();
            if (!out.ok || !out.tx) {
                setTransactionStatus(out.error, out.needs_unlock);
                Q_EMIT prepareTransactionFinished(false, out.needs_unlock, out.error);
                return;
            }
            if (maximum_index >= 0 && m_maximum_recipient && m_send_recipients &&
                maximum_index < m_send_recipients->recipients().size() &&
                static_cast<size_t>(maximum_index) < out.tx->vout.size()) {
                // Fee estimates can change between editing and opening review.
                // Show the recipient's actual output amount in the review as well.
                QScopedValueRollback<bool> updating{m_updating_maximum, true};
                m_maximum_recipient->amount()->setSatoshi(out.tx->vout[maximum_index].nValue);
            }
            delete m_current_transaction;
            m_current_transaction = new WalletQmlModelTransaction(m_send_recipients, this);
            m_current_psbt.reset();
            m_current_transaction_raw_flow = std::move(out.raw_flow);
            m_current_transaction_source = CurrentTransactionSource::SendDraft;
            m_current_transaction_sweeps_wallet = out.sweeps_wallet;
            m_current_transaction_can_send = true;
            m_current_transaction_can_broadcast = false;
            m_current_transaction_review_message.clear();
            m_current_transaction->setWtx(out.tx);
            if (!m_current_transaction->captureReviewedRecipients(*m_send_recipients)) {
                delete m_current_transaction;
                m_current_transaction = nullptr;
                m_current_transaction_raw_flow.clear();
                m_current_transaction_can_send = false;
                const QString err = tr("Unable to match the prepared transaction's recipients.");
                setTransactionStatus(err);
                Q_EMIT prepareTransactionFinished(false, false, err);
                return;
            }
            m_current_transaction->setTransactionFee(out.fee);
            m_current_transaction->setReviewFeeDetails(review_target_blocks, review_fee_rate);
            if (maximum_index >= 0) {
                m_current_transaction->reassignAmounts(
                    out.change_pos ? static_cast<int>(*out.change_pos) : -1);
            }
            m_current_transaction->setDisplayUnit(m_display_unit);
            Q_EMIT currentTransactionChanged();
            Q_EMIT prepareTransactionFinished(true, false, {});
        },
        [this](std::exception_ptr) {
            if (m_stopping) return;
            const QString err = tr("Failed to prepare transaction.");
            setTransactionStatus(err);
            Q_EMIT prepareTransactionFinished(false, false, err);
        });

    if (!accepted) {
        if (secret && secret->has_value()) {
            QmlUtil::ClearSecureString(**secret);
            secret->reset();
        }
        const QString err = tr("Another transaction operation is already in progress.");
        setTransactionStatus(err);
        Q_EMIT prepareTransactionFinished(false, false, err);
        return false;
    }
    return true;
}

void WalletQmlModel::approveExternalSignerTransaction()
{
    if (!available() || !m_session || !m_external_signer_task || !m_current_transaction) {
        Q_EMIT externalSignerApprovalFailed(tr("External signer not available."), true);
        return;
    }

    CTransactionRef& current_tx = m_current_transaction->getWtx();
    if (!current_tx) {
        Q_EMIT externalSignerApprovalFailed(tr("Couldn't prepare transaction for external signing."), false);
        return;
    }

    CMutableTransaction empty_tx;
    PartiallySignedTransaction initial_psbt{empty_tx, /*version=*/0};
    if (m_current_psbt) {
        initial_psbt = *m_current_psbt;
    } else {
        CMutableTransaction unsigned_tx{*current_tx};
        ClearTransactionInputScripts(unsigned_tx);
        initial_psbt = PartiallySignedTransaction{unsigned_tx, /*version=*/0};
    }

    struct ApprovalResult {
        enum class Outcome { Succeeded, Partial, Failed } outcome{Outcome::Failed};
        std::unique_ptr<PartiallySignedTransaction> psbt;
        CTransactionRef signed_tx;
        QString error;
        bool signer_not_found{false};
    };

    m_session->run(*m_external_signer_task, [psbtx = std::move(initial_psbt)](interfaces::Wallet& wallet) mutable -> ApprovalResult {
        ApprovalResult out;
        if (!wallet.hasExternalSigner()) {
            out.error = tr("External signer not available.");
            out.signer_not_found = true;
            return out;
        }
        try {
            bool complete{false};
            const auto draft_err = wallet.fillPSBT({.sign = false, .bip32_derivs = true},
                /*n_signed=*/nullptr, psbtx, complete);
            if (draft_err) {
                out.error = PsbtQmlModel::PsbtErrorText(*draft_err);
                out.signer_not_found = *draft_err == common::PSBTError::EXTERNAL_SIGNER_NOT_FOUND;
                return out;
            }

            if (!complete) {
                const auto sign_err = wallet.fillPSBT({.sign = true, .bip32_derivs = true},
                    /*n_signed=*/nullptr, psbtx, complete);
                if (sign_err) {
                    out.signer_not_found = *sign_err == common::PSBTError::EXTERNAL_SIGNER_NOT_FOUND;
                    switch (*sign_err) {
                    case common::PSBTError::EXTERNAL_SIGNER_NOT_FOUND:
                        out.error = tr("External signer not found. Connect one device and try again.");
                        break;
                    case common::PSBTError::EXTERNAL_SIGNER_FAILED:
                        out.error = tr("External signer failed to sign. Try again.");
                        break;
                    default:
                        out.error = PsbtQmlModel::PsbtErrorText(*sign_err);
                        break;
                    }
                    return out;
                }
            }

            CMutableTransaction signed_tx;
            if (!FinalizeAndExtractPSBT(psbtx, signed_tx)) {
                out.outcome = ApprovalResult::Outcome::Partial;
                out.psbt = std::make_unique<PartiallySignedTransaction>(std::move(psbtx));
                return out;
            }

            out.outcome = ApprovalResult::Outcome::Succeeded;
            out.psbt = std::make_unique<PartiallySignedTransaction>(std::move(psbtx));
            out.signed_tx = MakeTransactionRef(std::move(signed_tx));
            return out;
        } catch (const std::runtime_error& err) {
            out.error = QString::fromStdString(err.what());
            return out;
        }
    }, [this](ApprovalResult out) {
        if (m_stopping || !m_current_transaction) return;
        if (out.outcome == ApprovalResult::Outcome::Failed) {
            Q_EMIT externalSignerApprovalFailed(out.error, out.signer_not_found);
            return;
        }
        if (out.outcome == ApprovalResult::Outcome::Partial) {
            m_current_psbt = std::move(out.psbt);
            m_current_transaction_can_send = false;
            m_current_transaction_can_broadcast = false;
            m_current_transaction_review_message = tr("Signed on external signer. More signatures are required.");
            Q_EMIT currentTransactionChanged();
            Q_EMIT externalSignerApprovalPartiallySucceeded();
            return;
        }
        m_current_psbt = std::move(out.psbt);
        m_current_transaction->setWtx(out.signed_tx);
        m_current_transaction_can_send = true;
        m_current_transaction_can_broadcast = false;
        m_current_transaction_review_message.clear();
        Q_EMIT currentTransactionChanged();
        Q_EMIT externalSignerApprovalSucceeded();
    }, [this](std::exception_ptr) {
        if (!m_stopping) Q_EMIT externalSignerApprovalFailed(tr("External signer failed to sign. Try again."), false);
    });
}

bool WalletQmlModel::sendTransaction()
{
    return sendTransactionInternal();
}

bool WalletQmlModel::sendTransactionWithPassphrase(const QString& passphrase)
{
    return sendTransactionInternal(std::optional<SecureString>{QmlUtil::SecureStringFromQString(passphrase)});
}

bool WalletQmlModel::broadcastCurrentTransaction()
{
    auto fail_sync = [this](const QString& error) {
        setTransactionStatus(error);
        Q_EMIT broadcastTransactionFinished(false, {}, error);
        return false;
    };

    clearTransactionStatus();
    if (m_session && !available()) {
        return fail_sync(tr("This wallet is closing."));
    }
    if (m_broadcast_pending) {
        return fail_sync(tr("A transaction broadcast is already in progress."));
    }
    if (!m_node_session || !m_current_transaction || !m_current_psbt || !m_current_transaction_can_broadcast) {
        return fail_sync(tr("This transaction is not ready to broadcast."));
    }

    PartiallySignedTransaction psbt{*m_current_psbt};
    const node::PSBTAnalysis analysis{node::AnalyzePSBT(psbt)};
    if (!analysis.fee || *analysis.fee < 0) {
        return fail_sync(tr("The transaction fee is missing or invalid."));
    }

    CMutableTransaction mutable_tx;
    if (!FinalizeAndExtractPSBT(psbt, mutable_tx)) {
        return fail_sync(tr("This transaction is not fully signed."));
    }

    const CTransactionRef tx{MakeTransactionRef(std::move(mutable_tx))};
    m_broadcast_pending = true;
    const QPointer<WalletQmlModel> guard{this};
    const bool posted = m_node_session->postNode([guard, tx](interfaces::Node& node) {
        std::string error_string;
        const node::TransactionError error{
            node.broadcastTransaction(tx, node::DEFAULT_MAX_RAW_TX_FEE_RATE.GetFeePerK(), node::DEFAULT_MAX_RAW_TX_FEE_RATE, error_string)};
        QString error_message;
        if (error != node::TransactionError::OK) {
            error_message = QString::fromStdString(common::TransactionErrorString(error).translated);
            if (!error_string.empty()) {
                error_message += QStringLiteral(": ") + QString::fromStdString(error_string);
            }
            error_message = tr("Transaction broadcast failed: %1").arg(error_message);
        }
        guithread::PostToGui([guard, tx, error, error_message] {
            if (!guard) return;
            guard->m_broadcast_pending = false;
            if (guard->m_stopping) return;
            if (error != node::TransactionError::OK) {
                guard->setTransactionStatus(error_message);
                Q_EMIT guard->broadcastTransactionFinished(false, {}, error_message);
                return;
            }
            const QString txid = QString::fromStdString(tx->GetHash().GetHex());
            if (guard->m_current_transaction) {
                guard->m_current_transaction->setWtx(tx);
            }
            guard->m_current_psbt.reset();
            guard->m_current_transaction_source = CurrentTransactionSource::None;
            guard->m_current_transaction_can_send = false;
            guard->m_current_transaction_can_broadcast = false;
            guard->m_current_transaction_review_message.clear();
            guard->clearTransactionStatus();
            guard->clearSelectedCoins();
            Q_EMIT guard->currentTransactionChanged();
            Q_EMIT guard->broadcastTransactionFinished(true, txid, {});
        });
    });
    if (!posted) {
        m_broadcast_pending = false;
        return fail_sync(tr("Node is shutting down."));
    }
    return true;
}

bool WalletQmlModel::sendTransactionInternal(std::optional<SecureString> passphrase)
{
    auto clear_passphrase = [&passphrase] {
        if (passphrase.has_value()) {
            QmlUtil::ClearSecureString(*passphrase);
            passphrase.reset();
        }
    };
    auto fail_sync = [this, &clear_passphrase](const QString& error, bool needs_unlock = false) {
        clear_passphrase();
        setTransactionStatus(error, needs_unlock);
        Q_EMIT sendTransactionFinished(false, {}, needs_unlock, error);
        return false;
    };

    clearTransactionStatus();
    if (m_session && !available()) {
        return fail_sync(tr("This wallet is closing."));
    }
    if (!m_session || !m_send_task || !m_current_transaction) {
        return fail_sync(tr("Review a transaction before sending it."));
    }

    const bool has_psbt = m_current_psbt != nullptr;
    if (has_psbt && !m_current_transaction_can_send) {
        return fail_sync(m_current_transaction_review_message.isEmpty()
            ? tr("This transaction cannot be sent from this wallet.")
            : m_current_transaction_review_message);
    }

    CTransactionRef prepared_tx;
    std::unique_ptr<PartiallySignedTransaction> psbt_copy;
    if (has_psbt) {
        psbt_copy = std::make_unique<PartiallySignedTransaction>(*m_current_psbt);
    } else {
        clear_passphrase();
        prepared_tx = m_current_transaction->getWtx();
        if (!prepared_tx) {
            return fail_sync(tr("Review a transaction before sending it."));
        }
    }

    const QMap<QString, QString> recipient_labels =
        (m_current_transaction_source == CurrentTransactionSource::SendDraft)
            ? m_current_transaction->recipientLabels()
            : QMap<QString, QString>{};

    struct SendResult {
        bool ok{false};
        bool needs_unlock{false};
        bool refresh_security{false};
        bool from_psbt{false};
        QString error;
        CTransactionRef signed_tx;
    };

    const QPointer<WalletQmlModel> guard{this};
    auto secret = std::make_shared<std::optional<SecureString>>(std::move(passphrase));
    auto psbt_shared = std::shared_ptr<PartiallySignedTransaction>(std::move(psbt_copy));

    const bool accepted = m_session->run(*m_send_task,
        [guard, has_psbt, prepared_tx, psbt_shared, recipient_labels, secret](interfaces::Wallet& wallet) mutable -> SendResult {
            SendResult out;
            out.from_psbt = has_psbt;
            auto clear_secret = [&secret] {
                if (secret && secret->has_value()) {
                    QmlUtil::ClearSecureString(**secret);
                    secret->reset();
                }
            };

            if (has_psbt && psbt_shared) {
                PartiallySignedTransaction psbt{*psbt_shared};
                CMutableTransaction mutable_tx;
                PartiallySignedTransaction finalized_psbt{psbt};
                bool complete{FinalizeAndExtractPSBT(finalized_psbt, mutable_tx)};

                if (!complete) {
                    if (wallet.privateKeysDisabled() && !wallet.hasExternalSigner()) {
                        clear_secret();
                        out.error = tr("This wallet cannot sign transactions.");
                        return out;
                    }
                    if (!wallet.privateKeysDisabled() && wallet.isCrypted() && wallet.isLocked() && !secret->has_value()) {
                        out.needs_unlock = true;
                        out.refresh_security = true;
                        out.error = tr("Enter your wallet password to send this transaction.");
                        return out;
                    }

                    bool relock{false};
                    if (secret->has_value()) {
                        const auto unlock_res = TryUnlockWithPassphrase(wallet, **secret);
                        secret->reset();
                        if (unlock_res == WalletUnlockResult::IncorrectPassphrase) {
                            out.error = tr("The wallet password you entered was incorrect.");
                            return out;
                        }
                        if (unlock_res == WalletUnlockResult::UnlockedNowRelockRequired) {
                            relock = true;
                            out.refresh_security = true;
                        }
                    }
                    WalletRelockGuard relock_guard{wallet, [guard] {
                        guithread::PostToGui([guard] {
                            if (guard && !guard->m_stopping) guard->refreshSecurityState();
                        });
                    }, relock};

                    size_t signed_inputs{0};
                    const std::optional<common::PSBTError> fill_error{
                        wallet.fillPSBT({.sign = true, .bip32_derivs = true}, &signed_inputs, psbt, complete)};
                    if (fill_error) {
                        out.error = PsbtQmlModel::PsbtErrorText(*fill_error);
                        return out;
                    }
                    if (!complete || !FinalizeAndExtractPSBT(psbt, mutable_tx)) {
                        out.error = tr("Only PSBTs this wallet can fully sign are supported right now.");
                        return out;
                    }
                    relock_guard.relock();
                } else {
                    clear_secret();
                }

                const CTransactionRef signed_tx{MakeTransactionRef(std::move(mutable_tx))};
                wallet.commitTransaction(/*tx=*/signed_tx, /*messages=*/{});
                if (!CheckCommittedTxAccepted(wallet, signed_tx->GetHash())) {
                    out.error = tr("The transaction was saved to the wallet, but could not be broadcast to the mempool.");
                    return out;
                }
                SaveSentRecipientLabelsOnStrand(wallet, recipient_labels);
                out.ok = true;
                out.signed_tx = signed_tx;
                return out;
            }

            clear_secret();
            if (wallet.privateKeysDisabled() && !wallet.hasExternalSigner()) {
                out.error = tr("This wallet cannot sign transactions.");
                return out;
            }

            wallet.commitTransaction(/*tx=*/prepared_tx, /*messages=*/{});
            if (!CheckCommittedTxAccepted(wallet, prepared_tx->GetHash())) {
                out.error = tr("The transaction was saved to the wallet, but could not be broadcast to the mempool.");
                return out;
            }
            SaveSentRecipientLabelsOnStrand(wallet, recipient_labels);
            out.ok = true;
            out.signed_tx = prepared_tx;
            return out;
        },
        [this](SendResult out) {
            if (m_stopping) return;
            if (out.refresh_security) refreshSecurityState();
            if (!out.ok || !out.signed_tx) {
                setTransactionStatus(out.error, out.needs_unlock);
                Q_EMIT sendTransactionFinished(false, {}, out.needs_unlock, out.error);
                return;
            }
            const QString txid = QString::fromStdString(out.signed_tx->GetHash().GetHex());
            if (out.from_psbt) {
                if (m_current_transaction) {
                    m_current_transaction->setWtx(out.signed_tx);
                }
                m_current_psbt.reset();
                m_current_transaction_source = CurrentTransactionSource::None;
                m_current_transaction_can_send = true;
                m_current_transaction_can_broadcast = false;
                m_current_transaction_review_message.clear();
            } else {
                m_current_transaction_source = CurrentTransactionSource::None;
            }
            clearTransactionStatus();
            clearSelectedCoins();
            Q_EMIT sendTransactionFinished(true, txid, false, {});
        },
        [this](std::exception_ptr) {
            if (m_stopping) return;
            const QString err = tr("Failed to send transaction.");
            setTransactionStatus(err);
            Q_EMIT sendTransactionFinished(false, {}, false, err);
        });

    if (!accepted) {
        if (secret && secret->has_value()) {
            QmlUtil::ClearSecureString(**secret);
            secret->reset();
        }
        const QString err = tr("Another transaction operation is already in progress.");
        setTransactionStatus(err);
        Q_EMIT sendTransactionFinished(false, {}, false, err);
        return false;
    }
    return true;
}

bool WalletQmlModel::importPsbtFromFile(const QString& path)
{
    auto fail_sync = [this](const QString& error) {
        if (m_imported_psbt_model && !error.isEmpty()) {
            m_imported_psbt_model->setError(error);
        }
        Q_EMIT psbtImportFinished(PsbtImportResult::PsbtUnsupported);
        return false;
    };

    clearTransactionStatus();
    if (!m_imported_psbt_model) {
        Q_EMIT psbtImportFinished(PsbtImportResult::PsbtUnsupported);
        return false;
    }
    if (m_session && !available()) {
        return fail_sync(tr("This wallet is closing."));
    }
    if (!m_session || !m_send_task) {
        return fail_sync(tr("No wallet is loaded."));
    }

    struct DraftRecipient {
        QString address;
        QString label;
        CAmount amount;
    };
    struct ImportResult {
        PsbtImportResult status{PsbtImportResult::PsbtUnsupported};
        QString error;
        QString matched_txid;
        std::vector<DraftRecipient> recipients;
        CTransactionRef analysis_tx;
        std::optional<CAmount> fee;
        std::unique_ptr<PartiallySignedTransaction> psbt;
        bool can_send{false};
        bool can_broadcast{false};
        QString review_message;
        QVariantMap raw_flow;
    };

    const bool accepted = m_session->run(*m_send_task,
        [path](interfaces::Wallet& wallet) -> ImportResult {
            ImportResult out;

            CMutableTransaction empty_tx;
            PartiallySignedTransaction psbt{empty_tx, /*version=*/0};
            const QString load_err{PsbtQmlModel::LoadPsbtFromFile(path, psbt)};
            if (!load_err.isEmpty()) {
                out.error = load_err;
                return out;
            }

            const auto unsigned_tx{psbt.GetUnsignedTx()};
            if (!unsigned_tx) {
                out.error = tr("The PSBT does not contain an unsigned transaction.");
                return out;
            }
            const Txid psbt_txid{unsigned_tx->GetHash()};
            interfaces::WalletTxStatus tx_status;
            int num_blocks{0};
            int64_t block_time{0};
            if (wallet.tryGetTxStatus(psbt_txid, tx_status, num_blocks, block_time)) {
                out.status = PsbtImportResult::TransactionAlreadyKnown;
                out.matched_txid = QString::fromStdString(psbt_txid.GetHex());
                return out;
            }

            if (unsigned_tx->vin.empty() || unsigned_tx->vout.empty()) {
                out.error = tr("The PSBT has no inputs or outputs.");
                return out;
            }
            if (psbt.inputs.size() != unsigned_tx->vin.size() || psbt.outputs.size() != unsigned_tx->vout.size()) {
                out.error = tr("The PSBT is malformed.");
                return out;
            }
            TxValidationState tx_state;
            if (!CheckTransaction(CTransaction(*unsigned_tx), tx_state)) {
                out.error = tr("The PSBT transaction is invalid.");
                return out;
            }

            const bool spends_only_wallet_inputs{std::all_of(unsigned_tx->vin.begin(), unsigned_tx->vin.end(), [&wallet](const CTxIn& input) {
                return wallet.txinIsMine(input);
            })};

            PartiallySignedTransaction analysis_psbt{psbt};
            bool complete{FinalizePSBT(analysis_psbt)};
            size_t could_sign{0};
            const std::optional<common::PSBTError> fill_error{
                wallet.fillPSBT({.sign = false, .bip32_derivs = false}, &could_sign, analysis_psbt, complete)};
            if (fill_error) {
                out.error = PsbtQmlModel::PsbtErrorText(*fill_error);
                return out;
            }
            complete = FinalizePSBT(analysis_psbt);
            if (complete) {
                CMutableTransaction finalized_tx;
                PartiallySignedTransaction extract_copy{analysis_psbt};
                if (FinalizeAndExtractPSBT(extract_copy, finalized_tx)) {
                    const Txid finalized_txid{finalized_tx.GetHash()};
                    if (finalized_txid != psbt_txid &&
                        wallet.tryGetTxStatus(finalized_txid, tx_status, num_blocks, block_time)) {
                        out.status = PsbtImportResult::TransactionAlreadyKnown;
                        out.matched_txid = QString::fromStdString(finalized_txid.GetHex());
                        return out;
                    }
                }
            }
            const auto analysis_tx{analysis_psbt.GetUnsignedTx()};
            if (!analysis_tx) {
                out.error = tr("The PSBT does not contain an unsigned transaction.");
                return out;
            }

            std::optional<std::pair<int, int>> multisig_sig_info;
            if (!complete) {
                for (size_t i{0}; i < analysis_psbt.inputs.size(); ++i) {
                    if (auto info{PsbtQmlModel::MultisigPsbtInputSigInfo(analysis_psbt, i)}) {
                        multisig_sig_info = info;
                        break;
                    }
                }
            }

            // Authenticate input UTXO amounts before trusting the PSBT fee (#1063).
            // Legacy (non-witness) inputs must provide a matching non_witness_utxo
            // or match a transaction known to this wallet.
            std::optional<CAmount> authenticated_fee;
            {
                CAmount input_total{0};
                CAmount output_total{0};
                bool all_inputs_authenticated{true};
                for (const CTxOut& output : analysis_tx->vout) {
                    if (!MoneyRange(output.nValue) || !MoneyRange(output_total + output.nValue)) {
                        all_inputs_authenticated = false;
                        break;
                    }
                    output_total += output.nValue;
                }
                for (size_t i{0}; all_inputs_authenticated && i < analysis_tx->vin.size(); ++i) {
                    const COutPoint& prevout = analysis_tx->vin[i].prevout;
                    const PSBTInput& psbt_in = analysis_psbt.inputs[i];
                    std::optional<CTxOut> utxo;
                    if (psbt_in.non_witness_utxo) {
                        if (psbt_in.non_witness_utxo->GetHash() == prevout.hash &&
                            prevout.n < psbt_in.non_witness_utxo->vout.size()) {
                            utxo = psbt_in.non_witness_utxo->vout[prevout.n];
                        }
                    } else if (!psbt_in.witness_utxo.IsNull()) {
                        const CScript& spk = psbt_in.witness_utxo.scriptPubKey;
                        int wit_version{0};
                        std::vector<unsigned char> wit_program;
                        const bool is_witness_script = spk.IsPayToWitnessScriptHash() || spk.IsPayToScriptHash() || spk.IsWitnessProgram(wit_version, wit_program);
                        if (is_witness_script) {
                            utxo = psbt_in.witness_utxo;
                        } else if (const auto prev_tx = wallet.getTx(prevout.hash);
                                   prev_tx && prevout.n < prev_tx->vout.size() &&
                                   prev_tx->vout[prevout.n] == psbt_in.witness_utxo) {
                            utxo = prev_tx->vout[prevout.n];
                        }
                    }
                    if (!utxo || !MoneyRange(utxo->nValue) || !MoneyRange(input_total + utxo->nValue)) {
                        all_inputs_authenticated = false;
                        break;
                    }
                    input_total += utxo->nValue;
                }
                if (all_inputs_authenticated && input_total >= output_total && MoneyRange(input_total - output_total)) {
                    authenticated_fee = input_total - output_total;
                }
            }

            const node::PSBTAnalysis analysis{node::AnalyzePSBT(analysis_psbt)};
            const std::optional<CAmount> effective_fee = authenticated_fee && analysis.fee && *analysis.fee >= 0
                ? authenticated_fee : std::nullopt;
            const bool fee_is_known{effective_fee.has_value()};
            const size_t unsigned_inputs{CountPSBTUnsignedInputs(analysis_psbt)};
            const bool wallet_has_signer{!wallet.privateKeysDisabled() || wallet.hasExternalSigner()};
            const bool can_send{fee_is_known && !multisig_sig_info && spends_only_wallet_inputs && (complete || (wallet_has_signer && unsigned_inputs > 0 && could_sign >= unsigned_inputs))};
            const bool can_broadcast{fee_is_known && complete};
            const QString review_message{
                !fee_is_known
                    ? tr("The transaction fee is missing or invalid. Add valid input information before broadcasting.")
                    : multisig_sig_info
                        ? tr("This transaction requires %1 of %2 signatures.").arg(multisig_sig_info->first).arg(multisig_sig_info->second)
                        : can_send || can_broadcast
                            ? QString{}
                            : tr("This wallet does not have the keys to sign this transaction.")};

            std::vector<DraftRecipient> external_recipients;
            std::vector<DraftRecipient> own_recipients;
            for (const CTxOut& output : analysis_tx->vout) {
                CTxDestination destination;
                if (!ExtractDestination(output.scriptPubKey, destination)) {
                    if (output.nValue == 0 && output.scriptPubKey.IsUnspendable()) {
                        continue;
                    }
                    out.error = tr("Only PSBTs with standard address outputs are supported right now.");
                    return out;
                }
                const QString address{QString::fromStdString(EncodeDestination(destination))};
                DraftRecipient rec{address, GetAddressLabelOnStrand(wallet, address), output.nValue};
                if (can_send && wallet.txoutIsMine(output)) {
                    own_recipients.push_back(std::move(rec));
                } else {
                    external_recipients.push_back(std::move(rec));
                }
            }

            // Support self-transfer / consolidation PSBTs whose displayable outputs
            // are all wallet-owned (#759).
            out.recipients = !external_recipients.empty() ? std::move(external_recipients) : std::move(own_recipients);
            CAmount recipient_total{0};
            QSet<QString> reviewed_addresses;
            for (const auto& rec : out.recipients) {
                reviewed_addresses.insert(rec.address);
                recipient_total += rec.amount;
            }

            if (out.recipients.empty()) {
                out.error = tr("The PSBT does not have any recipient outputs to review.");
                return out;
            }
            if (out.recipients.size() > 25) {
                out.error = tr("The PSBT has more recipients than this send flow supports.");
                return out;
            }
            if (recipient_total <= 0) {
                out.error = tr("The PSBT does not send a positive amount.");
                return out;
            }

            out.analysis_tx = MakeTransactionRef(*analysis_tx);
            out.fee = effective_fee;
            out.psbt = std::make_unique<PartiallySignedTransaction>(psbt);
            out.can_send = can_send;
            out.can_broadcast = can_broadcast;
            out.review_message = review_message;
            out.raw_flow = BuildRawTransactionFlowOnStrand(wallet, out.analysis_tx, out.psbt.get(), reviewed_addresses);
            out.status = can_send ? PsbtImportResult::WalletCanSign : PsbtImportResult::WalletCannotSign;
            return out;
        },
        [this](ImportResult out) {
            if (m_stopping || !m_imported_psbt_model) return;
            if (out.status == PsbtImportResult::TransactionAlreadyKnown) {
                m_imported_psbt_model->setMatchedTxid(out.matched_txid);
                Q_EMIT psbtImportFinished(PsbtImportResult::TransactionAlreadyKnown);
                return;
            }
            if (out.status == PsbtImportResult::PsbtUnsupported || !out.analysis_tx || !out.psbt) {
                m_imported_psbt_model->setError(out.error.isEmpty() ? tr("This PSBT is not supported yet.") : out.error);
                Q_EMIT psbtImportFinished(PsbtImportResult::PsbtUnsupported);
                return;
            }

            m_send_recipients->clear();
            for (size_t i{0}; i < out.recipients.size(); ++i) {
                if (i > 0) {
                    m_send_recipients->add();
                }
                SendRecipient* recipient{m_send_recipients->currentRecipient()};
                recipient->setAddress(out.recipients[i].address);
                recipient->setLabel(out.recipients[i].label);
                recipient->amount()->setSatoshi(out.recipients[i].amount);
                recipient->setMessage(QString());
            }
            m_send_recipients->setCurrentIndex(0);

            delete m_current_transaction;
            m_current_transaction = new WalletQmlModelTransaction(m_send_recipients, this);
            m_current_transaction->setWtx(out.analysis_tx);
            if (!m_current_transaction->captureReviewedRecipients(*m_send_recipients)) {
                delete m_current_transaction;
                m_current_transaction = nullptr;
                m_current_transaction_raw_flow.clear();
                m_imported_psbt_model->setError(tr("Unable to match the imported transaction's recipients."));
                Q_EMIT psbtImportFinished(PsbtImportResult::PsbtUnsupported);
                return;
            }
            if (out.fee) {
                m_current_transaction->setTransactionFee(*out.fee);
            }
            m_current_transaction->setDisplayUnit(m_display_unit);
            m_current_psbt = std::move(out.psbt);
            m_current_transaction_raw_flow = std::move(out.raw_flow);
            m_current_transaction_source = CurrentTransactionSource::ImportedPsbt;
            m_current_transaction_can_send = out.can_send;
            m_current_transaction_can_broadcast = out.can_broadcast;
            m_current_transaction_review_message = out.review_message;
            m_imported_psbt_model->clear();
            Q_EMIT currentTransactionChanged();
            Q_EMIT psbtImportFinished(out.status);
        },
        [this](std::exception_ptr) {
            if (m_stopping || !m_imported_psbt_model) return;
            m_imported_psbt_model->setError(tr("This PSBT is not supported yet."));
            Q_EMIT psbtImportFinished(PsbtImportResult::PsbtUnsupported);
        });

    if (!accepted) {
        return fail_sync(tr("Another transaction operation is already in progress."));
    }
    return true;
}

bool WalletQmlModel::saveCurrentTransactionAsPsbt(const QString& path)
{
    auto fail_sync = [this](const QString& error) {
        Q_EMIT psbtSaveFinished(error);
        return false;
    };

    if (m_session && !available()) {
        return fail_sync(tr("This wallet is closing."));
    }
    if (!m_session || !m_psbt_save_task || !m_current_transaction) {
        return fail_sync(tr("No transaction is prepared."));
    }
    CTransactionRef current_tx = m_current_transaction->getWtx();
    if (!current_tx) {
        return fail_sync(tr("No transaction is prepared."));
    }

    const bool has_psbt = m_current_psbt != nullptr;
    const bool skip_fill = has_psbt &&
        (m_current_transaction_source == CurrentTransactionSource::ImportedPsbt || !m_current_transaction_can_send);
    std::shared_ptr<PartiallySignedTransaction> psbt_copy =
        has_psbt ? std::make_shared<PartiallySignedTransaction>(*m_current_psbt) : nullptr;

    const bool accepted = m_session->run(*m_psbt_save_task,
        [path, current_tx, psbt_copy, skip_fill](interfaces::Wallet& wallet) -> QString {
            CMutableTransaction empty_tx;
            PartiallySignedTransaction psbtx{empty_tx, /*version=*/0};
            try {
                if (psbt_copy) {
                    psbtx = *psbt_copy;
                    if (skip_fill) {
                        return PsbtQmlModel::SavePsbtToFile(psbtx, path);
                    }
                } else {
                    CMutableTransaction mtx{*current_tx};
                    ClearTransactionInputScripts(mtx);
                    psbtx = PartiallySignedTransaction{mtx, /*version=*/0};
                }

                bool complete{false};
                const auto err{wallet.fillPSBT({.sign = false, .bip32_derivs = true},
                                               /*n_signed=*/nullptr, psbtx, complete)};
                if (err) {
                    return PsbtQmlModel::PsbtErrorText(*err);
                }
            } catch (const std::runtime_error& err) {
                return QString::fromStdString(err.what());
            }

            return PsbtQmlModel::SavePsbtToFile(psbtx, path);
        },
        [this](QString error) {
            if (m_stopping) return;
            Q_EMIT psbtSaveFinished(error);
        },
        [this](std::exception_ptr) {
            if (m_stopping) return;
            Q_EMIT psbtSaveFinished(tr("Failed to save PSBT."));
        });

    if (!accepted) {
        return fail_sync(tr("Another PSBT save is already in progress."));
    }
    return true;
}

QVariantMap WalletQmlModel::currentTransactionFlow() const
{
    if (m_current_transaction_raw_flow.isEmpty()) return {};

    QVariantMap flow = m_current_transaction_raw_flow;
    const auto unit = QmlBitcoinUnits::fromDisplayUnit(m_display_unit);
    const auto format_amount = [unit](CAmount amount) -> QString {
        return QmlBitcoinUnits::formatForDisplay(unit, amount) + QLatin1Char(' ')
            + QmlBitcoinUnits::label(unit, amount);
    };
    for (const QString& side : {QStringLiteral("inputs"), QStringLiteral("outputs")}) {
        QVariantList entries = flow.value(side).toList();
        for (QVariant& value : entries) {
            QVariantMap entry = value.toMap();
            if (entry.value(QStringLiteral("amountKnown")).toBool()) {
                entry.insert(QStringLiteral("amount"), format_amount(entry.value(QStringLiteral("amountSat")).toLongLong()));
            }
            value = entry;
        }
        flow.insert(side, entries);
    }
    if (flow.value(QStringLiteral("feeKnown")).toBool()) {
        flow.insert(QStringLiteral("feeAmount"), format_amount(flow.value(QStringLiteral("feeSat")).toLongLong()));
    }
    return flow;
}

void WalletQmlModel::discardCurrentTransaction()
{
    const bool had_transaction_state{
        m_current_transaction ||
        m_current_psbt ||
        m_current_transaction_can_send ||
        m_current_transaction_can_broadcast ||
        !m_current_transaction_review_message.isEmpty()};

    delete m_current_transaction;
    m_current_transaction = nullptr;
    m_current_psbt.reset();
    m_current_transaction_raw_flow.clear();
    m_current_transaction_source = CurrentTransactionSource::None;
    m_current_transaction_can_send = false;
    m_current_transaction_can_broadcast = false;
    m_current_transaction_review_message.clear();
    clearTransactionStatus();
    m_send_recipients->clear();

    if (had_transaction_state) {
        Q_EMIT currentTransactionChanged();
    }
}

void WalletQmlModel::selectCoin(const COutPoint& output)
{
    const bool was_selected{m_coin_control.IsSelected(output)};
    m_coin_control.Select(output);
    if (!was_selected) {
        m_cached_selected_available_balance.reset();
        Q_EMIT sendAmountExhaustsBalanceChanged();
        refreshSelectedBalance();
    }
    scheduleFeeEstimates();
}

void WalletQmlModel::unselectCoin(const COutPoint& output)
{
    const bool was_selected{m_coin_control.IsSelected(output)};
    m_coin_control.UnSelect(output);
    if (was_selected) {
        m_cached_selected_available_balance.reset();
        Q_EMIT sendAmountExhaustsBalanceChanged();
        refreshSelectedBalance();
    }
    scheduleFeeEstimates();
}

bool WalletQmlModel::isSelectedCoin(const COutPoint& output)
{
    return m_coin_control.IsSelected(output);
}

std::vector<COutPoint> WalletQmlModel::listSelectedCoins() const
{
    return m_coin_control.ListSelected();
}

void WalletQmlModel::clearSelectedCoins()
{
    setMaximumRecipient(nullptr);
    if (m_coin_control.HasSelected()) setSelectedCoins({});
}

void WalletQmlModel::setSelectedCoins(const std::vector<COutPoint>& outputs)
{
    // Restoring a cancelled coin-picker edit preserves the maximum recipient.
    m_coin_control.UnSelectAll();
    for (const auto& output : outputs) m_coin_control.Select(output);
    m_cached_selected_available_balance.reset();
    if (m_coins_list_model) m_coins_list_model->refreshSelection();
    Q_EMIT sendAmountExhaustsBalanceChanged();
    refreshSelectedBalance();
    scheduleFeeEstimates();
}

unsigned int WalletQmlModel::feeTargetBlocks() const
{
    return m_coin_control.m_confirm_target.value_or(DEFAULT_STANDARD_FEE_TARGET);
}

void WalletQmlModel::setFeeTargetBlocks(unsigned int target_blocks)
{
    if (m_coin_control.m_confirm_target != target_blocks) {
        m_coin_control.m_confirm_target = target_blocks;
        updateMaximumAmount();
        Q_EMIT feeTargetBlocksChanged();
        Q_EMIT estimatedFeeChanged();
        Q_EMIT sendAmountExhaustsBalanceChanged();
    }
}

void WalletQmlModel::setCustomFeeEnabled(const bool enabled)
{
    if (m_custom_fee_enabled != enabled) {
        m_custom_fee_enabled = enabled;
        Q_EMIT customFeeEnabledChanged();
        Q_EMIT estimatedFeeChanged();
        Q_EMIT sendAmountExhaustsBalanceChanged();
        scheduleFeeEstimates();
    }
}

void WalletQmlModel::setCustomFeeRate(const QString& fee_rate)
{
    const QString trimmed_fee_rate = fee_rate.trimmed();
    const bool was_valid = customFeeRateValid();

    if (m_custom_fee_rate == trimmed_fee_rate) {
        return;
    }

    m_custom_fee_rate = trimmed_fee_rate;
    m_custom_fee_estimate.reset();
    const quint64 lookup_id = ++m_custom_fee_lookup_id;

    if (m_session) {
        if (const auto requested_rate = ParseCustomFeeRatePerKvB(m_custom_fee_rate, MinimumCustomFeeRatePerKvB(m_session.get()))) {
            const wallet::CCoinControl base_control{m_coin_control};
            const QPointer<WalletQmlModel> guard{this};
            m_session->postCore([guard, lookup_id, base_control, requested = *requested_rate](interfaces::Wallet& wallet) {
                std::array<CAmount, CUSTOM_FEE_TARGETS.size()> target_rates{};
                for (size_t i = 0; i < CUSTOM_FEE_TARGETS.size(); ++i) {
                    wallet::CCoinControl control{base_control};
                    control.m_feerate.reset();
                    control.m_confirm_target = CUSTOM_FEE_TARGETS[i];
                    target_rates[i] = wallet.getMinimumFee(FEE_RATE_BASIS_VBYTES, control, nullptr, nullptr);
                }

                // When the estimator has no target-specific data, moving the thumb
                // would imply a confirmation estimate we do not actually have.
                if (!std::any_of(target_rates.begin() + 1, target_rates.end(), [&](CAmount rate) {
                        return rate != target_rates.front();
                    })) {
                    return;
                }
                unsigned int inferred_target = CUSTOM_FEE_TARGETS.back();
                for (size_t i = 0; i < CUSTOM_FEE_TARGETS.size(); ++i) {
                    if (target_rates[i] > 0 && requested >= target_rates[i]) {
                        inferred_target = CUSTOM_FEE_TARGETS[i];
                        break;
                    }
                }
                guithread::PostToGui([guard, lookup_id, inferred_target] {
                    if (!guard || guard->m_stopping || lookup_id != guard->m_custom_fee_lookup_id) return;
                    guard->setFeeTargetBlocks(inferred_target);
                });
            });
        }
    }

    Q_EMIT customFeeRateChanged();
    if (was_valid != customFeeRateValid()) {
        Q_EMIT customFeeRateValidChanged();
    }
    Q_EMIT estimatedFeeChanged();
    Q_EMIT sendAmountExhaustsBalanceChanged();
    scheduleFeeEstimates();
}

void WalletQmlModel::setDisplayUnit(int unit)
{
    if (unit != m_display_unit) {
        m_display_unit = unit;
        if (m_address_list_model) {
            m_address_list_model->setDisplayUnit(unit);
        }
        if (m_bump_transaction_model) {
            m_bump_transaction_model->setDisplayUnit(unit);
        }
        if (m_current_transaction) {
            m_current_transaction->setDisplayUnit(unit);
            Q_EMIT currentTransactionChanged();
        }
        Q_EMIT balanceChanged();
        Q_EMIT displayUnitChanged(unit);
    }
}

void WalletQmlModel::subscribeToWalletSignals()
{
    if (m_stopping || !m_session) return;
    const QPointer<WalletQmlModel> guard{this};
    const auto pending = m_receive_request_notifications_pending;
    m_session->registerHandler([guard](interfaces::Wallet& wallet) {
        return wallet.handleStatusChanged([guard] {
            guithread::PostToGui([guard] {
                if (!guard || guard->m_stopping) return;
                guard->refreshSecurityState();
                guard->refreshBalance();
            });
        });
    });
    m_session->registerHandler([guard](interfaces::Wallet& wallet) {
        return wallet.handleAddressBookChanged([guard](const CTxDestination&, const std::string&, bool, wallet::AddressPurpose, ChangeType) {
            guithread::PostToGui([guard] {
                if (guard && !guard->m_stopping) Q_EMIT guard->addressListChanged();
            });
        });
    });
    m_session->registerHandler([guard, pending](interfaces::Wallet& wallet) {
        return wallet.handleTransactionChanged([guard, pending](const Txid& id, ChangeType change) {
            pending->fetch_add(1);
            guithread::PostToGui([guard, pending, id, change] {
                if (guard && !guard->m_stopping) {
                    guard->handleReceiveTransactionUpdate(id, change, pending);
                } else {
                    pending->fetch_sub(1);
                }
            });
        });
    });
    m_session->registerHandler([guard, unload_requested = m_unload_requested](interfaces::Wallet& wallet) {
        return wallet.handleUnload([guard, unload_requested] {
            unload_requested->store(true);
            guithread::PostToGui([guard] {
                if (guard && !guard->m_stopping) {
                    Q_EMIT guard->availableChanged();
                    Q_EMIT guard->walletUnloaded();
                }
            });
        });
    });
}

void WalletQmlModel::refreshSecurityState()
{
    if (m_security_model) m_security_model->refreshState();
}

void WalletQmlModel::clearTransactionStatus()
{
    setTransactionStatus(QString());
}

void WalletQmlModel::setTransactionStatus(const QString& error, bool needs_unlock)
{
    if (m_transaction_error != error) {
        m_transaction_error = error;
        Q_EMIT transactionErrorChanged();
    }
    if (m_transaction_needs_unlock != needs_unlock) {
        m_transaction_needs_unlock = needs_unlock;
        Q_EMIT transactionNeedsUnlockChanged();
    }
}

void WalletQmlModel::setSettingsError(const QString& error)
{
    if (m_settings_error != error) {
        m_settings_error = error;
        Q_EMIT settingsErrorChanged();
    }
}

QString WalletQmlModel::persistedReceiveAddressTypeKey() const
{
    return QStringLiteral("receiveAddressReservations/w_%1")
        .arg(QString::fromLatin1(name().toUtf8().toHex()));
}
