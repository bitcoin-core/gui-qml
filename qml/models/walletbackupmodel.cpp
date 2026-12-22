// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/walletbackupmodel.h>

#include <interfaces/wallet.h>

#include <QUrl>

WalletBackupModel::WalletBackupModel(std::shared_ptr<WalletSession> session, QObject* parent)
    : QObject(parent)
    , m_session(std::move(session))
{
    if (m_session) {
        m_backup_task = std::make_unique<execution::AsyncTask>(
            m_session->coreStrand(),
            execution::SingleFlightPolicy::RejectIfBusy,
            [this] { Q_EMIT busyChanged(); });
    }
}

WalletBackupModel::~WalletBackupModel()
{
    stop();
}

void WalletBackupModel::stop()
{
    if (m_backup_task) m_backup_task->stop();
    m_session.reset();
}

bool WalletBackupModel::backupWallet(const QString& path)
{
    clearError();
    if (!m_session || !m_backup_task) {
        const QString err = tr("No wallet is selected.");
        setError(err);
        Q_EMIT backupFinished(false, err);
        return false;
    }

    QString target_path = path.trimmed();
    const QUrl url(target_path);
    if (url.isLocalFile()) target_path = url.toLocalFile();
    if (target_path.isEmpty()) {
        const QString err = tr("Choose a destination file for the wallet backup.");
        setError(err);
        Q_EMIT backupFinished(false, err);
        return false;
    }

    auto session = m_session;
    return m_backup_task->run([session, target = target_path.toStdString()]() -> QString {
        auto* wallet = session->unsafeWalletForCoreStrand();
        if (!wallet) return tr("No wallet is selected.");
        if (!wallet->backupWallet(target)) {
            return tr("Wallet backup failed.");
        }
        return {};
    }, [this](QString err) {
        setError(err);
        Q_EMIT backupFinished(err.isEmpty(), err);
    }, [this](std::exception_ptr) {
        const QString err = tr("Wallet backup failed.");
        setError(err);
        Q_EMIT backupFinished(false, err);
    });
}

void WalletBackupModel::clearError()
{
    setError({});
}

void WalletBackupModel::setError(const QString& error)
{
    if (m_error != error) {
        m_error = error;
        Q_EMIT errorChanged();
    }
}
