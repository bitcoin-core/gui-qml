// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/asynctask.h>
#include <qml/strand.h>
#include <qml/threadpool.h>
#include <test/mocks/manualexecutor.h>
#include <test/qt_test_registry.h>

#include <QtTest/QtTest>

#include <atomic>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
guithread::Post QueueTo(ManualExecutor& gui)
{
    return [&gui](std::function<void()> fn) { gui.post(std::move(fn)); };
}
} // namespace

class AsyncTaskTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void rejectIfBusyIgnoresOverlapAndFinishesCommittedWork()
    {
        ManualExecutor worker;
        ManualExecutor gui;
        int busy_changes{0};
        execution::AsyncTask task{
            worker,
            execution::SingleFlightPolicy::RejectIfBusy,
            [&] { ++busy_changes; },
            QueueTo(gui),
        };

        int ran{0};
        int delivered{0};
        QVERIFY(task.run([&] { ++ran; return 42; }, [&](int v) { delivered = v; }));
        QVERIFY(task.busy());
        QCOMPARE(busy_changes, 1);

        // Second submission is rejected while busy.
        QVERIFY(!task.run([&] { ++ran; return 99; }, [&](int v) { delivered = v; }));

        // Even if cancelled before worker executes, committed work still finishes on Core,
        // while callback delivery is suppressed.
        task.cancel();
        QVERIFY(!task.busy());
        QCOMPARE(busy_changes, 2);

        worker.drain();
        gui.drain();
        QCOMPARE(ran, 1);
        QCOMPARE(delivered, 0);
    }

    void cancelPreviousDiscardsStaleResultAndRunsLatest()
    {
        ManualExecutor worker;
        ManualExecutor gui;
        int busy_changes{0};
        execution::AsyncTask task{
            worker,
            execution::SingleFlightPolicy::CancelPrevious,
            [&] { ++busy_changes; },
            QueueTo(gui),
        };

        bool first_ran{false};
        std::vector<int> results;

        QVERIFY(task.run(
            [&](const std::atomic_bool&) {
                first_ran = true;
                return 1;
            },
            [&](int v) { results.push_back(v); }));
        QVERIFY(task.run([&] { return 2; }, [&](int v) { results.push_back(v); }));
        QVERIFY(task.run([&] { return 3; }, [&](int v) { results.push_back(v); }));

        // Pump first run (skipped because already cancelled) + GUI finish (launches latest = 3).
        worker.drain();
        gui.drain();
        worker.drain();
        gui.drain();

        QVERIFY(!first_ran);
        QCOMPARE(results, (std::vector<int>{3}));
        QVERIFY(!task.busy());
        QCOMPARE(busy_changes, 2); // false->true once, true->false once
    }

    void coalescePublishesInFlightAndRunsOneFollowUp()
    {
        ManualExecutor worker;
        ManualExecutor gui;
        int busy_changes{0};
        execution::AsyncTask task{
            worker,
            execution::SingleFlightPolicy::Coalesce,
            [&] { ++busy_changes; },
            QueueTo(gui),
        };

        std::vector<int> results;
        QVERIFY(task.run([] { return 1; }, [&](int v) { results.push_back(v); }));
        QVERIFY(task.run([] { return 2; }, [&](int v) { results.push_back(v); }));
        QVERIFY(task.run([] { return 3; }, [&](int v) { results.push_back(v); }));

        // First run publishes immediately (no starvation), then only latest follow-up (3) runs.
        worker.drain();
        gui.drain();
        QCOMPARE(results, (std::vector<int>{1}));
        QVERIFY(task.busy());

        worker.drain();
        gui.drain();
        QCOMPARE(results, (std::vector<int>{1, 3}));
        QVERIFY(!task.busy());
        QCOMPARE(busy_changes, 2);
    }

    void propagatesExceptionsAndSurvivesDestruction()
    {
        ManualExecutor worker;
        ManualExecutor gui;
        QString error_message;

        {
            execution::AsyncTask task{worker, execution::SingleFlightPolicy::RejectIfBusy, {}, QueueTo(gui)};
            QVERIFY(task.run(
                []() -> int { throw std::runtime_error("boom"); },
                [](int) { QFAIL("should not succeed"); },
                [&](std::exception_ptr err) {
                    try {
                        std::rethrow_exception(err);
                    } catch (const std::exception& e) {
                        error_message = QString::fromUtf8(e.what());
                    }
                }));
            worker.drain();
            gui.drain();
            QCOMPARE(error_message, QStringLiteral("boom"));
        }

        // Destroyed task never delivers queued GUI callback.
        bool called{false};
        {
            execution::AsyncTask task{worker, execution::SingleFlightPolicy::Coalesce, {}, QueueTo(gui)};
            QVERIFY(task.run([] { return 7; }, [&](int) { called = true; }));
            worker.drain();
        }
        gui.drain();
        QVERIFY(!called);
    }

    void realThreadPoolPostsToGuiEventLoop()
    {
        execution::ThreadPool pool{execution::ThreadPool::Config{.min_threads = 1}};
        execution::Strand strand{pool};
        execution::AsyncTask task{strand, execution::SingleFlightPolicy::RejectIfBusy};

        int delivered{0};
        bool worker_off_gui{false};
        bool on_gui{false};
        QVERIFY(task.run(
            [&] {
                worker_off_gui = !guithread::IsOnGuiThread();
                return 123;
            },
            [&](int value) {
                on_gui = guithread::IsOnGuiThread();
                delivered = value;
            }));

        QTRY_COMPARE_WITH_TIMEOUT(delivered, 123, 2000);
        QVERIFY(worker_off_gui);
        QVERIFY(on_gui);
        QVERIFY(!task.busy());
    }
};

BITCOINQML_REGISTER_QT_TEST(AsyncTaskTests)

#include "test_asynctask.moc"
