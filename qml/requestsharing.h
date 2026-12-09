// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_REQUESTSHARING_H
#define BITCOIN_QML_REQUESTSHARING_H
#include <qml/execution.h>
#include <qml/guithread.h>
#include <qml/walletopeningstate.h>
#include <qml/changecounter.h>
#include <QImage>
#include <QObject>
#include <QString>
#include <atomic>
#include <mutex>
#include <optional>

namespace execution { class SerialQueue; }
namespace requestimageexport { struct Services; }

class SharingError {
    Q_GADGET
public:
    enum class Code { None, Missing, Changed, Used, Closed, Inactive, Rejected, Oversize, QrEncoding, Native, Unknown, Cancelled };
    Q_ENUM(Code)
};
namespace requestshare {
enum class Kind { Uri, Qr };
enum class Phase { Checking, Preparing, Authorizing, Delivering, Cancelling, Completed, Failed, OutcomeUnknown, Cancelled };
using Error = SharingError::Code;
enum class Delivery { Accepted, Failed, Unknown };
struct Source {
    walletopening::Opening opening;
    int64_t request_id{0};
    uint64_t record_revision{0}, revision{0}, payment_epoch{0}, native_revision{0};
    QString payload;
    Error error{Error::None};
    // Bounded cached authorization only; never calls Core or performs I/O.
    std::function<bool()> current;
};
struct View {
    enum class Interest { Inactive, Active, Closed };
    std::atomic<Interest> interest{Interest::Inactive};
    std::atomic<uint64_t> view_id{0};
    std::shared_ptr<std::atomic_bool> input;
    std::shared_ptr<ChangeCounter> input_counter;
    bool active(uint64_t expected, std::optional<uint64_t> input_revision = {}) const;
    bool setActive(bool active);
    void close();
};
/** One source/UI prompt handle. Native start linearizes before its
 * effect. Revocation before that point prevents delivery; afterward the actual
 * effect owns its result and cannot be reported as undone. */
class Request {
public:
    Request(Source source, std::shared_ptr<View> view, uint64_t view_id, uint64_t input_revision = 0);
    bool acceptWork();
    bool current() const;
    void revoke();
    bool accepted() const;
    const Source source;
private:
    enum class State { Open, Accepted, Revoked };
    const std::shared_ptr<View> m_view;
    const uint64_t m_tag;
    const uint64_t m_input_revision;
    mutable std::mutex m_mutex;
    State m_state{State::Open};
};
struct Result {
    Source source;
    Kind kind{Kind::Uri};
    Delivery outcome{Delivery::Failed};
    Error error{Error::None};
    bool accepted{false}, performed{false};
};
using Scope = std::function<execution::SubmitResult(std::shared_ptr<execution::Task>, execution::Queue)>;
struct Services {
    guithread::Post post;
    Scope submit;
    std::function<execution::SubmitResult(int64_t, std::function<void(Source)>)> read;
    std::function<QImage(const QString&)> render;
    // Necessary native transfer, on GUI only. Its result describes this local
    // caller effect, not durable clipboard ownership by another OS process.
    std::function<Delivery(Kind, const QString&, const QImage&)> deliver;
    std::shared_ptr<const requestimageexport::Services> files;
    std::shared_ptr<execution::SerialQueue> utility;
    std::function<std::shared_ptr<void>()> hold;
};
Scope WorkScope(const Services& services, bool retain);

template <typename Work, typename Done>
execution::SubmitResult Submit(const Scope& scope, Work work, Done done,
                               std::function<void(std::exception_ptr)> failed, execution::Queue queue_kind)
{
    if (!scope) return {{}, execution::Rejection::Closed};
    return scope(execution::MakeTask(std::move(work), std::move(done), std::move(failed)), queue_kind);
}
QString ErrorText(Error error);
QImage RenderQr(const QString& payload);
} // namespace requestshare

#endif // BITCOIN_QML_REQUESTSHARING_H
