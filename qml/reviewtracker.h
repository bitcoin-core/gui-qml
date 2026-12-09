// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_REVIEWTRACKER_H
#define BITCOIN_QML_REVIEWTRACKER_H

#include <QObject>

class TransactionReviewModel;

// GUI lifetime registration only. A review does not depend on its owner's
// wallet model or gain access to wallet/domain operations through this observer.
class ReviewTracker
{
public:
    virtual ~ReviewTracker() = default;
    virtual void registerReview(TransactionReviewModel* review) = 0;
};

Q_DECLARE_INTERFACE(ReviewTracker, "org.bitcoincore.qt.reviewtracker/1.0")

#endif // BITCOIN_QML_REVIEWTRACKER_H
