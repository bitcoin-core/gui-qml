// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_WALLETBACKUPMODEL_H
#define BITCOIN_QML_MODELS_WALLETBACKUPMODEL_H

#include <qml/asynctask.h>
#include <qml/models/backupio.h>
#include <qml/walletsession.h>

#include <memory>
#include <optional>

#include <QObject>
#include <QString>

class WalletBackupModel : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(bool overwriteConfirmationPending READ overwriteConfirmationPending NOTIFY overwriteConfirmationChanged)
    Q_PROPERTY(QString pendingOverwritePath READ pendingOverwritePath NOTIFY overwriteConfirmationChanged)

public:
    explicit WalletBackupModel(std::shared_ptr<WalletSession> session = nullptr,
                               QObject* parent = nullptr,
                               std::shared_ptr<backup::FileGuard> file_guard = nullptr);
    ~WalletBackupModel() override;

    bool busy() const { return m_backup_task && m_backup_task->busy(); }
    QString error() const { return m_error; }
    bool overwriteConfirmationPending() const { return m_pending_proposal.has_value(); }
    QString pendingOverwritePath() const;

    void setFileGuard(std::shared_ptr<backup::FileGuard> file_guard);
    void stop();
    Q_INVOKABLE bool backupWallet(const QString& path);
    Q_INVOKABLE bool confirmOverwrite();
    Q_INVOKABLE void cancelOverwrite();
    Q_INVOKABLE void clearError();

Q_SIGNALS:
    void busyChanged();
    void errorChanged();
    void overwriteConfirmationChanged();
    void backupFinished(bool success, const QString& error);

private:
    void setError(const QString& error);
    void clearPendingOverwrite();
    static QString errorMessageFor(backup::Error error);

    std::shared_ptr<WalletSession> m_session;
    std::shared_ptr<backup::FileGuard> m_file_guard;
    std::unique_ptr<execution::AsyncTask> m_backup_task;
    std::optional<backup::Proposal> m_pending_proposal;
    QString m_error;
};

#endif // BITCOIN_QML_MODELS_WALLETBACKUPMODEL_H
