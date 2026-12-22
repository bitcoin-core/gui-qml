// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_ASYNCTASK_H
#define BITCOIN_QML_ASYNCTASK_H

#include <qml/executor.h>
#include <qml/guithread.h>

#include <atomic>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>

namespace execution {

enum class SingleFlightPolicy {
    // One-shot user action (send, encrypt, backup, load): reject while busy;
    // once accepted, work() always runs to completion even after cancel/stop.
    RejectIfBusy,
    // Latest-wins query/preview (filters, fee/send preview): cancel and discard
    // any in-flight run, keeping only the latest queued input to run next.
    CancelPrevious,
    // Backend notification refresh: let the in-flight run publish so the UI
    // stays live, and coalesce bursts to at most one follow-up run.
    Coalesce,
};

// GUI-thread-only single-flight async task controller.
// All coordination state lives strictly on the GUI thread (zero mutexes, zero
// per-task QObjects). Inputs and outputs cross threads by value.
class AsyncTask final
{
public:
    AsyncTask(Executor& executor,
              SingleFlightPolicy policy,
              std::function<void()> on_busy_changed = {},
              guithread::Post post_gui = {})
        : m_executor(executor),
          m_policy(policy),
          m_on_busy_changed(std::move(on_busy_changed)),
          m_post_gui(post_gui ? std::move(post_gui) : guithread::DefaultPost())
    {
    }

    ~AsyncTask()
    {
        m_on_busy_changed = {};
        stop();
    }

    AsyncTask(const AsyncTask&) = delete;
    AsyncTask& operator=(const AsyncTask&) = delete;

    bool busy() const noexcept { return !m_stopped && ((m_running && !m_discarded) || bool(m_next)); }
    bool stopped() const noexcept { return m_stopped; }
    SingleFlightPolicy policy() const noexcept { return m_policy; }

    template <typename Work, typename Done, typename Failed = std::function<void(std::exception_ptr)>>
    bool run(Work work, Done on_done, Failed on_failed = {})
    {
        if (m_stopped) return false;
        if (m_policy == SingleFlightPolicy::RejectIfBusy && m_running) return false;

        auto item = makeRun(std::move(work), std::move(on_done), std::move(on_failed));
        if (m_running) {
            const bool was_busy = busy();
            if (m_policy == SingleFlightPolicy::CancelPrevious) {
                m_discarded = true;
                if (auto active = m_active.lock()) {
                    active->cancel.store(true, std::memory_order_release);
                    active->discard_result.store(true, std::memory_order_release);
                }
            }
            m_next = std::move(item);
            if (was_busy != busy()) notifyBusy();
            return true;
        }
        return launch(std::move(item), /*report_rejection=*/false, /*notify_busy=*/true);
    }

    // Cancel/discard in-flight query and drop any queued follow-up. The task
    // remains usable for future run() calls.
    void cancel()
    {
        if (m_stopped) return;
        const bool was_busy = busy();
        if (m_running) {
            m_discarded = true;
            if (auto active = m_active.lock()) {
                active->discard_result.store(true, std::memory_order_release);
                if (m_policy != SingleFlightPolicy::RejectIfBusy) {
                    active->cancel.store(true, std::memory_order_release);
                }
            }
        }
        m_next.reset();
        if (was_busy != busy()) notifyBusy();
    }

    // Permanently stop accepting work or delivering callbacks (used on teardown).
    void stop()
    {
        if (m_stopped) return;
        const bool was_busy = busy();
        m_stopped = true;
        m_discarded = true;
        if (auto active = m_active.lock()) {
            active->discard_result.store(true, std::memory_order_release);
            if (m_policy != SingleFlightPolicy::RejectIfBusy) {
                active->cancel.store(true, std::memory_order_release);
            }
        }
        m_active.reset();
        m_next.reset();
        if (was_busy != busy()) notifyBusy();
    }

private:
    struct Run {
        bool committed{false};
        bool skipped{false};
        std::atomic_bool cancel{false};
        std::atomic_bool discard_result{false};
        std::exception_ptr error;
        virtual ~Run() = default;
        virtual void execute() = 0;
        virtual void deliver() = 0;
        virtual void fail(std::exception_ptr) = 0;
    };

    template <typename Work, typename Done, typename Failed>
    std::shared_ptr<Run> makeRun(Work work, Done on_done, Failed on_failed) const
    {
        constexpr bool takes_cancel = std::is_invocable_v<Work&, const std::atomic_bool&>;
        using Result = typename std::conditional_t<
            takes_cancel,
            std::invoke_result<Work&, const std::atomic_bool&>,
            std::invoke_result<Work&>>::type;
        using Stored = std::conditional_t<std::is_void_v<Result>, std::monostate, Result>;

        struct Concrete final : Run {
            std::optional<std::decay_t<Work>> work;
            std::decay_t<Done> done;
            std::decay_t<Failed> failed;
            std::optional<Stored> value;

            Concrete(Work w, Done d, Failed f, bool is_committed)
                : work(std::move(w)), done(std::move(d)), failed(std::move(f))
            {
                committed = is_committed;
            }

            void execute() override
            {
                if (!committed && cancel.load(std::memory_order_acquire)) {
                    skipped = true;
                    work.reset();
                    return;
                }
                try {
                    if constexpr (std::is_void_v<Result>) {
                        if constexpr (takes_cancel) (*work)(cancel);
                        else (*work)();
                        value.emplace();
                    } else if constexpr (takes_cancel) {
                        value.emplace((*work)(cancel));
                    } else {
                        value.emplace((*work)());
                    }
                } catch (...) {
                    error = std::current_exception();
                }
                work.reset();
                // Destroy discarded results on the worker thread so heavy or
                // Core-owning values (e.g. unique_ptr<interfaces::Wallet>) are
                // never torn down on the GUI thread during cancel/shutdown.
                if (discard_result.load(std::memory_order_acquire)) {
                    value.reset();
                    error = nullptr;
                }
            }

            void deliver() override
            {
                if (error) {
                    fail(error);
                } else if constexpr (std::is_void_v<Result>) {
                    if constexpr (requires(const Done& f) { static_cast<bool>(f); }) {
                        if (done) done();
                    } else {
                        done();
                    }
                } else if (value) {
                    if constexpr (requires(const Done& f) { static_cast<bool>(f); }) {
                        if (done) done(std::move(*value));
                    } else {
                        done(std::move(*value));
                    }
                }
            }

            void fail(std::exception_ptr err) override
            {
                if constexpr (requires(const Failed& f) { static_cast<bool>(f); }) {
                    if (failed) failed(std::move(err));
                } else {
                    failed(std::move(err));
                }
            }
        };

        return std::make_shared<Concrete>(
            std::move(work), std::move(on_done), std::move(on_failed),
            m_policy == SingleFlightPolicy::RejectIfBusy);
    }

    void notifyBusy()
    {
        if (m_on_busy_changed) m_on_busy_changed();
    }

    bool launch(std::shared_ptr<Run> item, bool report_rejection, bool notify_busy)
    {
        const bool was_busy = busy();
        m_running = true;
        m_active = item;
        m_discarded = false;

        const std::weak_ptr<int> alive = m_alive;
        auto post_gui = m_post_gui;
        const bool accepted = m_executor.post([this, alive, item, post_gui = std::move(post_gui)]() mutable {
            item->execute();
            post_gui([this, alive, item = std::move(item)]() mutable {
                if (alive.expired()) return;
                onFinished(std::move(item));
            });
        });

        if (!accepted) {
            m_running = false;
            m_active.reset();
            m_discarded = false;
            if (report_rejection && !m_stopped) {
                item->fail(std::make_exception_ptr(std::runtime_error("Executor closed")));
            }
        }
        if (notify_busy && !alive.expired() && was_busy != busy()) notifyBusy();
        return accepted;
    }

    void onFinished(std::shared_ptr<Run> item)
    {
        if (m_stopped || !m_running || m_active.lock() != item) return;
        const std::weak_ptr<int> alive = m_alive;
        const bool was_busy = busy();
        const bool should_deliver = !item->skipped && !m_discarded;

        m_running = false;
        m_active.reset();
        m_discarded = false;

        if (should_deliver) {
            item->deliver();
            if (alive.expired()) return;
        }
        item.reset();

        if (!m_stopped && !m_running && m_next) {
            auto next = std::move(m_next);
            launch(std::move(next), /*report_rejection=*/true, /*notify_busy=*/false);
            if (alive.expired()) return;
        }
        if (was_busy != busy()) notifyBusy();
    }

    Executor& m_executor;
    const SingleFlightPolicy m_policy;
    std::function<void()> m_on_busy_changed;
    guithread::Post m_post_gui;
    std::shared_ptr<int> m_alive{std::make_shared<int>(0)};
    std::weak_ptr<Run> m_active;
    std::shared_ptr<Run> m_next;
    bool m_running{false};
    bool m_discarded{false};
    bool m_stopped{false};
};

} // namespace execution

#endif // BITCOIN_QML_ASYNCTASK_H
