// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/walletloading.h>

#include <utility>

namespace walletloading {
ObservedLoad::ObservedLoad(std::unique_ptr<interfaces::Wallet> wallet, std::unique_ptr<interfaces::Handler> handler,
                           std::shared_ptr<std::atomic<uint64_t>> unloaded, bool read_keys)
    : m_wallet(std::move(wallet)), m_handler(std::move(handler)),
      m_status(std::make_shared<Status>(std::move(unloaded))), m_read_keys(read_keys)
{
}

ObservedLoad::~ObservedLoad()
{
    if (m_handler) m_handler->disconnect();
}

std::optional<ObservedLoad::Info> ObservedLoad::Status::publishedInfo() const
{
    std::lock_guard lock{mutex};
    return claimed ? info : std::nullopt;
}

ObservedLoad::Info ObservedLoad::describe(const std::function<std::string(interfaces::Wallet&)>& read_name)
{
    std::lock_guard describing{m_describe_mutex};
    interfaces::Wallet* wallet;
    {
        std::lock_guard lock{m_status->mutex};
        if (m_status->info) return *m_status->info;
        wallet = m_wallet.get();
    }
    // Only Core describes a wallet, and it cannot be claimed before this
    // description is published. Do not hold the GUI callback lock across Core.
    Info info{read_name(*wallet)};
    if (m_read_keys) {
        info.external = wallet->hasExternalSigner();
        info.watch_only = !info.external && wallet->privateKeysDisabled();
    }
    {
        std::lock_guard lock{m_status->mutex};
        m_status->info = info;
    }
    return info;
}

std::unique_ptr<interfaces::Wallet> ObservedLoad::take(std::unique_ptr<interfaces::Handler>& handler)
{
    std::lock_guard lock{m_status->mutex};
    if (!m_status->info || !m_wallet) return {};
    m_status->claimed = true;
    handler = std::move(m_handler);
    return std::move(m_wallet);
}

bool LoadWatcher::capture(const std::shared_ptr<ObservedLoad>& wallet, uint64_t sequence)
{
    std::lock_guard lock{m_mutex};
    if (m_entries.size() == 64) { m_failed = true; return false; }
    m_entries.push_back({wallet, wallet->status(), sequence});
    return true;
}

LoadWatcher::Observed LoadWatcher::find(const QString& id, const std::function<QString(interfaces::Wallet&)>& read_name) const
{
    std::vector<Entry> entries;
    { std::lock_guard lock{m_mutex}; entries = m_entries; }
    Observed earliest;
    uint64_t earliest_incoming{0};
    for (const auto& entry : entries) {
        if (earliest.events.unloaded && entry.sequence >= earliest_incoming) continue;
        auto wallet = entry.wallet.lock();
        const auto info = wallet ? wallet->describe([&](interfaces::Wallet& value) { return read_name(value).toStdString(); })
                                  : entry.status->publishedInfo();
        if (info && QString::fromStdString(info->name) == id) {
            earliest_incoming = entry.sequence;
            earliest = {std::move(wallet), {m_clock, entry.status->unloaded}, *info};
        }
    }
    return earliest;
}
walletopening::NativeEvents LoadWatcher::resolve(const QString& id, const std::function<QString(interfaces::Wallet&)>& read_name) const
{
    return find(id, read_name).events;
}
void Release::whenReleased(std::function<void()> callback)
{
    {
        std::lock_guard lock{m_mutex};
        if (!m_released) { m_notifications.push_back(std::move(callback)); return; }
    }
    callback();
}
void Release::release()
{
    std::list<std::function<void()>> callbacks;
    { std::lock_guard lock{m_mutex}; if (std::exchange(m_released, true)) return; callbacks.swap(m_notifications); }
    for (auto& callback : callbacks) callback(); // Enqueue GUI only; never wait.
}
} // namespace walletloading
