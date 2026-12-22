// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/walletbackupmodel.h>

#include <interfaces/wallet.h>

WalletBackupModel::WalletBackupModel(std::shared_ptr<WalletSession> session,
                                     QObject* parent,
                                     std::shared_ptr<backup::FileGuard> file_guard)
    : QObject(parent)
    , m_session(std::move(session))
    , m_file_guard(file_guard ? std::move(file_guard) : std::make_shared<backup::FileGuard>())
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

QString WalletBackupModel::pendingOverwritePath() const
{
    if (!m_pending_proposal) return {};
    return QString::fromUtf8(m_pending_proposal->path.data(),
                             static_cast<qsizetype>(m_pending_proposal->path.size()));
}

void WalletBackupModel::setFileGuard(std::shared_ptr<backup::FileGuard> file_guard)
{
    m_file_guard = file_guard ? std::move(file_guard) : std::make_shared<backup::FileGuard>();
}

void WalletBackupModel::stop()
{
    clearPendingOverwrite();
    if (m_backup_task) m_backup_task->stop();
    m_session.reset();
}

QString WalletBackupModel::errorMessageFor(backup::Error error)
{
    switch (error) {
    case backup::Error::None:
        return {};
    case backup::Error::InvalidPath:
    case backup::Error::Inspection:
        return tr("Choose a valid destination file for the wallet backup.");
    case backup::Error::UnsupportedTarget:
        return tr("Cannot back up to a symbolic link or non-file destination.");
    case backup::Error::WalletFile:
        return tr("Cannot overwrite an active wallet database file.");
    case backup::Error::Changed:
        return tr("The backup destination changed before the backup could be saved. Please try again.");
    case backup::Error::Staging:
    case backup::Error::CoreBackup:
    case backup::Error::Install:
    case backup::Error::Unknown:
    case backup::Error::Transport:
        return tr("Wallet backup failed.");
    }
    return tr("Wallet backup failed.");
}

bool WalletBackupModel::backupWallet(const QString& path)
{
    clearError();
    clearPendingOverwrite();
    if (!m_session || !m_backup_task) {
        const QString err = tr("No wallet is selected.");
        setError(err);
        Q_EMIT backupFinished(false, err);
        return false;
    }

    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        const QString err = tr("Choose a destination file for the wallet backup.");
        setError(err);
        Q_EMIT backupFinished(false, err);
        return false;
    }

    struct BackupOutcome {
        backup::Error error{backup::Error::None};
        bool needs_confirmation{false};
        backup::Proposal proposal;
    };

    auto session = m_session;
    auto guard = m_file_guard;
    const auto raw_bytes = trimmed.toUtf8();
    const std::string raw_path(raw_bytes.constData(), static_cast<size_t>(raw_bytes.size()));

    return m_backup_task->run([session, guard, raw_path]() -> BackupOutcome {
        BackupOutcome out;
        auto* wallet = session->unsafeWalletForCoreStrand();
        if (!wallet) {
            out.error = backup::Error::Unknown;
            return out;
        }
        auto proposal = backup::Screen(backup::Inspect(raw_path, wallet->getWalletName()), *guard);
        if (proposal.error != backup::Error::None) {
            out.error = proposal.error;
            return out;
        }
        // When appending .bak changes the selected filename to an already-existing
        // file, the native Save dialog did not ask to overwrite that target (#1082).
        if (proposal.exists && proposal.renamed) {
            out.needs_confirmation = true;
            out.proposal = std::move(proposal);
            return out;
        }
        const bool approved = proposal.exists || proposal.renamed;
        const auto result = backup::Write(
            proposal, approved,
            [wallet](const std::string& staged_path) { return wallet->backupWallet(staged_path); },
            *guard);
        out.error = result.error;
        return out;
    }, [this](BackupOutcome out) {
        if (out.needs_confirmation) {
            m_pending_proposal = std::move(out.proposal);
            Q_EMIT overwriteConfirmationChanged();
            return;
        }
        const QString err = errorMessageFor(out.error);
        setError(err);
        Q_EMIT backupFinished(err.isEmpty(), err);
    }, [this](std::exception_ptr) {
        const QString err = tr("Wallet backup failed.");
        setError(err);
        Q_EMIT backupFinished(false, err);
    });
}

bool WalletBackupModel::confirmOverwrite()
{
    if (!m_pending_proposal || !m_session || !m_backup_task) {
        return false;
    }
    clearError();
    auto proposal = *m_pending_proposal;
    auto session = m_session;
    auto guard = m_file_guard;

    const bool accepted = m_backup_task->run([session, guard, proposal]() -> backup::Error {
        auto* wallet = session->unsafeWalletForCoreStrand();
        if (!wallet) return backup::Error::Unknown;
        const auto result = backup::Write(
            proposal, /*destination_approved=*/true,
            [wallet](const std::string& staged_path) { return wallet->backupWallet(staged_path); },
            *guard);
        return result.error;
    }, [this](backup::Error error) {
        const QString err = errorMessageFor(error);
        setError(err);
        Q_EMIT backupFinished(err.isEmpty(), err);
    }, [this](std::exception_ptr) {
        const QString err = tr("Wallet backup failed.");
        setError(err);
        Q_EMIT backupFinished(false, err);
    });

    if (accepted) {
        clearPendingOverwrite();
    }
    return accepted;
}

void WalletBackupModel::cancelOverwrite()
{
    clearPendingOverwrite();
}

void WalletBackupModel::clearError()
{
    setError({});
}

void WalletBackupModel::clearPendingOverwrite()
{
    if (!m_pending_proposal) return;
    m_pending_proposal.reset();
    Q_EMIT overwriteConfirmationChanged();
}

void WalletBackupModel::setError(const QString& error)
{
    if (m_error != error) {
        m_error = error;
        Q_EMIT errorChanged();
    }
}
