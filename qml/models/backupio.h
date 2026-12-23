// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_BACKUPIO_H
#define BITCOIN_QML_MODELS_BACKUPIO_H

#include <QString>

#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace backup {

enum class Error {
    None,
    InvalidPath,
    Inspection,
    UnsupportedTarget,
    WalletFile,
    Staging,
    CoreBackup,
    Changed,
    Install,
};

struct Proposal {
    QString path;
    bool exists{false};
    bool renamed{false};
    Error error{Error::None};
};

/** Shared by the application's wallets; never held during user consent. */
struct FileGuard {
    std::mutex mutex;
    //! Wallet database files that no backup may replace. Called on a worker.
    std::function<std::vector<QString>()> wallet_files;
};

using Producer = std::function<bool(const std::string&)>;

Proposal Inspect(const QString& raw, const QString& wallet_name);
//! Refuses an existing destination matching any of the guard's wallet files
//! (or their SQLite journals) by file identity so links and aliases are caught.
Proposal Screen(Proposal proposal, FileGuard& guard);
Error Write(const Proposal& approved, bool overwrite_approved, const Producer& producer, FileGuard& guard);

} // namespace backup

#endif // BITCOIN_QML_MODELS_BACKUPIO_H
