// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_GUITHREAD_H
#define BITCOIN_QML_GUITHREAD_H

#include <QCoreApplication>
#include <QMetaObject>
#include <QThread>

#include <cassert>
#include <functional>
#include <utility>

namespace guithread {

using Post = std::function<void(std::function<void()>)>;

inline bool IsOnGuiThread()
{
    const auto* app = QCoreApplication::instance();
    return app && QThread::currentThread() == app->thread();
}

// Post a callback onto the Qt GUI event loop via the single application
// QCoreApplication instance. The application outlives ThreadPool (drained and
// joined before QCoreApplication destruction), so no per-task QObject bridge
// or worker-thread deleteLater is needed.
inline void PostToGui(std::function<void()> callback)
{
    auto* app = QCoreApplication::instance();
    assert(app);
    QMetaObject::invokeMethod(app, std::move(callback), Qt::QueuedConnection);
}

inline Post DefaultPost()
{
    return [](std::function<void()> callback) { PostToGui(std::move(callback)); };
}

} // namespace guithread

#endif // BITCOIN_QML_GUITHREAD_H
