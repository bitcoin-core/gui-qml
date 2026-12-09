// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_PAYMENTIMPORTCALLBACKS_H
#define BITCOIN_QML_PAYMENTIMPORTCALLBACKS_H

#include <qml/execution.h>
#include <qml/paymentimporttarget.h>
#include <qml/psbtworktypes.h>

#include <exception>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>

namespace psbtwork { struct ImportResult; }
namespace paymentimport {
struct Inspection {
    Kind kind{Kind::Unknown};
    senddraft::PaymentRequest payment;
    SourceField field{SourceField::WholeRequest};
    std::shared_ptr<const psbtwork::Snapshot> psbt;
    QString error, source_identity;
    QString payment_identity;
    // Source view lifetime only. Revocation never changes an accepted child
    // effect or its retained outcome.
    std::shared_ptr<std::atomic_bool> ui_allowed{};
};
struct ChildReply {
    Result result;
    std::optional<Target> current_target;
    std::shared_ptr<const ApplyResult> applied;
    std::shared_ptr<const psbtwork::ImportResult> review;
    std::shared_ptr<std::atomic_bool> ui_allowed{};
};

struct TargetCallbacks {
    walletopening::Opening opening;
    uint64_t draft{0}, recipient{0};
    using Failed = std::function<void(std::exception_ptr)>;
    using Observed = std::function<void(Target)>;
    using Completed = std::function<void(ChildReply)>;
    std::function<execution::SubmitResult(std::shared_ptr<const Inspection>, Observed, Failed)> observe;
    std::function<execution::SubmitResult(CommandKey, Child, std::shared_ptr<const Inspection>, Completed, Failed)> dispatch;
    std::function<execution::SubmitResult(CommandKey, Child, Completed, Failed)> query;
    std::function<execution::SubmitResult(CommandKey, Child)> acknowledge;
    // Revoke unused UI only; an accepted local edit is not rolled back.
    std::function<void(CommandKey, Child)> dispose;
};
} // namespace paymentimport
#endif // BITCOIN_QML_PAYMENTIMPORTCALLBACKS_H
