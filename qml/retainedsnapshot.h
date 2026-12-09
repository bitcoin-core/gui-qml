// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_RETAINEDSNAPSHOT_H
#define BITCOIN_QML_RETAINEDSNAPSHOT_H
#include <qml/retainedvalue.h>
#include <functional>
#include <memory>
#include <utility>
namespace execution {
// Ordinary snapshot ownership. Transfer the last value reference to the
// existing UI cleanup when a model or queued result drops it.
template <typename T, typename Factory>
std::shared_ptr<T> RetainSnapshot(const std::function<void(std::shared_ptr<const void>)>& dispose, Factory&& factory)
{
    if (!dispose) return {};
    using Dispose = std::function<void(std::shared_ptr<const void>)>;
    struct Storage {
        Storage(std::shared_ptr<T> value, Dispose dispose) : value(std::move(value)), dispose(std::move(dispose)) {}
        ~Storage() { dispose(std::move(value)); }
        std::shared_ptr<T> value;
        Dispose dispose;
    };
    auto storage = std::make_shared<Storage>(std::forward<Factory>(factory)(), dispose);
    return {storage, storage->value.get()};
}
} // namespace execution
#endif // BITCOIN_QML_RETAINEDSNAPSHOT_H
