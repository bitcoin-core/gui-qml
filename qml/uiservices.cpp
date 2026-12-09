// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/uiservices.h>
#include <qml/executor.h>

#include <QPointer>
#include <QTimer>

#include <atomic>
#include <mutex>
#include <utility>

struct UiServices::CleanupValues final : Cleanup, std::enable_shared_from_this<CleanupValues> {
    explicit CleanupValues(std::function<bool(std::function<void()>)> post) : post(std::move(post)) {}

    void dispose(std::shared_ptr<const void> value)
    {
        if (!value) return;
        {
            std::lock_guard lock{mutex};
            values.append(std::move(value));
        }
        retry();
    }

    size_t pending() override
    {
        std::lock_guard lock{mutex};
        return values.size() + size_t(scheduled);
    }

    bool retry() override
    {
        {
            std::lock_guard lock{mutex};
            if (scheduled || values.empty()) return true;
            scheduled = true;
        }
        const auto self = shared_from_this();
        try {
            if (post([self] {
                QList<std::shared_ptr<const void>> batch;
                {
                    std::lock_guard lock{self->mutex};
                    batch.swap(self->values);
                }
                batch.clear();
                {
                    std::lock_guard lock{self->mutex};
                    self->scheduled = false;
                }
                self->retry(); // Releasing a frame may release its source.
            })) return true;
        } catch (...) {}
        std::lock_guard lock{mutex};
        scheduled = false;
        return false;
    }

    const std::function<bool(std::function<void()>)> post;
    std::mutex mutex;
    QList<std::shared_ptr<const void>> values;
    bool scheduled{false};
};

UiServices::UiServices(Callbacks callbacks, QObject* parent)
    : QObject(parent), m_callbacks(std::move(callbacks))
{
    if (m_callbacks.utility && m_callbacks.dispose) {
        m_values = std::make_shared<CleanupValues>(m_callbacks.dispose);
        track(m_values);
    }
}

std::function<execution::SubmitResult(std::shared_ptr<execution::Task>)> UiServices::statusPost() const
{
    if (!m_callbacks.utility) return {};
    return [utility = m_callbacks.utility](std::shared_ptr<execution::Task> packet) {
        const bool accepted = utility->post([packet = std::move(packet)] {
            packet->execute();
            packet->deliver();
        });
        return execution::SubmitResult{{}, accepted ? execution::Rejection::None : execution::Rejection::Transport};
    };
}

UiServices::CleanupValue UiServices::valueCleanup() const
{
    if (!m_values) return {};
    return [weak = std::weak_ptr<CleanupValues>{m_values}](std::shared_ptr<const void> value) {
        if (auto values = weak.lock()) values->dispose(std::move(value));
    };
}

void UiServices::close()
{
    if (std::exchange(m_closed, true)) return;
    if (m_callbacks.utility) m_callbacks.utility->close();
    Q_EMIT closed();
}

void UiServices::track(std::shared_ptr<Cleanup> cleanup)
{
    if (cleanup && !m_cleanups.contains(cleanup)) m_cleanups.append(std::move(cleanup));
}

bool UiServices::retryCleanups()
{
    bool started{true};
    for (int i = m_cleanups.size() - 1; i >= 0; --i) {
        const auto cleanup = m_cleanups[i];
        if (!cleanup->retry()) started = false;
        // The list and this loop hold the only references: its owner is gone.
        if (cleanup->pending() == 0 && cleanup.use_count() == 2) m_cleanups.removeAt(i);
    }
    return started;
}

size_t UiServices::pendingCleanups()
{
    size_t pending{0};
    for (const auto& cleanup : std::as_const(m_cleanups)) pending += cleanup->pending();
    return pending;
}

void UiServices::whenClosed(QObject* receiver, std::function<void()> done)
{
    const QPointer<QObject> guard{receiver};
    const QPointer<UiServices> self{this};
    const bool wait_for_work = m_closed && m_callbacks.utility;
    const auto work_drained = std::make_shared<std::atomic_bool>(!wait_for_work);
    if (wait_for_work) m_callbacks.utility->whenDrained([work_drained] { work_drained->store(true); });
    // The callback is owned independently of any view. Retry turns do no Core
    // work and never wait synchronously on the GUI event transport.
    auto turn = std::make_shared<std::function<void()>>();
    const std::weak_ptr<std::function<void()>> weak{turn};
    *turn = [guard, self, done = std::move(done), weak, work_drained] {
        if (!guard) return;
        if (!self || (self->retryCleanups() && self->pendingCleanups() == 0 && work_drained->load())) { done(); return; }
        if (const auto next = weak.lock()) {
            const auto retry = [guard, next] { if (guard) (*next)(); };
            if (self->m_callbacks.retry) self->m_callbacks.retry(retry);
            else QTimer::singleShot(1, guard, retry);
        }
    };
    QTimer::singleShot(0, receiver, [turn] { (*turn)(); });
}
