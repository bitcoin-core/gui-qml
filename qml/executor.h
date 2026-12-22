// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_EXECUTOR_H
#define BITCOIN_QML_EXECUTOR_H

#include <functional>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>

namespace execution {

class Executor
{
public:
    virtual ~Executor() = default;

    // Schedule a task for asynchronous execution. Returns false if the
    // executor is closed or cannot accept work.
    virtual bool post(std::function<void()> task) = 0;
};

namespace detail {
template <typename T>
bool IsEmptyForDrop(const T& value)
{
    if constexpr (std::is_pointer_v<T> || requires(const T& v) { static_cast<bool>(v); }) {
        return !value;
    } else if constexpr (requires(const T& v) { v.empty(); }) {
        return value.empty();
    } else if constexpr (requires(const T& v) { v.isEmpty(); }) {
        return value.isEmpty();
    } else {
        return false;
    }
}

template <typename... Ts>
bool IsEmptyForDrop(const std::tuple<Ts...>& value)
{
    return std::apply([](const auto&... elems) { return (... && IsEmptyForDrop(elems)); }, value);
}
} // namespace detail

// Best-effort fire-and-forget drop onto an off-GUI executor for large UI
// buffers (e.g. log or console history) whose destruction would hitch the UI.
// Falls back to inline destruction if the executor is already closed.
template <typename T>
void DropOffGui(Executor& executor, T value)
{
    if (detail::IsEmptyForDrop(value)) return;
    auto box = std::make_shared<T>(std::move(value));
    executor.post([box = std::move(box)]() mutable { box.reset(); });
}

} // namespace execution

#endif // BITCOIN_QML_EXECUTOR_H
