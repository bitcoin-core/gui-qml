// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/walletsecuritymodel.h>

#include <interfaces/wallet.h>
#include <qml/util.h>
#include <support/allocators/secure.h>

WalletSecurityModel::WalletSecurityModel(std::shared_ptr<WalletSession> session, QObject* parent)
    : QObject(parent)
    , m_session(std::move(session))
{
    if (m_session) {
        if (auto* wallet = m_session->transitionalWallet()) {
            m_is_encrypted = wallet->isCrypted();
            m_is_locked = wallet->isLocked();
        }
        m_refresh_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(), execution::SingleFlightPolicy::Coalesce);
        m_command_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(),
            execution::SingleFlightPolicy::RejectIfBusy,
            [this] { Q_EMIT busyChanged(); });
    }
}

WalletSecurityModel::~WalletSecurityModel()
{
    stop();
}

void WalletSecurityModel::stop()
{
    if (m_refresh_task) m_refresh_task->stop();
    if (m_command_task) m_command_task->stop();
    m_session.reset();
}

void WalletSecurityModel::refreshState()
{
    if (!m_session || !m_refresh_task) return;
    auto session = m_session;
    m_refresh_task->run([session]() -> std::pair<bool, bool> {
        auto* wallet = session->unsafeWalletForCoreStrand();
        if (!wallet) return {false, false};
        return {wallet->isCrypted(), wallet->isLocked()};
    }, [this](std::pair<bool, bool> state) {
        applyState(state.first, state.second);
    });
}

bool WalletSecurityModel::encryptWallet(const QString& passphrase)
{
    clearError();
    if (!m_session || !m_command_task) {
        const QString err = tr("No wallet is selected.");
        setError(err);
        Q_EMIT encryptFinished(false, err);
        return false;
    }
    if (m_session->privateKeysDisabled()) {
        const QString err = tr("This wallet does not have private keys to encrypt.");
        setError(err);
        Q_EMIT encryptFinished(false, err);
        return false;
    }
    if (passphrase.isEmpty()) {
        const QString err = tr("Enter a password to encrypt this wallet.");
        setError(err);
        Q_EMIT encryptFinished(false, err);
        return false;
    }

    auto secure_pass = std::make_shared<SecureString>(QmlUtil::SecureStringFromQString(passphrase));
    auto session = m_session;
    struct Result {
        bool ok{false};
        bool encrypted{false};
        bool locked{false};
        QString error;
    };
    const bool accepted = m_command_task->run([session, secure_pass]() mutable -> Result {
        Result out;
        auto* wallet = session->unsafeWalletForCoreStrand();
        if (!wallet) {
            QmlUtil::ClearSecureString(*secure_pass);
            out.error = tr("No wallet is selected.");
            return out;
        }
        out.ok = wallet->encryptWallet(*secure_pass);
        QmlUtil::ClearSecureString(*secure_pass);
        out.encrypted = wallet->isCrypted();
        out.locked = wallet->isLocked();
        if (!out.ok) out.error = tr("Wallet encryption failed.");
        return out;
    }, [this](Result out) {
        applyState(out.encrypted, out.locked);
        setError(out.error);
        Q_EMIT encryptFinished(out.ok, out.error);
    }, [this](std::exception_ptr) {
        const QString err = tr("Wallet encryption failed.");
        setError(err);
        Q_EMIT encryptFinished(false, err);
    });
    if (!accepted) QmlUtil::ClearSecureString(*secure_pass);
    return accepted;
}

bool WalletSecurityModel::changeWalletPassphrase(const QString& old_passphrase, const QString& new_passphrase)
{
    clearError();
    if (!m_session || !m_command_task) {
        const QString err = tr("No wallet is selected.");
        setError(err);
        Q_EMIT passphraseChangeFinished(false, err);
        return false;
    }
    if (m_session->privateKeysDisabled()) {
        const QString err = tr("This wallet does not have private keys to encrypt.");
        setError(err);
        Q_EMIT passphraseChangeFinished(false, err);
        return false;
    }
    if (old_passphrase.isEmpty() || new_passphrase.isEmpty()) {
        const QString err = tr("Enter both your current and new passwords.");
        setError(err);
        Q_EMIT passphraseChangeFinished(false, err);
        return false;
    }

    auto old_secure = std::make_shared<SecureString>(QmlUtil::SecureStringFromQString(old_passphrase));
    auto new_secure = std::make_shared<SecureString>(QmlUtil::SecureStringFromQString(new_passphrase));
    auto session = m_session;
    struct Result {
        bool ok{false};
        bool encrypted{false};
        bool locked{false};
        QString error;
    };
    const bool accepted = m_command_task->run([session, old_secure, new_secure]() mutable -> Result {
        Result out;
        auto* wallet = session->unsafeWalletForCoreStrand();
        if (!wallet) {
            QmlUtil::ClearSecureString(*old_secure);
            QmlUtil::ClearSecureString(*new_secure);
            out.error = tr("No wallet is selected.");
            return out;
        }
        out.ok = static_cast<bool>(wallet->changeWalletPassphrase(*old_secure, *new_secure));
        QmlUtil::ClearSecureString(*old_secure);
        QmlUtil::ClearSecureString(*new_secure);
        out.encrypted = wallet->isCrypted();
        out.locked = wallet->isLocked();
        if (!out.ok) out.error = tr("The current wallet password was incorrect.");
        return out;
    }, [this](Result out) {
        applyState(out.encrypted, out.locked);
        setError(out.error);
        Q_EMIT passphraseChangeFinished(out.ok, out.error);
    }, [this](std::exception_ptr) {
        const QString err = tr("Could not change wallet password.");
        setError(err);
        Q_EMIT passphraseChangeFinished(false, err);
    });
    if (!accepted) {
        QmlUtil::ClearSecureString(*old_secure);
        QmlUtil::ClearSecureString(*new_secure);
    }
    return accepted;
}

void WalletSecurityModel::clearError()
{
    setError({});
}

void WalletSecurityModel::setError(const QString& error)
{
    if (m_error != error) {
        m_error = error;
        Q_EMIT errorChanged();
    }
}

void WalletSecurityModel::applyState(bool encrypted, bool locked)
{
    if (m_is_encrypted != encrypted || m_is_locked != locked) {
        m_is_encrypted = encrypted;
        m_is_locked = locked;
        Q_EMIT securityStateChanged();
    }
}
