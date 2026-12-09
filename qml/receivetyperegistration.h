// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_RECEIVETYPEREGISTRATION_H
#define BITCOIN_QML_RECEIVETYPEREGISTRATION_H
#include <qml/models/walletreceivemodel.h>
#include <QQmlEngine>

inline void RegisterReceiveTypes()
{
    constexpr auto uri = "org.bitcoincore.qt";
    qmlRegisterUncreatableType<WalletReceiveModel>(uri, 1, 0, "WalletReceiveModel", "Owned by a wallet");
    qmlRegisterUncreatableType<PaymentRequestEditorModel>(uri, 1, 0, "PaymentRequestEditorModel", "Owned by the receive editor factory");
    qmlRegisterUncreatableType<RequestPaymentModel>(uri, 1, 0, "RequestPaymentModel", "Created by a payment request editor");
    qmlRegisterUncreatableType<ReceivedPaymentsModel>(uri, 1, 0, "ReceivedPaymentsModel", "Owned by a wallet");
    qmlRegisterUncreatableType<AddressReservationModel>(uri, 1, 0, "AddressReservationModel", "Owned by a wallet receive model");
    qmlRegisterUncreatableType<ReceiveAuthorizationPrompt>(uri, 1, 0, "ReceiveAuthorizationPrompt", "Created by an address reservation");
    qmlRegisterUncreatableType<RequestSharingModel>(uri, 1, 0, "RequestSharingModel", "Owned by a payment request");
    qmlRegisterUncreatableType<ShareOperation>(uri, 1, 0, "ShareOperation", "Created by a sharing action");
    qmlRegisterUncreatableType<RequestImageExportOperation>(uri, 1, 0, "RequestImageExportOperation", "Created by an export action");
    qmlRegisterUncreatableMetaObject(ReceiveError::staticMetaObject, uri, 1, 0, "ReceiveError", "Value type");
    qmlRegisterUncreatableMetaObject(ReceiveTypeStatus::staticMetaObject, uri, 1, 0, "ReceiveTypeStatus", "Value type");
    qmlRegisterUncreatableMetaObject(SharingError::staticMetaObject, uri, 1, 0, "SharingError", "Value type");
    qmlRegisterUncreatableMetaObject(RequestImageExportError::staticMetaObject, uri, 1, 0, "RequestImageExportError", "Value type");
    qRegisterMetaType<RequestSaveResult>(); qRegisterMetaType<ShareResult>();
}
#endif // BITCOIN_QML_RECEIVETYPEREGISTRATION_H
