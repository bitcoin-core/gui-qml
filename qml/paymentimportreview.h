// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_PAYMENTIMPORTREVIEW_H
#define BITCOIN_QML_PAYMENTIMPORTREVIEW_H
#include <qml/paymentimportcallbacks.h>
#include <qml/retainedvalue.h>
#include <qml/psbtwork.h>
#include <atomic>
namespace paymentimport {
struct ReviewServices {
    std::function<execution::SubmitResult(std::shared_ptr<execution::Task>)> observe;
    std::function<execution::SubmitResult(std::function<void()>)> dispose;
    execution::ValueCleanup hold;
    // Immutable view/opening validity. This callback never accesses a QObject.
    std::function<bool()> current;
    using Done = std::function<void(psbtwork::ImportResult)>;
    std::function<execution::SubmitResult(std::shared_ptr<const Inspection>, Done, TargetCallbacks::Failed)> prepare;
    // UI transfer only; logical outcomes are retained before delivery.
    std::function<void(CommandKey, Child, std::shared_ptr<const psbtwork::ImportResult>, std::shared_ptr<const std::atomic_bool>)> present;
    uint64_t view{0};
};
std::shared_ptr<const TargetCallbacks> WithReviewFactory(std::shared_ptr<const TargetCallbacks> payment, ReviewServices services);
} // namespace paymentimport
#endif // BITCOIN_QML_PAYMENTIMPORTREVIEW_H
