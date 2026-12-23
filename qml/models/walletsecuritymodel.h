// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_WALLETSECURITYMODEL_H
#define BITCOIN_QML_MODELS_WALLETSECURITYMODEL_H

#include <qml/asynctask.h>
#include <qml/walletsession.h>

#include <memory>

#include <QObject>
#include <QString>

class WalletSecurityModel : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool isEncrypted READ isEncrypted NOTIFY securityStateChanged)
    Q_PROPERTY(bool isLocked READ isLocked NOTIFY securityStateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)

public:
    explicit WalletSecurityModel(std::shared_ptr<WalletSession> session = nullptr, QObject* parent = nullptr);
    ~WalletSecurityModel() override;

    bool isEncrypted() const { return m_is_encrypted; }
    bool isLocked() const { return m_is_locked; }
    bool busy() const { return m_command_task && m_command_task->busy(); }
    QString error() const { return m_error; }

    void stop();
    void refreshState();
    Q_INVOKABLE bool encryptWallet(const QString& passphrase);
    Q_INVOKABLE bool changeWalletPassphrase(const QString& old_passphrase, const QString& new_passphrase);
    Q_INVOKABLE void clearError();

Q_SIGNALS:
    void securityStateChanged();
    void busyChanged();
    void errorChanged();
    void encryptFinished(bool success, const QString& error);
    void passphraseChangeFinished(bool success, const QString& error);

private:
    void setError(const QString& error);
    void applyState(bool encrypted, bool locked);

    std::shared_ptr<WalletSession> m_session;
    std::unique_ptr<execution::AsyncTask> m_refresh_task;
    std::unique_ptr<execution::AsyncTask> m_command_task;
    bool m_is_encrypted{false};
    bool m_is_locked{false};
    QString m_error;
};

#endif // BITCOIN_QML_MODELS_WALLETSECURITYMODEL_H
