// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/viewonlyimport.h>

#include <base58.h>
#include <chainparams.h>
#include <common/args.h>
#include <key_io.h>
#include <pubkey.h>
#include <qml/util.h>
#include <script/descriptor.h>
#include <script/signingprovider.h>
#include <univalue.h>
#include <util/string.h>
#include <wallet/scriptpubkeyman.h>

#include <QDateTime>
#include <QObject>
#include <QRegularExpression>
#include <QStringList>
#include <QVariantList>

#include <algorithm>
#include <array>
#include <exception>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>

using wallet::ImportDescriptorRequest;

// As many keys as the wallet allows in one range.
constexpr int64_t MAX_RANGE_END{1'000'000};

namespace {

struct DescriptorCheck {
    QString error;
    std::string descriptor;
    std::vector<OutputType> types;
    size_t count{0};
    bool ranged{false};
    bool change_chain{false};
    ViewOnlyImport::Source source;
    //! One per path, without checksum and with h for hardened steps.
    std::vector<std::string> paths;
};

// A comma would mean more keys or a script tree.
const QRegularExpression SINGLE_KEY_SCRIPT{QStringLiteral(R"(^(pkh|wpkh|sh\(wpkh|tr)\([^,]*$)")};
const QRegularExpression CHANGE_CHAIN{QStringLiteral(R"(/1/\*\))")};
// The key inside the innermost script, with its origin if it has one.
const QRegularExpression SCRIPT_KEY{QStringLiteral(R"(\((\[[0-9a-fA-F]{8}[^\]]*\])?([^()\[\]/#,]+)(?=[/)]))")};

QString KeyLabel(const std::string& descriptor)
{
    const QRegularExpressionMatch match{SCRIPT_KEY.match(QString::fromStdString(descriptor))};
    return match.captured(1).isEmpty() ? match.captured(2) : match.captured(1);
}

QString KeyId(const std::string& descriptor)
{
    const QRegularExpressionMatch match{SCRIPT_KEY.match(QString::fromStdString(descriptor))};
    return match.captured(1) + match.captured(2);
}

// Parse derives public keys from private ones, which needs the signing
// context, so private keys are found before parsing.
bool HasPrivateKey(const std::string& descriptor)
{
    return std::ranges::any_of(util::SplitString(descriptor, "()[],/#<>;*'"), [](const std::string& token) {
        return DecodeExtKey(token).key.IsValid() || DecodeSecret(token).IsValid();
    });
}

DescriptorCheck CheckDescriptor(const std::string& descriptor)
{
    DescriptorCheck check;
    if (HasPrivateKey(descriptor)) {
        check.error = QObject::tr("This includes a private key. Use the public descriptor instead.");
        return check;
    }
    FlatSigningProvider keys;
    std::string error;
    const auto parsed{Parse(descriptor, keys, error, /*require_checksum=*/false)};
    if (parsed.empty()) {
        check.error = QString::fromStdString(error);
        return check;
    }
    if (!keys.keys.empty()) {
        check.error = QObject::tr("This includes a private key. Use the public descriptor instead.");
        return check;
    }
    // The wallet only splits two paths into receive and change. More would all be receive.
    if (parsed.size() > 2) {
        check.error = QObject::tr("Only two paths, like <0;1> for receive and change, can be imported from one descriptor.");
        return check;
    }
    for (const auto& desc : parsed) {
        std::set<CPubKey> pubkeys;
        std::set<CExtPubKey> ext_pubs;
        desc->GetPubKeys(pubkeys, ext_pubs);
        const std::optional<OutputType> type{desc->GetOutputType()};
        if (!type || pubkeys.size() + ext_pubs.size() != 1 ||
            !SINGLE_KEY_SCRIPT.match(QString::fromStdString(desc->ToString())).hasMatch()) {
            check.error = QObject::tr("Only single-key descriptors can be imported: pkh, wpkh, sh(wpkh), or tr without scripts.");
            return check;
        }
        if (std::ranges::find(check.types, *type) == check.types.end()) check.types.push_back(*type);
        std::string path{desc->ToString()};
        path = path.substr(0, path.find('#'));
        std::ranges::replace(path, '\'', 'h');
        check.paths.push_back(std::move(path));
        // The wallet derives the first address on import.
        FlatSigningProvider derived;
        std::vector<CScript> scripts;
        if (!desc->Expand(0, keys, scripts, derived)) {
            check.error = QObject::tr("This derives hardened keys after a public key, which needs the private key. Use the key from after the hardened steps.");
            return check;
        }
    }
    check.count = parsed.size();
    check.ranged = parsed.front()->IsRange();
    check.change_chain = parsed.size() == 1 &&
                         CHANGE_CHAIN.match(QString::fromStdString(parsed.front()->ToString())).hasMatch();
    check.source = {check.types.front(), KeyLabel(descriptor), KeyId(descriptor), check.ranged, parsed.size() > 1, check.change_chain};
    // The wallet's importer requires a checksum.
    check.descriptor = descriptor.find('#') == std::string::npos
        ? descriptor + "#" + GetDescriptorChecksum(descriptor)
        : descriptor;
    return check;
}

void AddTypes(ViewOnlyImport& result, const DescriptorCheck& check)
{
    for (const OutputType type : check.types) {
        if (std::ranges::find(result.output_types, type) == result.output_types.end()) {
            result.output_types.push_back(type);
        }
    }
    result.descriptor_count += check.count;
}

ViewOnlyImport Failed(ViewOnlyImport::Kind kind, const QString& error)
{
    ViewOnlyImport result;
    result.kind = kind;
    result.error = error;
    return result;
}

std::optional<std::pair<int64_t, int64_t>> ReadRange(const UniValue& value)
{
    if (value.isNum()) return std::pair<int64_t, int64_t>{0, value.getInt<int64_t>()};
    if (value.isArray() && value.size() == 2 && value[0].isNum() && value[1].isNum()) {
        return std::pair<int64_t, int64_t>{value[0].getInt<int64_t>(), value[1].getInt<int64_t>()};
    }
    return std::nullopt;
}

// What a wallet with this keypool size sets up for a request: the first index
// and one past the last, which tops up to next index plus the keypool.
std::pair<int64_t, int64_t> SetUpRange(const ImportDescriptorRequest& request, int64_t keypool)
{
    const int64_t start{request.range ? request.range->first : 0};
    const int64_t end{request.range ? request.range->second + 1 : keypool};
    return {start, std::max(end, request.next_index.value_or(start) + keypool)};
}

int64_t KeypoolSize()
{
    return std::max(gArgs.GetIntArg("-keypool", wallet::DEFAULT_KEYPOOL_SIZE), int64_t{1});
}

// The wallet derives each range's keys while it blocks and can't be cancelled.
bool TooManyKeys(const ViewOnlyImport& result, int64_t keypool)
{
    int64_t keys{0};
    for (size_t i = 0; i < result.requests.size(); ++i) {
        if (!result.sources[i].ranged) continue;
        keys += SetUpRange(result.requests[i], keypool).second * (result.sources[i].multipath ? 2 : 1);
        if (keys >= MAX_RANGE_END) return true;
    }
    return false;
}

bool GivesOutAddresses(const ViewOnlyImport& result)
{
    for (size_t i = 0; i < result.requests.size(); ++i) {
        const ImportDescriptorRequest& request{result.requests[i]};
        if (request.active && (result.sources[i].multipath || !request.internal.value_or(false))) return true;
    }
    return false;
}

ViewOnlyImport ParseJson(const std::string& text)
{
    using Kind = ViewOnlyImport::Kind;
    UniValue root;
    if (!root.read(text)) return Failed(Kind::DescriptorJson, QObject::tr("This is not valid JSON."));
    // listdescriptors wraps the list in an object.
    const UniValue& list{root.isObject() ? root.find_value("descriptors") : root};
    if (!list.isArray() || list.empty()) {
        return Failed(Kind::DescriptorJson, QObject::tr("Expected a list of descriptors, like the one listdescriptors prints."));
    }

    ViewOnlyImport result;
    result.kind = Kind::DescriptorJson;
    const int64_t keypool{KeypoolSize()};
    struct PathSettings {
        bool active;
        bool internal;
        //! What the wallet set up for the path, which a repeat must cover.
        std::pair<int64_t, int64_t> range;
    };
    std::map<std::string, PathSettings> path_settings;
    for (size_t i = 0; i < list.size(); ++i) {
        //: %1 is the position of a descriptor in a pasted list.
        const QString position{QObject::tr("Descriptor %1").arg(i + 1)};
        try {
            const UniValue& entry{list[i]};
            const UniValue& desc{entry.isObject() ? entry.find_value("desc") : NullUniValue};
            if (!desc.isStr()) return Failed(Kind::DescriptorJson, QObject::tr("%1 has no \"desc\" text.").arg(position));
            const DescriptorCheck check{CheckDescriptor(desc.get_str())};
            if (!check.error.isEmpty()) return Failed(Kind::DescriptorJson, QStringLiteral("%1: %2").arg(position, check.error));

            ImportDescriptorRequest request;
            request.descriptor = check.descriptor;
            const UniValue& timestamp{entry.find_value("timestamp")};
            if (timestamp.isNull()) {
                result.undated.push_back(result.requests.size());
            } else if (timestamp.isNum() && timestamp.getInt<int64_t>() >= 0) {
                request.timestamp = timestamp.getInt<int64_t>();
            } else if (!timestamp.isStr() || timestamp.get_str() != "now") {
                return Failed(Kind::DescriptorJson, QObject::tr("%1 has an invalid timestamp.").arg(position));
            }
            if (const UniValue& active{entry.find_value("active")}; !active.isNull()) request.active = active.get_bool();
            if (const UniValue& internal{entry.find_value("internal")}; !internal.isNull()) request.internal = internal.get_bool();
            if (const UniValue& label{entry.find_value("label")}; !label.isNull()) request.label = label.get_str();
            if (const UniValue& range{entry.find_value("range")}; !range.isNull()) {
                request.range = ReadRange(range);
                if (!request.range) return Failed(Kind::DescriptorJson, QObject::tr("%1 has an invalid range.").arg(position));
                if (const auto bounds{CheckDescriptorRangeBounds(request.range->first, request.range->second)}; !bounds) {
                    return Failed(Kind::DescriptorJson, QStringLiteral("%1: %2").arg(position, QString::fromStdString(bounds.error())));
                }
                // The wallet derives every key from index 0 to the end, while it blocks and can't be cancelled.
                if (request.range->second >= MAX_RANGE_END) {
                    //: %2 is the highest index that can be imported.
                    return Failed(Kind::DescriptorJson, QObject::tr("%1 has a range that ends after %2, which would take too long to set up.")
                                                            .arg(position).arg(MAX_RANGE_END - 1));
                }
            }
            const UniValue& next_index{entry.find_value("next_index")};
            const UniValue& next{next_index.isNull() ? entry.find_value("next") : next_index};
            if (!next.isNull()) request.next_index = next.getInt<int64_t>();

            // The same checks the wallet makes, before the wallet file is created.
            const bool multipath{check.count > 1};
            if (request.active && !check.ranged) {
                return Failed(Kind::DescriptorJson, QObject::tr("%1 is active, but only a ranged descriptor can be.").arg(position));
            }
            if (request.range && !check.ranged) {
                return Failed(Kind::DescriptorJson, QObject::tr("%1 has a range, but it is not ranged.").arg(position));
            }
            if (request.internal && multipath) {
                return Failed(Kind::DescriptorJson, QObject::tr("%1 has receive and change paths, so it can't also set \"internal\".").arg(position));
            }
            if (!request.label.empty() && (check.ranged || multipath || request.internal.value_or(false))) {
                return Failed(Kind::DescriptorJson, QObject::tr("%1 has a label, but only a single receive address can have one.").arg(position));
            }
            // Without a range, the wallet's keypool size bounds it, which isn't known here.
            if (request.next_index && !request.range) {
                return Failed(Kind::DescriptorJson, QObject::tr("%1 has a next index but no range.").arg(position));
            }
            if (check.ranged && request.next_index) {
                if (*request.next_index < request.range->first || *request.next_index > request.range->second) {
                    return Failed(Kind::DescriptorJson, QObject::tr("%1 has a next index outside its range.").arg(position));
                }
            }
            // The wallet applies a repeated descriptor again, so a later copy can turn off an earlier one.
            const std::pair<int64_t, int64_t> range{SetUpRange(request, keypool)};
            for (size_t p = 0; p < check.paths.size(); ++p) {
                const PathSettings settings{request.active, multipath ? p == 1 : request.internal.value_or(false), range};
                const auto [it, added]{path_settings.try_emplace(check.paths[p], settings)};
                if (added) continue;
                if (it->second.active != settings.active || it->second.internal != settings.internal) {
                    return Failed(Kind::DescriptorJson, QObject::tr("%1 repeats an earlier descriptor with other settings.").arg(position));
                }
                // The wallet rejects a repeat that leaves out keys already set up, but only after its rescan.
                const int64_t start{request.range ? request.range->first : 0};
                const int64_t end{request.range ? request.range->second + 1 : keypool};
                if (check.ranged && (start > it->second.range.first || end < it->second.range.second)) {
                    return Failed(Kind::DescriptorJson, QObject::tr("%1 repeats an earlier descriptor, but its range leaves out keys the earlier one set up.").arg(position));
                }
                it->second = settings;
            }

            result.requests.push_back(std::move(request));
            result.sources.push_back(check.source);
            AddTypes(result, check);
        } catch (const std::exception&) {
            return Failed(Kind::DescriptorJson, QObject::tr("%1 has a field of the wrong type.").arg(position));
        }
    }
    if (std::ranges::none_of(result.requests, &ImportDescriptorRequest::active)) {
        return Failed(Kind::DescriptorJson, QObject::tr("None of these descriptors is active, so the wallet could not give out addresses."));
    }
    if (!GivesOutAddresses(result)) {
        return Failed(Kind::DescriptorJson, QObject::tr("Only change descriptors are active, so the wallet could not give out addresses. Add the active receive descriptor too."));
    }
    if (TooManyKeys(result, keypool)) {
        //: %1 is the most keys an import can set up.
        return Failed(Kind::DescriptorJson, QObject::tr("These ranges add up to %1 keys or more, which would take too long to set up.").arg(MAX_RANGE_END));
    }
    return result;
}

ViewOnlyImport ParseLines(const QStringList& lines)
{
    using Kind = ViewOnlyImport::Kind;
    ViewOnlyImport result;
    result.kind = Kind::Descriptors;
    const qsizetype filled{std::ranges::count_if(lines, [](const QString& line) { return !line.trimmed().isEmpty(); })};
    // Whether each path is change. A later line for the same path would take it from the other chain.
    std::map<std::string, bool> path_internal;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QString line{lines[i].trimmed()};
        if (line.isEmpty()) continue;
        if (filled == 1 && !line.contains(QLatin1Char('('))) {
            return Failed(Kind::Descriptors, QObject::tr("Enter descriptors, or an extended public key (xpub)."));
        }
        const DescriptorCheck check{CheckDescriptor(line.toStdString())};
        if (!check.error.isEmpty()) {
            //: %1 is a line number, %2 explains what is wrong with that line.
            ViewOnlyImport failed{Failed(Kind::Descriptors, filled == 1 ? check.error : QObject::tr("Line %1: %2").arg(i + 1).arg(check.error))};
            failed.error_line = int(i);
            return failed;
        }
        ImportDescriptorRequest request;
        request.descriptor = check.descriptor;
        request.active = check.ranged;
        // A multipath descriptor sets receive and change itself.
        if (check.ranged && check.count == 1) request.internal = check.change_chain;
        for (size_t p = 0; check.ranged && p < check.paths.size(); ++p) {
            const bool internal{check.count > 1 ? p == 1 : check.change_chain};
            const auto [it, added]{path_internal.try_emplace(check.paths[p], internal)};
            if (added || it->second == internal) continue;
            const QString error{it->second
                ? QObject::tr("An earlier line uses this path for change, so it can't also be used for receiving.")
                : QObject::tr("An earlier line uses this path for receiving, so it can't also be used for change.")};
            ViewOnlyImport failed{Failed(Kind::Descriptors, QObject::tr("Line %1: %2").arg(i + 1).arg(error))};
            failed.error_line = int(i);
            return failed;
        }
        result.undated.push_back(result.requests.size());
        result.requests.push_back(std::move(request));
        result.sources.push_back(check.source);
        AddTypes(result, check);
    }
    if (std::ranges::none_of(result.requests, &ImportDescriptorRequest::active)) {
        return Failed(Kind::Descriptors, QObject::tr("Add a ranged descriptor, one ending in /*, so the wallet can give out addresses."));
    }
    if (!GivesOutAddresses(result)) {
        return Failed(Kind::Descriptors, QObject::tr("These are all change descriptors, ending in /1/*. Add the receive one, ending in /0/*, so the wallet can give out addresses."));
    }
    if (TooManyKeys(result, KeypoolSize())) {
        //: %1 is the most keys an import can set up.
        return Failed(Kind::Descriptors, QObject::tr("These descriptors set up %1 keys or more, which would take too long.").arg(MAX_RANGE_END));
    }
    return result;
}

using KeyVersion = std::array<unsigned char, 4>;

struct KnownKeyVersion {
    KeyVersion version;
    //! Testnet, signet and regtest share these.
    bool test;
    bool is_private;
    bool multisig;
    std::optional<OutputType> type;
};

// BIP32 and SLIP-132 versions. The prefix of a ypub or zpub names its script type.
const std::array KNOWN_KEY_VERSIONS{
    KnownKeyVersion{{0x04, 0x88, 0xb2, 0x1e}, false, false, false, std::nullopt},             // xpub
    KnownKeyVersion{{0x04, 0x9d, 0x7c, 0xb2}, false, false, false, OutputType::P2SH_SEGWIT},  // ypub
    KnownKeyVersion{{0x04, 0xb2, 0x47, 0x46}, false, false, false, OutputType::BECH32},       // zpub
    KnownKeyVersion{{0x02, 0x95, 0xb4, 0x3f}, false, false, true, std::nullopt},              // Ypub
    KnownKeyVersion{{0x02, 0xaa, 0x7e, 0xd3}, false, false, true, std::nullopt},              // Zpub
    KnownKeyVersion{{0x04, 0x35, 0x87, 0xcf}, true, false, false, std::nullopt},              // tpub
    KnownKeyVersion{{0x04, 0x4a, 0x52, 0x62}, true, false, false, OutputType::P2SH_SEGWIT},   // upub
    KnownKeyVersion{{0x04, 0x5f, 0x1c, 0xf6}, true, false, false, OutputType::BECH32},        // vpub
    KnownKeyVersion{{0x02, 0x42, 0x89, 0xef}, true, false, true, std::nullopt},               // Upub
    KnownKeyVersion{{0x02, 0x57, 0x54, 0x83}, true, false, true, std::nullopt},               // Vpub
    KnownKeyVersion{{0x04, 0x88, 0xad, 0xe4}, false, true, false, std::nullopt},              // xprv
    KnownKeyVersion{{0x04, 0x9d, 0x78, 0x78}, false, true, false, std::nullopt},              // yprv
    KnownKeyVersion{{0x04, 0xb2, 0x43, 0x0c}, false, true, false, std::nullopt},              // zprv
    KnownKeyVersion{{0x02, 0x95, 0xb0, 0x05}, false, true, true, std::nullopt},               // Yprv
    KnownKeyVersion{{0x02, 0xaa, 0x7a, 0x99}, false, true, true, std::nullopt},               // Zprv
    KnownKeyVersion{{0x04, 0x35, 0x83, 0x94}, true, true, false, std::nullopt},               // tprv
    KnownKeyVersion{{0x04, 0x4a, 0x4e, 0x28}, true, true, false, std::nullopt},               // uprv
    KnownKeyVersion{{0x04, 0x5f, 0x18, 0xbc}, true, true, false, std::nullopt},               // vprv
    KnownKeyVersion{{0x02, 0x42, 0x85, 0xb5}, true, true, true, std::nullopt},                // Uprv
    KnownKeyVersion{{0x02, 0x57, 0x50, 0x48}, true, true, true, std::nullopt},                // Vprv
};

// [fingerprint/path]key, the key origin form wallets export.
const QRegularExpression KEY_ORIGIN{QStringLiteral(R"(^\[([0-9a-fA-F]{8})((?:/[0-9]+['hH]?)*)\]([1-9A-HJ-NP-Za-km-z]+)$)")};
const QRegularExpression ORIGIN_PURPOSE{QStringLiteral(R"(^/(44|49|84|86)['hH])")};
// BIP45 and BIP48 are multisig cosigner paths.
const QRegularExpression MULTISIG_PURPOSE{QStringLiteral(R"(^/(45|48)['hH])")};

struct ExtendedKey {
    bool recognized{false};
    QString error;
    //! The key with this network's xpub or tpub version.
    std::string key;
    std::optional<OutputType> type;
};

ExtendedKey ReadExtendedKey(const std::string& text)
{
    std::vector<unsigned char> data;
    if (!DecodeBase58Check(text, data, BIP32_EXTKEY_WITH_VERSION_SIZE) || data.size() != BIP32_EXTKEY_WITH_VERSION_SIZE) return {};
    const auto known{std::ranges::find_if(KNOWN_KEY_VERSIONS, [&](const KnownKeyVersion& known) {
        return std::equal(known.version.begin(), known.version.end(), data.begin());
    })};
    if (known == KNOWN_KEY_VERSIONS.end()) return {};

    ExtendedKey result;
    result.recognized = true;
    if (known->is_private) {
        result.error = QObject::tr("This is a private key. Enter the extended public key instead.");
        return result;
    }
    if (known->multisig) {
        result.error = QObject::tr("This key is from a multisig wallet. Only single-key wallets can be imported.");
        return result;
    }
    const std::vector<unsigned char>& prefix{Params().Base58Prefix(CChainParams::EXT_PUBLIC_KEY)};
    const KeyVersion& mainnet{KNOWN_KEY_VERSIONS.front().version};
    if (known->test == std::equal(mainnet.begin(), mainnet.end(), prefix.begin(), prefix.end())) {
        result.error = QObject::tr("This key is for a different network.");
        return result;
    }
    std::copy(prefix.begin(), prefix.end(), data.begin());
    result.key = EncodeBase58Check(data);
    if (!DecodeExtPubKey(result.key).pubkey.IsValid()) {
        result.error = QObject::tr("This extended public key is not valid.");
        return result;
    }
    result.type = known->type;
    return result;
}

std::optional<OutputType> PurposeType(const QString& path)
{
    const QRegularExpressionMatch match{ORIGIN_PURPOSE.match(path)};
    if (!match.hasMatch()) return std::nullopt;
    switch (match.captured(1).toInt()) {
    case 44: return OutputType::LEGACY;
    case 49: return OutputType::P2SH_SEGWIT;
    case 84: return OutputType::BECH32;
    case 86: return OutputType::BECH32M;
    }
    return std::nullopt;
}

QString WrapKey(OutputType type, const QString& key)
{
    switch (type) {
    case OutputType::LEGACY: return QStringLiteral("pkh(%1)").arg(key);
    case OutputType::P2SH_SEGWIT: return QStringLiteral("sh(wpkh(%1))").arg(key);
    case OutputType::BECH32: return QStringLiteral("wpkh(%1)").arg(key);
    case OutputType::BECH32M: return QStringLiteral("tr(%1)").arg(key);
    case OutputType::UNKNOWN: break;
    }
    return {};
}

ViewOnlyImport ParseExtendedKey(const ExtendedKey& key, const QString& origin, const QString& path, const QString& address_type)
{
    using Kind = ViewOnlyImport::Kind;
    if (!key.error.isEmpty()) return Failed(Kind::ExtendedKey, key.error);
    if (MULTISIG_PURPOSE.match(path).hasMatch()) {
        return Failed(Kind::ExtendedKey, QObject::tr("This key is from a multisig wallet. Only single-key wallets can be imported."));
    }
    // The key's prefix wins, then a BIP44, 49, 84 or 86 path.
    const std::optional<OutputType> path_type{PurposeType(path)};
    std::optional<OutputType> type{key.type ? key.type : path_type};
    const bool needs_address_type{!type};
    if (!type && !address_type.isEmpty()) {
        type = ParseOutputType(address_type.toStdString());
        if (!type || *type == OutputType::UNKNOWN) return Failed(Kind::ExtendedKey, QObject::tr("Choose a valid address type."));
    }
    ViewOnlyImport result;
    if (type) result = ParseLines({WrapKey(*type, origin + QString::fromStdString(key.key) + QStringLiteral("/<0;1>/*"))});
    result.kind = Kind::ExtendedKey;
    result.needs_address_type = needs_address_type;
    result.key_id = origin + QString::fromStdString(key.key);
    if (key.type && path_type && *key.type != *path_type) {
        //: %1 and %2 are address types, such as "Bech32 (SegWit)".
        result.warning = QObject::tr("The key's prefix says %1, but its origin path says %2. It is imported as %1. Check the wallet it came from.")
                             .arg(QmlUtil::OutputTypeLabel(*key.type), QmlUtil::OutputTypeLabel(*path_type));
    }
    return result;
}

} // namespace

ViewOnlyImport ParseViewOnlyImport(const QString& text, const QString& address_type)
{
    const QString trimmed{text.trimmed()};
    if (trimmed.isEmpty()) return {};

    const QRegularExpressionMatch origin{KEY_ORIGIN.match(trimmed)};
    const QString key_text{origin.hasMatch() ? origin.captured(3) : trimmed};
    if (const ExtendedKey key{ReadExtendedKey(key_text.toStdString())}; key.recognized) {
        const QString origin_text{origin.hasMatch() ? QStringLiteral("[%1%2]").arg(origin.captured(1), origin.captured(2)) : QString{}};
        return ParseExtendedKey(key, origin_text, origin.captured(2), address_type);
    }
    // Only a key fits after a key origin, so this is a mistyped key rather than JSON.
    if (origin.hasMatch()) {
        return Failed(ViewOnlyImport::Kind::ExtendedKey, QObject::tr("This extended public key is not valid."));
    }
    if (trimmed.startsWith(QLatin1Char('[')) || trimmed.startsWith(QLatin1Char('{'))) {
        return ParseJson(trimmed.toStdString());
    }
    return ParseLines(text.split(QLatin1Char('\n')));
}

QVariantMap DescribeViewOnlyImport(const QString& text, const QString& address_type)
{
    using Kind = ViewOnlyImport::Kind;
    const ViewOnlyImport parsed{ParseViewOnlyImport(text, address_type)};
    QVariantMap result;
    if (parsed.kind == Kind::Empty) {
        result.insert(QStringLiteral("status"), QStringLiteral("empty"));
        return result;
    }
    const QString kind{parsed.kind == Kind::ExtendedKey ? QStringLiteral("extendedKey")
                       : parsed.kind == Kind::Descriptors ? QStringLiteral("descriptors")
                       : QStringLiteral("descriptorJson")};
    result.insert(QStringLiteral("kind"), kind);
    if (!parsed.error.isEmpty()) {
        result.insert(QStringLiteral("status"), QStringLiteral("invalid"));
        result.insert(QStringLiteral("error"), parsed.error);
        result.insert(QStringLiteral("errorLine"), parsed.error_line);
        return result;
    }

    QStringList address_types;
    for (const OutputType type : parsed.output_types) address_types.append(QmlUtil::OutputTypeLabel(type));
    const int64_t now{QDateTime::currentSecsSinceEpoch()};
    std::optional<int64_t> created;
    // An address type has one active receive and one active change descriptor.
    // The wallet activates requests in order, so a later one replaces an earlier one.
    std::map<std::pair<OutputType, bool>, size_t> active_slots;
    for (size_t i = 0; i < parsed.requests.size(); ++i) {
        const ImportDescriptorRequest& request{parsed.requests[i]};
        if (!request.active) continue;
        const OutputType type{parsed.sources[i].type};
        if (parsed.sources[i].multipath) {
            active_slots[{type, false}] = i;
            active_slots[{type, true}] = i;
        } else {
            active_slots[{type, request.internal.value_or(false)}] = i;
        }
    }
    // listdescriptors leaves out "internal" for inactive descriptors, so their path tells.
    const auto is_change = [&](size_t i) {
        const ImportDescriptorRequest& request{parsed.requests[i]};
        return request.internal.value_or(!request.active && parsed.sources[i].change_path);
    };
    const auto branch_active = [&](size_t i, bool change) {
        const auto slot{active_slots.find({parsed.sources[i].type, change})};
        return slot != active_slots.end() && slot->second == i;
    };
    QString warning{parsed.warning};
    if (warning.isEmpty() && std::ranges::none_of(active_slots, [](const auto& slot) { return slot.first.second; })) {
        bool watches_change{false};
        for (size_t i = 0; i < parsed.requests.size(); ++i) watches_change |= parsed.sources[i].multipath || is_change(i);
        warning = watches_change
            ? QObject::tr("No change descriptor is active, so this wallet can't prepare a transaction that needs change.")
            : QObject::tr("Nothing here is for change addresses. Payments to the other wallet's change won't show, and this wallet can't prepare a transaction that needs change.");
    }

    // Receive and change of one key share a row, unless only one of them stays active.
    QVariantList rows;
    QStringList row_keys;
    for (size_t i = 0; i < parsed.requests.size(); ++i) {
        const ImportDescriptorRequest& request{parsed.requests[i]};
        const ViewOnlyImport::Source& source{parsed.sources[i]};
        std::optional<int64_t> time;
        // An unset timestamp here was "now".
        if (std::ranges::find(parsed.undated, i) == parsed.undated.end()) time = request.timestamp.value_or(now);
        if (time) created = std::min(created.value_or(*time), *time);

        const QString type{QmlUtil::OutputTypeLabel(source.type)};
        const std::vector<bool> branches{source.multipath ? std::vector<bool>{false, true} : std::vector<bool>{is_change(i)}};
        for (const bool change : branches) {
            const bool active{branch_active(i, change)};
            auto row_it{rows.begin()};
            for (; row_it != rows.end(); ++row_it) {
                const QVariantMap map{row_it->toMap()};
                if (map.value(QStringLiteral("addressType")) == type && row_keys[std::distance(rows.begin(), row_it)] == source.key_id &&
                    map.value(QStringLiteral("active")) == active && map.value(QStringLiteral("ranged")) == source.ranged) {
                    break;
                }
            }
            if (row_it == rows.end()) {
                row_keys.append(source.key_id);
                rows.append(QVariantMap{{QStringLiteral("addressType"), type},
                                        {QStringLiteral("key"), source.key},
                                        {QStringLiteral("receive"), false},
                                        {QStringLiteral("change"), false},
                                        {QStringLiteral("active"), active},
                                        {QStringLiteral("ranged"), source.ranged},
                                        {QStringLiteral("createdTime"), qlonglong(-1)}});
                row_it = std::prev(rows.end());
            }
            QVariantMap row{row_it->toMap()};
            row.insert(change ? QStringLiteral("change") : QStringLiteral("receive"), true);
            if (time) {
                const qlonglong row_time{row.value(QStringLiteral("createdTime")).toLongLong()};
                row.insert(QStringLiteral("createdTime"), row_time < 0 ? qlonglong(*time) : std::min(row_time, qlonglong(*time)));
            }
            *row_it = row;
        }
    }
    QStringList descriptors;
    for (const ImportDescriptorRequest& request : parsed.requests) descriptors.append(QString::fromStdString(request.descriptor));
    result.insert(QStringLiteral("importId"), parsed.kind == Kind::ExtendedKey ? parsed.key_id : descriptors.join(QLatin1Char('\n')));
    result.insert(QStringLiteral("status"), QStringLiteral("valid"));
    result.insert(QStringLiteral("descriptorCount"), qulonglong(parsed.descriptor_count));
    result.insert(QStringLiteral("addressTypes"), address_types);
    // A key waiting for its address type has no date either.
    result.insert(QStringLiteral("needsBirthDate"), !parsed.undated.empty() || (parsed.needs_address_type && parsed.requests.empty()));
    result.insert(QStringLiteral("createdTime"), qlonglong(created.value_or(-1)));
    result.insert(QStringLiteral("needsAddressType"), parsed.needs_address_type);
    result.insert(QStringLiteral("warning"), warning);
    result.insert(QStringLiteral("rows"), rows);
    if (parsed.needs_address_type) {
        QVariantList options;
        for (const OutputType type : {OutputType::BECH32, OutputType::BECH32M, OutputType::P2SH_SEGWIT, OutputType::LEGACY}) {
            options.append(QVariantMap{{QStringLiteral("id"), QString::fromStdString(FormatOutputType(type))},
                                       {QStringLiteral("label"), QmlUtil::OutputTypeLabel(type)}});
        }
        result.insert(QStringLiteral("addressTypeOptions"), options);
    }
    return result;
}

int64_t ResolveImportTimes(std::vector<ImportDescriptorRequest>& requests, int64_t now)
{
    int64_t oldest{now};
    for (ImportDescriptorRequest& request : requests) {
        request.timestamp = request.timestamp.value_or(now);
        oldest = std::min(oldest, *request.timestamp);
    }
    return oldest;
}

bool DescriptorsSaved(const wallet::CWallet& wallet, const std::vector<ImportDescriptorRequest>& requests)
{
    LOCK(wallet.cs_wallet);
    for (const ImportDescriptorRequest& request : requests) {
        FlatSigningProvider keys;
        std::string error;
        auto parsed{Parse(request.descriptor, keys, error, /*require_checksum=*/false)};
        if (parsed.empty()) return false;
        for (auto& descriptor : parsed) {
            if (!wallet.GetDescriptorScriptPubKeyMan(wallet::WalletDescriptor{std::move(descriptor), 0, 0, 0, 0})) return false;
        }
    }
    return true;
}
