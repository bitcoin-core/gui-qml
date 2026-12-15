// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/descriptoranalysismodel.h>

#include <key_io.h>
#include <qml/models/walletunlock.h>
#include <qml/util.h>
#include <script/descriptor_analysis.h>
#include <script/descriptor_analyzer.h>
#include <support/allocators/secure.h>
#include <util/bip32.h>
#include <util/strencodings.h>
#include <wallet/descriptor_analyzer.h>

#include <map>
#include <variant>

#include <QVariantMap>

using wallet::WalletDescriptorAnalysis;

namespace {
using Issue = DescriptorAnalysis::Issue;
using KeyInfo = DescriptorKeyInfo;

DescriptorAnalysisModel::Ownership ToOwnership(WalletDescriptorAnalysis::KeyMatch match)
{
    switch (match) {
    case WalletDescriptorAnalysis::KeyMatch::MINE: return DescriptorAnalysisModel::Ownership::Mine;
    case WalletDescriptorAnalysis::KeyMatch::WATCH_ONLY: return DescriptorAnalysisModel::Ownership::WatchOnly;
    case WalletDescriptorAnalysis::KeyMatch::UNKNOWN: return DescriptorAnalysisModel::Ownership::Unknown;
    case WalletDescriptorAnalysis::KeyMatch::NOT_MINE: return DescriptorAnalysisModel::Ownership::NotMine;
    }
    return DescriptorAnalysisModel::Ownership::NotMine;
}

//! One row of the key list: a key the user can compare with what each
//! cosigner shared (fingerprint, origin path, extended key).
QVariantMap KeyRow(const KeyInfo::Node& node, WalletDescriptorAnalysis::KeyMatch match, int number)
{
    QVariantMap row;
    row[QStringLiteral("number")] = number;
    row[QStringLiteral("ownership")] = QVariant::fromValue(ToOwnership(match));
    if (node.origin) {
        row[QStringLiteral("fingerprint")] = QString::fromStdString(HexStr(node.origin->fingerprint));
        row[QStringLiteral("originPath")] = QString::fromStdString(FormatHDKeypath(node.origin->path, /*apostrophe=*/false)).prepend(QLatin1Char('m'));
    }
    if (const auto* bip32{std::get_if<KeyInfo::BIP32Key>(&node.key)}) {
        row[QStringLiteral("key")] = QString::fromStdString(EncodeExtPubKey(bip32->root));
    } else if (const auto* constant{std::get_if<KeyInfo::ConstKey>(&node.key)}) {
        row[QStringLiteral("key")] = QString::fromStdString(constant->xonly
            ? HexStr(XOnlyPubKey{constant->pubkey})
            : HexStr(constant->pubkey));
    }
    return row;
}

//! "1, 2 and 3": the 1-based numbers of the key rows an issue refers to.
QString KeyNumbers(const std::vector<size_t>& ids, const std::map<size_t, int>& numbers)
{
    QStringList parts;
    for (const size_t id : ids) {
        const auto it{numbers.find(id)};
        if (it != numbers.end()) parts << QString::number(it->second);
    }
    if (parts.size() <= 1) return parts.join(QString());
    const QString last{parts.takeLast()};
    //: Joins a list of key numbers, e.g. "1, 2 and 3".
    return QObject::tr("%1 and %2").arg(parts.join(QStringLiteral(", ")), last);
}

QString IssueText(const Issue& issue, const std::map<size_t, int>& numbers)
{
    const QString keys{KeyNumbers(issue.keys, numbers)};
    switch (issue.kind) {
    case Issue::Kind::UNSUPPORTED_SHAPE:
        return QObject::tr("This is not a multisig setup this wallet recognizes. Recognized setups are k-of-n multisig with native SegWit (P2WSH) or Taproot with a single script.");
    case Issue::Kind::REPEATED_KEY:
        //: Problem in a multisig descriptor. %1 lists key numbers as shown on the page, e.g. "1 and 2".
        return keys.isEmpty()
            ? QObject::tr("The same key fills more than one slot, so one person could sign as several cosigners.")
            : QObject::tr("Keys %1 are the same key, or one is derived from the other, so one person could sign as several cosigners.").arg(keys);
    case Issue::Kind::KEY_PATH_SPENDABLE:
        //: Problem in a Taproot multisig descriptor: its internal key (key path) can spend alone.
        return QObject::tr("The Taproot internal key lets someone spend without the required number of cosigners.");
    case Issue::Kind::NOT_EXTENDED_KEY:
        //: Problem in a multisig descriptor. %1 is a key number as shown on the page.
        return QObject::tr("Key %1 is not an extended public key (xpub), so it can't derive a new key for each address.").arg(keys);
    case Issue::Kind::NOT_RANGED:
        return QObject::tr("Key %1 does not derive a new key for each address.").arg(keys);
    case Issue::Kind::HARDENED_DERIVATION:
        return QObject::tr("Key %1 needs a private key to derive addresses, so the other cosigners can't derive them.").arg(keys);
    case Issue::Kind::NOT_DERIVABLE:
        return keys.isEmpty()
            ? QObject::tr("A key in this descriptor can't derive addresses.")
            : QObject::tr("Key %1 can't derive addresses.").arg(keys);
    case Issue::Kind::UNSPENDABLE_KEY:
        return QObject::tr("Key %1 is a key no one can sign with.").arg(keys);
    case Issue::Kind::BRANCHES_DIFFER:
        //: Problem in a multisig descriptor: its receive and change address paths are not the same multisig.
        return QObject::tr("The receive and change paths describe different setups.");
    }
    return {};
}

QString AddressTypeText(DescriptorAnalysis::Shape shape)
{
    switch (shape) {
    //: Address type of a multisig. Keep "P2WSH" untranslated.
    case DescriptorAnalysis::Shape::WSH_MULTI: return QObject::tr("Native SegWit (P2WSH)");
    case DescriptorAnalysis::Shape::TR_MULTI_A: return QObject::tr("Taproot (P2TR)");
    case DescriptorAnalysis::Shape::UNRECOGNIZED: break;
    }
    return {};
}

QString KeyPathText(DescriptorAnalysis::KeyPath key_path)
{
    switch (key_path) {
    //: Taproot key path of a multisig: it can't be used, so only the cosigners' script can spend.
    case DescriptorAnalysis::KeyPath::NUMS: return QObject::tr("Disabled (unspendable key)");
    //: Taproot key path of a multisig: the cosigners can also spend together with one combined (MuSig2) signature. Keep "MuSig2" untranslated.
    case DescriptorAnalysis::KeyPath::MUSIG: return QObject::tr("MuSig2 of the cosigners");
    case DescriptorAnalysis::KeyPath::NONE: break;
    }
    return {};
}
} // namespace

DescriptorAnalysisModel::DescriptorAnalysisModel(interfaces::Wallet* wallet, QObject* parent)
    : QObject(parent), m_wallet(wallet)
{
}

void DescriptorAnalysisModel::setWallet(interfaces::Wallet* wallet)
{
    if (m_wallet == wallet) return;
    m_wallet = wallet;
    clear();
}

void DescriptorAnalysisModel::setSecurityStateChangedFn(SecurityStateChangedFn fn)
{
    m_security_state_changed = std::move(fn);
}

bool DescriptorAnalysisModel::analyze(const QString& descriptor)
{
    return analyzeInternal(descriptor, std::nullopt);
}

bool DescriptorAnalysisModel::analyzeWithPassphrase(const QString& descriptor, const QString& passphrase)
{
    return analyzeInternal(descriptor, passphrase);
}

bool DescriptorAnalysisModel::analyzeInternal(const QString& descriptor, const std::optional<QString>& passphrase)
{
    setError(QString());
    if (!m_wallet) {
        setError(tr("No wallet is selected."));
        return false;
    }
    const std::string text{descriptor.trimmed().toStdString()};
    if (text.empty()) {
        setError(tr("Paste the descriptor you received."));
        return false;
    }

    bool relock{false};
    if (passphrase && m_wallet->isCrypted() && m_wallet->isLocked()) {
        SecureString secure_passphrase{QmlUtil::SecureStringFromQString(*passphrase)};
        switch (TryUnlockWithPassphrase(*m_wallet, secure_passphrase)) {
        case WalletUnlockResult::IncorrectPassphrase:
            setError(tr("The wallet password you entered was incorrect."), /*needs_passphrase=*/true);
            return false;
        case WalletUnlockResult::AlreadyUnlocked:
            break;
        case WalletUnlockResult::UnlockedNowRelockRequired:
            relock = true;
            notifySecurityStateChanged();
            break;
        }
    }
    WalletRelockGuard relock_guard{*m_wallet, [this] { notifySecurityStateChanged(); }, relock};

    auto result{m_wallet->analyzeDescriptor(text)};
    if (!result) {
        setError(QString::fromStdString(result.error().message.translated));
        return false;
    }
    setResult(*result);
    return true;
}

void DescriptorAnalysisModel::setResult(const WalletDescriptorAnalysis& result)
{
    const DescriptorAnalysis& analysis{result.analysis};
    const auto& occurrences{analysis.policy.keys.occurrences};

    m_recognized = analysis.IsRecognized();
    m_address_type = AddressTypeText(analysis.shape);
    m_threshold = static_cast<int>(analysis.threshold);
    m_cosigner_count = static_cast<int>(analysis.cosigners.size());
    m_sorted = analysis.sorted;
    m_key_path = KeyPathText(analysis.key_path);
    m_has_private_keys = result.has_private_keys;

    // List the cosigner slots of a recognized setup. Otherwise list every key
    // the descriptor signs with, so the user still sees which ones are theirs.
    std::vector<size_t> ids{analysis.cosigners};
    if (ids.empty()) {
        for (size_t id{0}; id < occurrences.size(); ++id) {
            const auto role{occurrences[id].role};
            if (role == DescriptorKeyInventory::Role::UNUSED || role == DescriptorKeyInventory::Role::TAPROOT_OUTPUT) continue;
            if (std::holds_alternative<KeyInfo::MuSigKey>(occurrences[id].expression.key)) continue;
            ids.push_back(id);
        }
    }
    std::map<size_t, int> numbers;
    m_keys.clear();
    m_mine_count = 0;
    m_has_unknown_keys = false;
    for (const size_t id : ids) {
        const int number{static_cast<int>(m_keys.size()) + 1};
        numbers.emplace(id, number);
        const auto match{result.keys.at(id)};
        if (match == WalletDescriptorAnalysis::KeyMatch::MINE) ++m_mine_count;
        if (match == WalletDescriptorAnalysis::KeyMatch::UNKNOWN) m_has_unknown_keys = true;
        m_keys << KeyRow(occurrences.at(id).expression, match, number);
    }

    const auto can_sign{result.CanSign()};
    m_sign_state = !can_sign ? SignState::Unknown : (*can_sign ? SignState::Yes : SignState::No);

    // Name the paths only where Core does: a two-path descriptor imports its
    // second path as change. Otherwise they are listed in path order.
    m_first_addresses.clear();
    const size_t path_count{result.first_addresses.size()};
    for (size_t i{0}; i < path_count; ++i) {
        QVariantMap entry;
        entry[QStringLiteral("address")] = QString::fromStdString(EncodeDestination(result.first_addresses[i]));
        if (path_count == 1) {
            entry[QStringLiteral("label")] = tr("First address");
        } else if (path_count == 2) {
            entry[QStringLiteral("label")] = i == 0 ? tr("First receive address") : tr("First change address");
        } else {
            //: Title of the first address of one of several derivation paths in a descriptor; %1 is the path number.
            entry[QStringLiteral("label")] = tr("First address of path %1").arg(i + 1);
        }
        m_first_addresses << entry;
    }

    m_issues.clear();
    for (const auto& issue : analysis.issues) {
        m_issues << IssueText(issue, numbers);
    }

    m_has_result = true;
    Q_EMIT resultChanged();
}

void DescriptorAnalysisModel::clear()
{
    setError(QString());
    m_has_result = false;
    m_recognized = false;
    m_address_type.clear();
    m_threshold = 0;
    m_cosigner_count = 0;
    m_sorted = false;
    m_key_path.clear();
    m_sign_state = SignState::No;
    m_mine_count = 0;
    m_has_unknown_keys = false;
    m_has_private_keys = false;
    m_keys.clear();
    m_first_addresses.clear();
    m_issues.clear();
    Q_EMIT resultChanged();
}

void DescriptorAnalysisModel::setError(const QString& error, bool needs_passphrase)
{
    if (m_error_text == error && m_needs_passphrase == needs_passphrase) return;
    m_error_text = error;
    m_needs_passphrase = needs_passphrase;
    Q_EMIT errorTextChanged();
}

void DescriptorAnalysisModel::notifySecurityStateChanged()
{
    if (m_security_state_changed) m_security_state_changed();
}
