// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_WALLETRECEIVECALLBACKS_H
#define BITCOIN_QML_WALLETRECEIVECALLBACKS_H
#include <qml/models/walletreceivemodel.h>
#include <qml/models/backupio.h>
#include <qml/guithread.h>

WalletReceiveModel::Callbacks MakeReceiveCallbacks(const std::shared_ptr<walletopening::Session>& opening,
    const std::shared_ptr<walletrequests::Store>& store, guithread::Post post,
    std::shared_ptr<backup::FileGuard> guard);
#endif // BITCOIN_QML_WALLETRECEIVECALLBACKS_H
