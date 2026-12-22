// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_TEST_MOCKS_TESTSESSION_H
#define BITCOIN_TEST_MOCKS_TESTSESSION_H

#include <qml/models/preferencesstore.h>
#include <qml/nodesession.h>
#include <qml/threadpool.h>

// Convenience RAII bundle for unit tests that need a real ThreadPool,
// NodeSession, and PreferencesStore. Declare AFTER MockNode so reverse-order
// destruction always drains and joins pool threads before MockNode dies.
struct TestNodeSession {
    execution::ThreadPool pool{execution::ThreadPool::Config{.min_threads = 2}};
    NodeSession session;
    PreferencesStore preferences;

    explicit TestNodeSession(interfaces::Node& node, interfaces::Chain* chain = nullptr)
        : session(pool, node, chain), preferences(pool)
    {
    }
};

#endif // BITCOIN_TEST_MOCKS_TESTSESSION_H
