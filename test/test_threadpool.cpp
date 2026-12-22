// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/threadpool.h>
#include <test/qt_test_registry.h>

#include <QtTest/QtTest>

#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <vector>

class ThreadPoolTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void growsUnderBlockingLoadAndWindsDown()
    {
        execution::ThreadPool pool{execution::ThreadPool::Config{
            .min_threads = 1,
            .idle_timeout = std::chrono::milliseconds{20},
        }};
        QCOMPARE(pool.liveThreads(), size_t{1});

        std::promise<void> entered_first;
        std::promise<void> release_first;
        auto release_future = release_first.get_future().share();
        std::promise<void> second_done;

        QVERIFY(pool.post([&] {
            entered_first.set_value();
            release_future.wait();
        }));
        QCOMPARE(entered_first.get_future().wait_for(std::chrono::seconds{2}), std::future_status::ready);

        // Even while the warm thread is blocked, another task runs immediately on an elastic worker.
        QVERIFY(pool.post([&] { second_done.set_value(); }));
        QCOMPARE(second_done.get_future().wait_for(std::chrono::seconds{2}), std::future_status::ready);
        QVERIFY(pool.liveThreads() >= 2);

        release_first.set_value();
        QTRY_VERIFY_WITH_TIMEOUT(pool.liveThreads() == 1, 2000);

        // Next post reaps expired threads lazily on a worker and still completes cleanly.
        std::promise<void> third_done;
        QVERIFY(pool.post([&] { third_done.set_value(); }));
        QCOMPARE(third_done.get_future().wait_for(std::chrono::seconds{2}), std::future_status::ready);
    }

    void stopAndJoinFinishesAcceptedTasksAndRejectsNewWork()
    {
        execution::ThreadPool pool{execution::ThreadPool::Config{.min_threads = 2}};
        std::atomic<int> completed{0};
        for (int i{0}; i < 16; ++i) {
            QVERIFY(pool.post([&] { ++completed; }));
        }
        pool.stopAndJoin();
        QCOMPARE(completed.load(), 16);
        QVERIFY(!pool.post([] {}));
    }

    void dropOffGuiDestroysBufferOnWorkerThread()
    {
        execution::ThreadPool pool{execution::ThreadPool::Config{.min_threads = 1}};
        const auto gui_id = std::this_thread::get_id();
        std::promise<std::thread::id> destroyed_on;

        struct Probe {
            std::promise<std::thread::id>* target{nullptr};
            explicit Probe(std::promise<std::thread::id>* t) : target(t) {}
            ~Probe()
            {
                if (target) target->set_value(std::this_thread::get_id());
            }
        };

        std::vector<std::shared_ptr<Probe>> big;
        big.push_back(std::make_shared<Probe>(&destroyed_on));
        execution::DropOffGui(pool, std::move(big));

        auto future = destroyed_on.get_future();
        QCOMPARE(future.wait_for(std::chrono::seconds{2}), std::future_status::ready);
        QVERIFY(future.get() != gui_id);
    }
};

BITCOINQML_REGISTER_QT_TEST(ThreadPoolTests)

#include "test_threadpool.moc"
