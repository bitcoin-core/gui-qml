// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_WALLETCREATIONCONTROLLER_H
#define BITCOIN_QML_WALLETCREATIONCONTROLLER_H

#include <qml/guithread.h>
#include <qml/models/signerdiscoverymodel.h>
#include <qml/models/walletcreationmodel.h>
#include <qml/models/walletlifecycleoperation.h>
#include <qml/models/walletvalidationmodel.h>
#include <qml/walletrestoration.h>

#include <atomic>
#include <functional>
#include <memory>

#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>

class WalletManager;
namespace interfaces { class Node; }

/** Creating, restoring and migrating wallets. Each action is a
 * WalletLifecycleOperation the caller binds to; the controller keeps the active
 * one, accepts one at a time, and owns external signer discovery for creation.
 * Wallets it opens are attached by the wallet list. */
class WalletCreationController final : public QObject
{
    Q_OBJECT
    //! The latest operation the controller started, or null.
    Q_PROPERTY(WalletLifecycleOperation* operation READ operation NOTIFY operationChanged)
    Q_PROPERTY(SignerDiscoveryModel* signers READ signers NOTIFY signersChanged)
    //! One connected signer was found and can create a wallet.

public:
    struct Callbacks {
        interfaces::Node* node{nullptr};
        std::shared_ptr<WalletManager> manager;
        std::shared_ptr<walletcreation::StartGuard> creation_guard;
        std::shared_ptr<std::atomic_bool> names_ready, shutdown_gate;
        guithread::Post post;
        WalletValidationModel::Queues wallet_list_queues{};
        //! The wallet list accepts a new operation now.
        std::function<bool()> accepting;
        //! A wallet load or creation is in progress.
        std::function<bool()> loading;
        //! The wallet list is ready; otherwise unavailable() says why not.
        std::function<bool()> ready;
        std::function<QString()> unavailable;
        //! The active operation changed what the wallet list must observe.
        std::function<void()> context_changed;
    };
    WalletCreationController(Callbacks host, QObject* parent);

    WalletLifecycleOperation* operation() const { return m_operation; }
    //! An accepted operation is still running.
    bool busy() const;
    //! Inside an start: the wallet list must not start a load.
    bool startingWork() const { return m_starting; }
    SignerDiscoveryModel* signers() const { return m_signers; }
    bool canCreateExternalSignerWallet() const;

    //! A creation form for C++ callers, who own it. QML declares a
    //! WalletCreationModel and binds its creation property instead.
    WalletCreationModel* newCreation();
    //! Supplies \p editor's services and follows it until it is destroyed.
    void attachEntry(WalletCreationModel* editor);
    Q_INVOKABLE WalletLifecycleOperation* restore(const QUrl& source);
    Q_INVOKABLE WalletLifecycleOperation* restoreLocalFile(const QString& path) { return restore(QUrl::fromLocalFile(path)); }
    //! Offers to migrate legacy wallet \p wallet_id; the operation asks first.
    Q_INVOKABLE WalletLifecycleOperation* migrate(const QString& wallet_id);
    WalletValidationModel* createValidationModel();
    Q_INVOKABLE void refreshSigners();

    //! Starts creating a wallet without a form.
    WalletLifecycleOperation* create(WalletCreationModel::Kind kind, const QString& name, const QString& key = {}, const QString& passphrase = {});
    //! Starts a confirmed migration of \p path with \p passphrase.
    WalletLifecycleOperation* migrateConfirmed(const QString& path, const QString& passphrase = {});
    //! Starts restoring from \p path without the URL form.
    WalletLifecycleOperation* restorePath(const QString& path);
    //! Forgets a finished active operation.
    void clear();
    //! The wallet list's load superseded the active operation.
    void supersede() { m_operation.clear(); }
    WalletLifecycleOperation::Services operationServices();

    void setSignerExecutor(execution::Executor& executor, guithread::Post post = {});
    void setSignerCallbacks(signerdiscovery::Callbacks callbacks);
    void close();
    //! Signer discovery finished its background work.
    bool drained() const { return !m_signers || m_signers->drained(); }

Q_SIGNALS:
    void operationChanged();
    //! The active operation started or finished running.
    void busyChanged();
    void signersChanged();
    void signersDrained();
    //! Forms re-check what they can create.
    void capabilitiesChanged();
    void migrationOffered(WalletLifecycleOperation* operation);

private:
    friend class WalletQmlControllerTests;
    WalletCreationModel::Services creationServices();
    void track(WalletLifecycleOperation* operation);
    //! Keeps a refused operation as the active one so its error shows.
    void showRefused(WalletLifecycleOperation* operation);
    WalletLifecycleOperation* startRestoration(walletrestoration::Request request);

    Callbacks m_host;
    bool m_closed{false};
    bool m_starting{false};
    bool m_busy{false};
    QPointer<WalletLifecycleOperation> m_operation;
    SignerDiscoveryModel* m_signers{nullptr};
    guithread::Post m_signer_post;
    execution::Executor* m_signer_executor{nullptr};
    signerdiscovery::Callbacks m_signer_callbacks;
};

#endif // BITCOIN_QML_WALLETCREATIONCONTROLLER_H
