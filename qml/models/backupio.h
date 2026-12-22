// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_BACKUPIO_H
#define BITCOIN_QML_MODELS_BACKUPIO_H

#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace backup {
enum class Error { None, InvalidPath, Inspection, UnsupportedTarget, WalletFile, Staging, CoreBackup, Changed, Install, Unknown, Transport };

struct Proposal {
    std::string path;
    bool exists{false};
    bool renamed{false};
    Error error{Error::None};
};
struct WriteResult {
    Error error{Error::None};
    std::string detail{};
};
/** Shared by the application's wallets; no wallet mutex is held during consent. */
struct FileGuard {
    std::mutex mutex;
    //! The wallet database files that no save may replace. Called on a worker.
    std::function<std::vector<std::string>()> wallet_files;
};
//! Refuses an existing destination that is one of the guard's wallet
//! files, compared by file identity so links and aliases are caught.
Proposal Screen(Proposal proposal, const FileGuard& guard);
using Producer = std::function<bool(const std::string&)>;
Proposal Inspect(const std::string& raw, const std::string& wallet_name);
Proposal InspectPng(const std::string& raw);
/** Inspect a captured file destination with a caller-owned final suffix. */
Proposal Inspect(const std::string& raw, const std::string& suggested_name, const std::string& suffix);
WriteResult Write(const Proposal& approved, bool destination_approved, const Producer& producer, FileGuard& guard,
                  std::function<bool()> submitted = {});
} // namespace backup

#endif // BITCOIN_QML_MODELS_BACKUPIO_H
