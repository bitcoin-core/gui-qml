// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_WALLETBACKUPMODEL_H
#define BITCOIN_QML_MODELS_WALLETBACKUPMODEL_H

#include <qml/asynctask.h>
#include <qml/walletsession.h>

#include <memory>

#include <QObject>
#include <QString>

class WalletBackupModel : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)

public:
    explicit WalletBackupModel(std::shared_ptr<WalletSession> session = nullptr, QObject* parent = nullptr);
    ~WalletBackupModel() override;

    bool busy() const { return m_backup_task && m_backup_task->busy(); }
    QString error() const { return m_error; }

    void stop();
    Q_INVOKABLE bool backupWallet(const QString& path);
    Q_INVOKABLE void clearError();

Q_SIGNALS:
    void busyChanged();
    void errorChanged();
    void backupFinished(bool success, const QString& error);

private:
    void setError(const QString& error);

    std::shared_ptr<WalletSession> m_session;
    std::unique_ptr<execution::AsyncTask> m_backup_task;
    QString m_error;
};

#endif // BITCOIN_QML_MODELS_WALLETBACKUPMODEL_H
