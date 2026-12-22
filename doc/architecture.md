# GUI-QML Concurrency Architecture

All Bitcoin Core interface calls (`interfaces::Node`, `interfaces::Chain`, `interfaces::Wallet`, `interfaces::WalletLoader`) and persistent `QSettings` / file I/O run off the Qt GUI thread.

## Execution Primitives

- **`execution::Executor`** (`qml/executor.h`): Minimal abstract posting interface (`bool post(std::function<void()> task)`). Decouples models and tests (`ManualExecutor`) from concrete threading.
- **`execution::ThreadPool`** (`qml/threadpool.{h,cpp}`): Single application-owned elastic thread pool constructed in `qml/bitcoin.cpp` after `interfaces::Init`/`Node`/`Chain` so reverse-order RAII destruction always drains and joins worker threads while Core objects remain alive. Grows on demand when workers are blocked (e.g., external signer, rescan, disk I/O), reaps idle threads on worker threads or during `stopAndJoin()` (never `join()` on the GUI thread), and configures an 8 MiB stack on macOS.
- **`execution::Strand`** (`qml/strand.{h,cpp}`): FIFO serialized `Executor` adapter layered over `ThreadPool`. Provides non-blocking `post()`, `close()`, `whenDrained()`, and `onCurrentThread()` for single-writer invariants.
- **`execution::AsyncTask`** (`qml/asynctask.h`): GUI-thread-only single-flight async task controller with three explicit policies:
  - `SingleFlightPolicy::RejectIfBusy`: One-shot user mutations (wallet load/create/migrate, encrypt, backup, bump, sign, external signer approval).
  - `SingleFlightPolicy::CancelPrevious`: Latest-wins queries and previews (fee estimation, PSBT refresh, external signer probe).
  - `SingleFlightPolicy::Coalesce`: Backend notification refreshes (node status, peers, bans, balance, addresses, coins, wallet list).
  Discarded results from `cancel()` or `stop()` are destroyed on the worker thread so heavy or Core-owning values never tear down on the GUI thread.
- **`guithread::PostToGui`** (`qml/guithread.h`): Single shared `QCoreApplication::instance()` bridge (no per-task `QObject` allocations) plus `DropOffGui(Executor&, T)` for off-GUI destruction.
- **`listdiff::SyncRows`** (`qml/models/listdiff.h`): Incremental `QAbstractListModel` diffing (`beginInsertRows`/`beginRemoveRows`/`layoutChanged` + `changePersistentIndexList`/`dataChanged`) replacing full `beginResetModel()` resets.

## Sole-Owner Gateways

QML models do not own raw `interfaces::Node&`, `interfaces::Chain&`, `interfaces::Wallet*`, `interfaces::WalletLoader*`, or direct `QSettings` handles:

- **`NodeSession`** (`qml/nodesession.{h,cpp}`): Sole owner of `interfaces::Node&` access for QML models. Owns the serialized `nodeStrand` for node queries/mutations and direct `postUrgent()` on the elastic pool for shutdown/stop. Disconnects registered Core notification handlers off-GUI during `close()`.
- **`WalletSession`** (`qml/walletsession.{h,cpp}`): Sole owner of one open `std::unique_ptr<interfaces::Wallet>`. Serializes all Core wallet access FIFO on `coreStrand` and caches immutable startup capabilities off-GUI at creation time. During `close(remove_wallet, on_closed)`, disconnects registered handlers, optionally calls `wallet->remove()`, and destroys `interfaces::Wallet` on `coreStrand` before notifying the GUI thread.
- **`PreferencesStore`** (`qml/models/preferencesstore.{h,cpp}`): Dedicated FIFO `Strand` serializing all `QSettings` reads and writes off the GUI thread.

Static ownership rules (including prohibiting raw Core interface member fields outside gateways and prohibiting transitional bridges) are enforced by `ci/lint/check_core_interface_access.py`.
