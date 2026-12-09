// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_WALLETLIFECYCLEOPERATIONINTERFACE_H
#define BITCOIN_QML_WALLETLIFECYCLEOPERATIONINTERFACE_H
#include <qml/walletcreation.h>
#include <QtPlugin>

// A typed GUI-only interface shared with component fixtures. This queue never
// discovers model properties dynamically or owns the underlying wallet work.
class WalletLifecycleOperationInterface {
public:
    virtual ~WalletLifecycleOperationInterface() = default;
    virtual QString operationId() const = 0;
    virtual bool busy() const = 0;
    virtual bool terminal() const = 0;
    virtual bool hasPrompt() const = 0;
    //! The prompt the operation waits on now, or null.
    virtual const QObject* activePrompt() const = 0;
    virtual WalletActionResult dismiss() = 0;
    virtual QMetaObject::Connection observe(QObject* context, std::function<void()> changed) = 0;
};
Q_DECLARE_INTERFACE(WalletLifecycleOperationInterface, "org.bitcoincore.WalletLifecycleOperationInterface/1.0")
#endif // BITCOIN_QML_WALLETLIFECYCLEOPERATIONINTERFACE_H
