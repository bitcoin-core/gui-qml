// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/strand.h>
#include <qml/threadpool.h>
#include <test/mocks/manualexecutor.h>
#include <test/qt_test_registry.h>

#include <QtTest/QtTest>

#include <atomic>
#include <chrono>
#include <future>
#include <vector>

class StrandTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void executesFifoAndTracksOnCurrentThread()
    {
        ManualExecutor exec;
        execution::Strand strand{exec};
        std::vector<int> order;

        QVERIFY(!strand.onCurrentThread());
        for (int i{1}; i <= 4; ++i) {
            QVERIFY(strand.post([&, i] {
                QVERIFY(strand.onCurrentThread());
                order.push_back(i);
            }));
        }

        // Fair yielding: one task executes per step on the underlying executor.
        QCOMPARE(exec.pending(), size_t{1});
        QVERIFY(exec.step());
        QCOMPARE(order, (std::vector<int>{1}));
        QCOMPARE(exec.pending(), size_t{1});

        exec.drain();
        QCOMPARE(order, (std::vector<int>{1, 2, 3, 4}));
        QVERIFY(!strand.onCurrentThread());
    }

    void closeAndWhenDrainedWaitsForAcceptedWork()
    {
        ManualExecutor exec;
        execution::Strand strand{exec};
        bool ran{false};
        bool drained{false};

        QVERIFY(strand.post([&] { ran = true; }));
        strand.close();
        QVERIFY(strand.closed());
        QVERIFY(!strand.post([] {}));

        strand.whenDrained([&] { drained = true; });
        QVERIFY(!drained);

        exec.drain();
        QVERIFY(ran);
        QVERIFY(drained);

        // Calling whenDrained after already drained still delivers.
        bool second_drained{false};
        strand.whenDrained([&] { second_drained = true; });
        exec.drain();
        QVERIFY(second_drained);
    }

    void serializesConcurrentPostersOnThreadPool()
    {
        execution::ThreadPool pool{execution::ThreadPool::Config{.min_threads = 4}};
        execution::Strand strand{pool};
        std::atomic<int> concurrent{0};
        std::atomic<int> max_concurrent{0};
        int counter{0};

        for (int i{0}; i < 100; ++i) {
            QVERIFY(strand.post([&] {
                const int active = ++concurrent;
                int prev = max_concurrent.load();
                while (active > prev && !max_concurrent.compare_exchange_weak(prev, active)) {}
                ++counter;
                --concurrent;
            }));
        }

        std::promise<void> done;
        strand.close();
        strand.whenDrained([&] { done.set_value(); });
        QCOMPARE(done.get_future().wait_for(std::chrono::seconds{2}), std::future_status::ready);
        QCOMPARE(max_concurrent.load(), 1);
        QCOMPARE(counter, 100);
    }
};

BITCOINQML_REGISTER_QT_TEST(StrandTests)

#include "test_strand.moc"
