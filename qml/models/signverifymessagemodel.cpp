// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/signverifymessagemodel.h>

#include <common/signmessage.h>
#include <interfaces/wallet.h>
#include <key_io.h>
#include <qml/models/walletunlock.h>
#include <qml/util.h>
#include <support/allocators/secure.h>

namespace {
std::optional<PKHash> LegacyP2PKHFromAddress(const QString& address)
{
    const CTxDestination destination{DecodeDestination(address.trimmed().toStdString())};
    if (const auto* pkhash{std::get_if<PKHash>(&destination)}) {
        return *pkhash;
    }
    return std::nullopt;
}
} // namespace

SignVerifyMessageModel::SignVerifyMessageModel(std::shared_ptr<WalletSession> session, QObject* parent)
    : QObject(parent)
{
    setWalletSession(std::move(session));
}

SignVerifyMessageModel::~SignVerifyMessageModel()
{
    detachWallet();
}

void SignVerifyMessageModel::setWalletSession(std::shared_ptr<WalletSession> session)
{
    if (m_session == session) return;
    if (m_sign_task) m_sign_task->stop();
    m_sign_task.reset();
    m_session = std::move(session);
    if (m_session) {
        m_sign_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(),
            execution::SingleFlightPolicy::RejectIfBusy,
            [this] { Q_EMIT signingChanged(); });
    }
    clear();
}

void SignVerifyMessageModel::detachWallet()
{
    if (m_sign_task) m_sign_task->stop();
    m_session.reset();
}

void SignVerifyMessageModel::setSecurityStateChangedFn(SecurityStateChangedFn fn)
{
    m_security_state_changed = std::move(fn);
}

bool SignVerifyMessageModel::isLegacyP2PKHAddress(const QString& address) const
{
    return LegacyP2PKHFromAddress(address).has_value();
}

bool SignVerifyMessageModel::signMessage(const QString& address, const QString& message)
{
    return signMessageInternal(address, message, std::nullopt);
}

bool SignVerifyMessageModel::signMessageWithPassphrase(const QString& address, const QString& message, const QString& passphrase)
{
    return signMessageInternal(address, message, passphrase);
}

bool SignVerifyMessageModel::signMessageInternal(const QString& address, const QString& message, const std::optional<QString>& passphrase)
{
    clearSigningStatus();

    if (!m_session || !m_sign_task) {
        setSignature(QString());
        setSigningStatus(tr("No wallet is selected."));
        Q_EMIT signingFinished(false);
        return false;
    }
    const auto pkhash{LegacyP2PKHFromAddress(address)};
    if (!pkhash) {
        setSignature(QString());
        setSigningStatus(tr("Enter a legacy P2PKH bitcoin address."));
        Q_EMIT signingFinished(false);
        return false;
    }

    struct SignResult {
        bool ok{false};
        QString signature;
        QString error;
        bool needs_unlock{false};
        bool security_changed{false};
    };

    auto shared_passphrase = std::make_shared<std::optional<SecureString>>(
        passphrase.has_value()
            ? std::optional<SecureString>{QmlUtil::SecureStringFromQString(*passphrase)}
            : std::nullopt);
    auto session = m_session;
    const std::string msg_str = message.toStdString();

    const bool accepted = m_sign_task->run([session, pkhash = *pkhash, msg_str, shared_passphrase]() mutable -> SignResult {
        SignResult out;
        auto clear_pass = [&] {
            if (shared_passphrase->has_value()) {
                QmlUtil::ClearSecureString(**shared_passphrase);
                shared_passphrase->reset();
            }
        };
        auto* wallet = session->unsafeWalletForCoreStrand();
        if (!wallet) {
            clear_pass();
            out.error = tr("No wallet is selected.");
            return out;
        }

        bool relock{false};
        if (wallet->isCrypted() && wallet->isLocked()) {
            if (!shared_passphrase->has_value()) {
                out.error = tr("Enter your wallet password to sign this message.");
                out.needs_unlock = true;
                return out;
            }
            const auto unlock_res = TryUnlockWithPassphrase(*wallet, **shared_passphrase);
            clear_pass();
            if (unlock_res == WalletUnlockResult::IncorrectPassphrase) {
                out.error = tr("The wallet password you entered was incorrect.");
                return out;
            }
            if (unlock_res == WalletUnlockResult::UnlockedNowRelockRequired) {
                relock = true;
                out.security_changed = true;
            }
        } else {
            clear_pass();
        }

        WalletRelockGuard relock_guard{*wallet, [&] { out.security_changed = true; }, relock};
        std::string signature;
        const SigningResult result{wallet->signMessage(msg_str, pkhash, signature)};
        relock_guard.relock();

        if (result != SigningResult::OK) {
            out.error = QString::fromStdString(SigningResultString(result));
            return out;
        }

        out.ok = true;
        out.signature = QString::fromStdString(signature);
        return out;
    }, [this](SignResult out) {
        if (out.security_changed) notifySecurityStateChanged();
        if (!out.ok) {
            setSigningStatus(out.error, out.needs_unlock);
            Q_EMIT signingFinished(false);
            return;
        }
        setSignature(out.signature);
        Q_EMIT signingFinished(true);
    }, [this](std::exception_ptr) {
        setSigningStatus(tr("Message signing failed."));
        Q_EMIT signingFinished(false);
    });

    if (!accepted && shared_passphrase->has_value()) {
        QmlUtil::ClearSecureString(**shared_passphrase);
        shared_passphrase->reset();
    }
    return accepted;
}

bool SignVerifyMessageModel::verifyMessage(const QString& address, const QString& message, const QString& signature) const
{
    if (!LegacyP2PKHFromAddress(address)) {
        return false;
    }
    if (signature.trimmed().isEmpty()) {
        return false;
    }
    return MessageVerify(
        address.trimmed().toStdString(),
        signature.trimmed().toStdString(),
        message.toStdString()) == MessageVerificationResult::OK;
}

void SignVerifyMessageModel::clear()
{
    clearSigningStatus();
    setSignature(QString());
}

void SignVerifyMessageModel::clearSigningStatus()
{
    setSigningStatus(QString());
}

void SignVerifyMessageModel::setSigningStatus(const QString& error, bool needs_unlock)
{
    if (m_signing_error != error) {
        m_signing_error = error;
        Q_EMIT signingErrorChanged();
    }
    if (m_signing_needs_unlock != needs_unlock) {
        m_signing_needs_unlock = needs_unlock;
        Q_EMIT signingNeedsUnlockChanged();
    }
}

void SignVerifyMessageModel::setSignature(const QString& signature)
{
    if (m_signature != signature) {
        m_signature = signature;
        Q_EMIT signatureChanged();
    }
}

void SignVerifyMessageModel::notifySecurityStateChanged()
{
    if (m_security_state_changed) {
        m_security_state_changed();
    }
}
