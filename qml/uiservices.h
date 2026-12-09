// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_UISERVICES_H
#define BITCOIN_QML_UISERVICES_H

#include <qml/execution.h>

#include <QList>
#include <QObject>

#include <cstddef>
#include <functional>
#include <memory>

namespace execution { class SerialQueue; }

/** Background services for UI objects that QML creates, such as the
 * block clock dial and monospace output. The application owns one instance and
 * QML binds it as ApplicationModels.uiServices.
 *
 * close() ends the users' background work at shutdown: each user closes itself
 * when closed() is emitted, or immediately if it receives a closed instance.
 * Values released on another thread are tracked here until they are gone, so
 * shutdown can wait for them with whenClosed().
 */
class UiServices : public QObject
{
    Q_OBJECT

public:
    struct Callbacks {
        // Runs a turn on the GUI thread.
        std::function<void(std::function<void()>)> post;
        // Enqueues value cleanup on another thread. False means not accepted.
        std::function<bool(std::function<void()>)> dispose;
        // Optional manual turn for retrying cleanup (tests).
        std::function<void(std::function<void()>)> retry;
        // The app queues output processing here and closes it with these services.
        std::shared_ptr<execution::SerialQueue> utility{};
    };
    /** Values waiting to be released on another thread. */
    class Cleanup
    {
    public:
        virtual ~Cleanup() = default;
        /** Ask again for cleanup of retained values. False if not accepted. */
        virtual bool retry() = 0;
        virtual size_t pending() = 0;
    };

    using CleanupValue = std::function<void(std::shared_ptr<const void>)>;

    explicit UiServices(Callbacks callbacks, QObject* parent = nullptr);

    const Callbacks& callbacks() const { return m_callbacks; }
    std::function<execution::SubmitResult(std::shared_ptr<execution::Task>)> statusPost() const;
    CleanupValue valueCleanup() const;
    bool isClosed() const { return m_closed; }
    /** End all users' background work. Emits closed() once. */
    void close();

    /** Keep a cleanup until it has no pending values and no other owner. */
    void track(std::shared_ptr<Cleanup> cleanup);
    bool retryCleanups();
    size_t pendingCleanups();
    /** Call done on receiver's thread once every tracked value is released. */
    void whenClosed(QObject* receiver, std::function<void()> done);

Q_SIGNALS:
    void closed();

private:
    struct CleanupValues;
    Callbacks m_callbacks;
    std::shared_ptr<CleanupValues> m_values;
    bool m_closed{false};
    QList<std::shared_ptr<Cleanup>> m_cleanups;
};

#endif // BITCOIN_QML_UISERVICES_H
