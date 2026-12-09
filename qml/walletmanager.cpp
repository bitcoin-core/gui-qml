// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/walletmanager.h>
#include <qml/asyncjoin.h>
#include <qml/executor.h>
#include <QCoreApplication>
#include <QMutexLocker>
#include <QScopeGuard>
#include <algorithm>
#include <array>
#include <utility>

struct OpenWalletListModel::State {
    struct Node {
        uint64_t key{0};
        WalletModel* wallet{nullptr};
        Node* left{nullptr};
        Node* right{nullptr};
        int height{1};
        int size{1};
    };
    WalletNameList manager;
    std::deque<Node> arena;
    std::deque<Node*> free;
    std::map<WalletModel*, uint64_t> keys;
    Node* root{nullptr};
    uint64_t next{0};
    bool transaction{false};
    bool closed{false};
    bool rechecking{false};
    bool scheduled{false};
    WalletModel* inserting{nullptr};
    std::set<WalletModel*> removals;
    std::map<WalletModel*, QPointer<WalletModel>> observers;
    static int Size(const Node* node) { return node ? node->size : 0; }
    static int Height(const Node* node) { return node ? node->height : 0; }
    static void UpdateMetadata(Node* node)
    {
        node->size = 1 + Size(node->left) + Size(node->right);
        node->height = 1 + std::max(Height(node->left), Height(node->right));
    }
    static Node* RotateLeft(Node* node)
    {
        auto* replacement = node->right;
        node->right = replacement->left;
        replacement->left = node;
        UpdateMetadata(node);
        UpdateMetadata(replacement);
        return replacement;
    }
    static Node* RotateRight(Node* node)
    {
        auto* replacement = node->left;
        node->left = replacement->right;
        replacement->right = node;
        UpdateMetadata(node);
        UpdateMetadata(replacement);
        return replacement;
    }
    static Node* Rebalance(Node* node)
    {
        UpdateMetadata(node);
        if (Height(node->left) > Height(node->right) + 1) {
            if (Height(node->left->right) > Height(node->left->left)) {
                node->left = RotateLeft(node->left);
            }
            return RotateRight(node);
        }
        if (Height(node->right) > Height(node->left) + 1) {
            if (Height(node->right->left) > Height(node->right->right)) {
                node->right = RotateRight(node->right);
            }
            return RotateLeft(node);
        }
        return node;
    }
    static Node* Insert(Node* root, Node* node) {
        // An AVL tree with an int row count has height below 64.
        std::array<Node**, 64> path{};
        size_t depth{0};
        auto** link = &root;
        while (*link) {
            Q_ASSERT(depth < path.size());
            path[depth++] = link;
            link = node->key < (*link)->key ? &(*link)->left : &(*link)->right;
        }
        *link = node;
        while (depth) {
            auto** ancestor = path[--depth];
            *ancestor = Rebalance(*ancestor);
        }
        return root;
    }
    static Node* Remove(Node* root, uint64_t key, Node*& removed) {
        std::array<Node**, 64> path{};
        size_t depth{0};
        auto** link = &root;
        while (key != (*link)->key) {
            Q_ASSERT(depth < path.size());
            path[depth++] = link;
            link = key < (*link)->key ? &(*link)->left : &(*link)->right;
        }
        if ((*link)->left && (*link)->right) {
            auto* target = *link;
            Q_ASSERT(depth < path.size());
            path[depth++] = link;
            link = &target->right;
            while ((*link)->left) {
                Q_ASSERT(depth < path.size());
                path[depth++] = link;
                link = &(*link)->left;
            }
            std::swap(target->key, (*link)->key);
            std::swap(target->wallet, (*link)->wallet);
        }
        removed = *link;
        *link = removed->left ? removed->left : removed->right;
        while (depth) {
            auto** ancestor = path[--depth];
            *ancestor = Rebalance(*ancestor);
        }
        return root;
    }
    static const Node* At(const Node* root, int row) {
        while (root) {
            const int left_size = Size(root->left);
            if (row == left_size) return root;
            if (row < left_size) {
                root = root->left;
            } else {
                row -= left_size + 1;
                root = root->right;
            }
        }
        return nullptr;
    }
    int Rank(uint64_t key) const {
        int row{0};
        const auto* node = root;
        while (node) {
            if (key == node->key) return row + Size(node->left);
            if (key < node->key) {
                node = node->left;
            } else {
                row += Size(node->left) + 1;
                node = node->right;
            }
        }
        return -1;
    }
};
OpenWalletListModel::OpenWalletListModel(const WalletManager& manager, QObject* parent, guithread::Post post)
    : QAbstractListModel(parent), m_post(guithread::ReliablePost(post ? std::move(post) : guithread::QueuedPost()))
{
    m_state = manager.retain<State>([] { return std::make_unique<State>(); });
}
std::shared_ptr<WalletNameList> OpenWalletListModel::walletNames() const
{
    return m_state ? std::shared_ptr<WalletNameList>{m_state, &m_state->manager} : std::shared_ptr<WalletNameList>{};
}
OpenWalletListModel::~OpenWalletListModel() { close(); }
void OpenWalletListModel::close()
{
    if (!m_state) return;
    m_state->closed = true;
    if (!m_state->transaction) m_state.reset();
}
int OpenWalletListModel::rowCount(const QModelIndex& parent) const { return parent.isValid() || !m_state ? 0 : State::Size(m_state->root); }
QModelIndex OpenWalletListModel::index(int row, int column, const QModelIndex& parent) const
{
    if (parent.isValid() || column != 0 || row < 0 || row >= rowCount()) return {};
    return createIndex(row, column, State::At(m_state->root, row)->wallet);
}
QVariant OpenWalletListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.model() != this || index.row() < 0 || index.row() >= rowCount() || role != Qt::UserRole + 1) return {};
    const auto found = m_state->observers.find(static_cast<WalletModel*>(index.internalPointer()));
    return found == m_state->observers.end() ? QVariant{} : QVariant::fromValue(found->second.data());
}
QHash<int, QByteArray> OpenWalletListModel::roleNames() const { return {{Qt::UserRole + 1, "wallet"}}; }
int OpenWalletListModel::rowForWallet(WalletModel* wallet) const
{
    if (!m_state) return -1;
    const auto key = m_state->keys.find(wallet); return key == m_state->keys.end() ? -1 : m_state->Rank(key->second);
}
bool OpenWalletListModel::addWallet(WalletModel* wallet)
{
    if (!m_state || m_state->closed || m_state->transaction || !wallet || !wallet->available()) return false;
    if (m_state->keys.contains(wallet)) return true;
    const int row = rowCount();
    if (row == std::numeric_limits<int>::max() || m_state->next == std::numeric_limits<uint64_t>::max()) return false;
    auto state = m_state;
    const QPointer<OpenWalletListModel> guard{this};
    const QPointer<WalletModel> wallet_ref{wallet};
    state->transaction = true;
    state->inserting = wallet;
    beginInsertRows({}, row, row);
    if (!guard) return false;
    State::Node* node;
    if (state->free.empty()) {
        state->arena.emplace_back();
        node = &state->arena.back();
    } else {
        node = state->free.front();
        state->free.pop_front();
        *node = {};
    }
    node->key = ++state->next;
    node->wallet = wallet;
    state->keys.emplace(wallet, node->key);
    state->observers.emplace(wallet, wallet_ref);
    state->root = State::Insert(state->root, node);
    endInsertRows();
    if (!guard) return false;
    state->inserting = nullptr;
    state->transaction = false;
    if (state->closed) {
        m_state.reset();
        return false;
    }
    if (!wallet_ref || !wallet_ref->available()) state->removals.insert(wallet);
    recheck();
    return guard && m_state == state && state->keys.contains(wallet);
}
void OpenWalletListModel::removeWallet(WalletModel* wallet)
{
    const QPointer<OpenWalletListModel> guard{this};
    const bool removed = removeWalletRow(wallet);
    if (guard && removed) recheck();
}
bool OpenWalletListModel::removeWalletRow(WalletModel* wallet)
{
    if (!m_state || m_state->closed) return false;
    if (m_state->transaction) {
        // Only a live row or the single promised insertion can enter this
        // inventory; foreign pointers cannot grow a deferred-removal queue.
        if (m_state->keys.contains(wallet) || m_state->inserting == wallet) m_state->removals.insert(wallet);
        return false;
    }
    const int row = rowForWallet(wallet);
    if (row < 0) return false;
    auto state = m_state;
    const auto key = state->keys.at(wallet);
    const QPointer<OpenWalletListModel> guard{this};
    state->transaction = true;
    beginRemoveRows({}, row, row);
    if (!guard) return false;
    State::Node* removed{nullptr};
    state->root = State::Remove(state->root, key, removed);
    state->keys.erase(wallet);
    state->observers.erase(wallet);
    state->removals.erase(wallet);
    removed->wallet = nullptr;
    state->free.push_back(removed);
    endRemoveRows();
    if (!guard) return false;
    state->transaction = false;
    if (state->closed) {
        m_state.reset();
        return false;
    }
    // The caller owns recheck, so the bounded drain does not recurse.
    return true;
}
void OpenWalletListModel::recheck()
{
    if (!m_state || m_state->closed || m_state->transaction || m_state->rechecking) return;
    const auto state = m_state;
    const QPointer<OpenWalletListModel> guard{this};
    state->rechecking = true;
    for (int size_limit = 32; size_limit > 0 && !state->removals.empty(); --size_limit) {
        auto* wallet = *state->removals.begin();
        state->removals.erase(state->removals.begin());
        removeWalletRow(wallet);
        if (!guard || m_state != state) return;
    }
    state->rechecking = false;
    if (!state->removals.empty() && !state->scheduled) {
        state->scheduled = true;
        m_post([guard, state] {
            state->scheduled = false;
            if (guard && guard->m_state == state) guard->recheck();
        });
    }
}

void WalletManager::Cleanup::prunePendingOpens()
{
    if (!values) return;
    const uint64_t oldest = std::min(values->starting_origin, values->origins.empty() ? std::numeric_limits<uint64_t>::max() : *values->origins.begin());
    int size_limit{32};
    while (size_limit-- > 0 && !values->close_order.empty()) {
        const auto next = values->close_order.begin();
        if (next->first.first >= oldest) break;
        const auto found = values->closed.find(next->second->name);
        if (found != values->closed.end() && found->second == next->second) values->closed.erase(found);
        values->close_order.erase(next);
    }
    if (!values->close_order.empty() && values->close_order.begin()->first.first < oldest) {
        const auto self = shared_from_this();
        post([self] { self->prunePendingOpens(); });
    }
}

void WalletManager::Cleanup::watch(WalletModel* model)
{
    if (!model || !values || values->alive.contains(model)) return;
    values->alive.emplace(model, model);
    ++native_backends;
    const auto weak = weak_from_this();
    model->whenNativeDrained(*bridge, [weak] { if (const auto state = weak.lock()) { --state->native_backends; state->finish(); } });
    QObject::connect(model, &QObject::destroyed, bridge.get(), [weak, model] {
        if (const auto state = weak.lock(); state && state->values) {
            state->values->alive.erase(model); state->values->disposing.erase(model); state->values->open_states.erase(model); state->finish();
        }
    });
}

bool WalletManager::Cleanup::attachEntry(WalletModel* model, bool remove)
{
    if (!model || !values || values->disposing.contains(model)) return false;
    if (!values->alive.contains(model)) watch(model);
    const bool target = observer && host->forgetCloseTarget(model);
    values->disposing.insert(model);
    const auto name = model->name();
    if (model != empty) values->closing_names.insert(name);
    const auto self = shared_from_this();
    const QPointer<WalletModel> model_ref{model};
    const auto completed = std::make_shared<std::atomic_bool>(false);
    const auto shutdown_done = std::make_shared<bool>(false); // GUI bridge only.
    const auto found_open = values->open_states.find(model);
    const std::weak_ptr<OpenState> weak_open = found_open == values->open_states.end()
        ? std::weak_ptr<OpenState>{} : found_open->second;
    const auto disposed = [self, model_ref, model, name, completed, shutdown_done, weak_open] {
        const auto open_state = weak_open.lock();
        if (!*shutdown_done || (open_state && !open_state->pending_results.empty())) return;
        if (completed->exchange(true) || !self->values) return;
        if (open_state) open_state->cleanup_ready = {};
        self->values->disposing.erase(model);
        const auto closing_name = self->values->closing_names.find(name);
        if (closing_name != self->values->closing_names.end()) self->values->closing_names.erase(closing_name);
        if (model_ref && model != self->empty) model_ref->deleteLater();
        self->finish();
    };
    if (const auto open_state = weak_open.lock()) open_state->cleanup_ready = disposed;
    const auto drained = [shutdown_done, disposed] { *shutdown_done = true; disposed(); };
    QObject::connect(model, &WalletModel::shutdownFinished, bridge.get(), drained);
    if (model->shutdownComplete()) post(drained);
    if (const auto opening = model->opening()) opening->dispose(remove);
    return target;
}

void WalletManager::Cleanup::enqueue()
{
    if (std::exchange(pumping, true)) return;
    const auto self = shared_from_this();
    post([self] { self->pumping = false; self->pump(); });
}

void WalletManager::Cleanup::drainValues(std::function<void()> done)
{
    value_cleanup->close(std::move(done));
}

void WalletManager::Cleanup::pump()
{
    if (!started || batches_done || !values) return;
    int size_limit{32};
    while (size_limit-- > 0) {
        if (!values->forms.empty()) {
            auto form = std::move(values->forms.begin()->second); values->forms.erase(values->forms.begin());
            if (form.owner) form.close();
            continue;
        }
        if (values->pending.empty()) break;
        auto* raw = values->pending.front(); values->pending.pop_front();
        const auto found = values->alive.find(raw);
        if (found == values->alive.end() || !found->second) continue;
        const QPointer<WalletModel> model = found->second;
        const auto name = model->name();
        const bool target = attachEntry(model, false);
        model->beginShutdown();
        if (observer) {
            if (target) host->notice(Notice::CloseTarget);
            if (observer) host->loadState(name, false);
        }
    }
    if (!values->forms.empty() || !values->pending.empty()) { enqueue(); return; }
    batches_done = true;
    if (empty) { attachEntry(empty, false); empty->beginShutdown(); }
    const auto self = shared_from_this();
    const auto notified = std::make_shared<std::atomic_bool>(false);
    drainValues([self, notified] {
        self->shutdown([self, notified] {
            self->post([self, notified] {
                if (notified->exchange(true)) return;
                self->native_done = true;
                if (self->observer) self->host->notice(Notice::NativeDrained);
                self->finish();
            });
        });
    });
    finish();
}

void WalletManager::Cleanup::finish()
{
    if (!started || !batches_done || native_backends || (values && !values->disposing.empty())) return;
    // The native cleanup reservation owns all large inventory containers.
    // Dropping its hold lets the executor finish only after teardown runs.
    values.reset();
    if (!native_done || std::exchange(completed, true)) return;
    if (auto join = std::exchange(join_when_drained, {})) join();
    else notifyClosed();
}
void WalletManager::Cleanup::notifyClosed()
{
    if (empty) { if (observer) empty->setParent(observer); else empty->deleteLater(); }
    if (observer) host->notice(Notice::Disposed);
    keep_alive.reset();
}

bool WalletManager::registerModel(WalletModel* wallet_model, std::shared_ptr<OpenState> open_state)
{
    const auto manager_lifetime = shared_from_this();
    const QPointer<QObject> observer{m_host->owner};
    const QPointer<WalletModel> model_ref{wallet_model};
    if (!open_state) open_state = retain<OpenState>([] { return std::make_unique<OpenState>(); });
    if (!open_state || !observer || m_host->stopping() || !model_ref) return false;
    open_state->model = wallet_model;
    open_state->identity = wallet_model->opening()->identity();
    m_cleanup->values->open_states.emplace(wallet_model, std::move(open_state));
    m_cleanup->watch(wallet_model);
    const std::weak_ptr<WalletManager> weak = manager_lifetime;
    const auto host = m_host;
    QObject::connect(wallet_model, &WalletModel::availableChanged, observer, [weak, host, wallet_model] {
        if (const auto manager = weak.lock(); manager && host->owner) {
            if (wallet_model->available() && !host->stopping()) manager->m_open_wallet_model->addWallet(wallet_model);
            else {
                host->prepareForget(wallet_model);
                manager->m_open_wallet_model->removeWallet(wallet_model);
            }
        }
    });
    QObject::connect(wallet_model, &WalletModel::walletUnloaded, observer,
        [weak, host, model_ref, post = m_services.post] {
            post([weak, host, model_ref] { if (const auto manager = weak.lock(); manager && host->owner && model_ref) manager->removeModel(model_ref, false); });
        });
    QObject::connect(wallet_model, &WalletModel::closeConfirmed, observer, [weak, host, wallet_model] {
        if (const auto manager = weak.lock(); manager && host->owner) manager->removeModel(wallet_model, true);
    });
    QObject::connect(wallet_model, &WalletModel::closePromptChanged, observer, [host, wallet_model] {
        if (host->owner) host->closePromptChanged(wallet_model);
    });
    return true;
}

void WalletManager::removeModel(WalletModel* wallet_model, bool remove)
{
    const auto manager_lifetime = shared_from_this();
    if (!wallet_model || wallet_model == m_services.empty) {
        return;
    }

    const QPointer<QObject> observer{m_host->owner};
    m_host->prepareForget(wallet_model);
    closeOpening(wallet_model);
    if (!observer || m_host->stopping()) return;
    QString wallet_name;
    WalletModel* next_selected_wallet{nullptr};
    {
        QMutexLocker locker(&m_wallets_mutex);
        const auto position = m_wallet_positions.find(wallet_model);
        if (position == m_wallet_positions.end()) {
            return;
        }

        wallet_name = wallet_model->name();
        next_selected_wallet = firstAvailable(wallet_model);
        m_wallets.erase(position->second); m_wallet_positions.erase(position); m_wallet_names.erase(wallet_name);
        if (m_name_list) { std::lock_guard name_lock{m_name_list->mutex}; m_name_list->names.erase(wallet_name); }
        m_wallet_information.erase(wallet_model);
    }

    const bool loaded = !m_wallets.empty();
    const bool loaded_changed = m_host->commitLoaded(loaded);
    // Commit the cached snapshot and resource transfer before any observer
    // can remove or destroy this controller in a nested GUI delivery.
    const bool target_changed = attachCleanup(wallet_model, remove);
    m_host->forget(wallet_model, next_selected_wallet);
    if (!observer) return;
    m_open_wallet_model->removeWallet(wallet_model); if (!observer) return;
    wallet_model->beginShutdown(remove); if (!observer) return;
    if (target_changed) { m_host->notice(Notice::CloseTarget); if (!observer) return; }
    m_host->notice(Notice::Inventory); if (!observer) return;
    m_host->loadState(wallet_name, false);
    if (!observer) return;
    if (loaded_changed) m_host->notice(Notice::LoadedChanged);
}

WalletModel* WalletManager::attachWallet(std::unique_ptr<interfaces::Wallet>& wallet, const QString& name)
{
    if (!wallet) return nullptr;
    return attachWallet([&wallet](auto&) { return std::move(wallet); }, name, {}, 0, {});
}

WalletModel* WalletManager::attachWallet(walletloading::TakeWallet take, const std::optional<QString>& captured_name,
                                          std::shared_ptr<OpenOrigin> origin, uint64_t incoming_sequence,
                                          walletopening::NativeEvents native_events)
{
    const auto manager_lifetime = shared_from_this();
    if (m_host->stopping()) return nullptr;
    const QPointer<QObject> guard{m_host->owner};
    ++m_open_depth;
    const auto update_guard = qScopeGuard([guard, manager_lifetime] {
        if (!guard) return;
        --manager_lifetime->m_open_depth;
        manager_lifetime->m_host->notice(Notice::UpdatesReleased);
    });
    const auto state = m_cleanup;
    const auto values = state->values;
    const auto load_id = m_host->loadId();
    const auto current = [&] {
        return guard && !m_host->stopping() && state->values == values && m_host->loadCurrent(load_id);
    };
    if (!captured_name) { m_host->loadError(QCoreApplication::translate("WalletController", "Wallet information is unavailable.")); return nullptr; }
    const QString& name = *captured_name;
    if (!origin) origin = m_publishing_origin ? m_publishing_origin : m_notification_origin;
    if (!origin) { m_host->openUnavailable(false); return nullptr; }
    const auto source_sequence = incoming_sequence ? incoming_sequence : origin->start_event;
    std::shared_ptr<OpenState> previous_opening;
    if (const auto bound = origin->bindings.find(name); bound != origin->bindings.end()) previous_opening = bound->second->opening;
    if (!previous_opening) {
        if (const auto closed = values->closed.find(name); closed != values->closed.end()) previous_opening = closed->second->opening;
    }
    if (!previous_opening) {
        if (const auto named = m_wallet_names.find(name); named != m_wallet_names.end()) previous_opening = values->open_states.at(named->second);
    }
    const auto unloaded = previous_opening ? previous_opening->unloaded->load() : 0;
    if (unloaded && source_sequence <= unloaded) { m_host->openUnavailable(true); return nullptr; }
    if (incoming_sequence && unloaded && incoming_sequence > unloaded) {
        if (previous_opening->model && !previous_opening->model->available()) {
            removeModel(previous_opening->model, false);
            if (!current()) return nullptr;
        }
        auto fresh = newOrigin();
        if (!current()) return nullptr;
        if (!fresh) { m_host->openUnavailable(false); return nullptr; }
        origin = std::move(fresh);
    }
    if (origin->unavailable || source_sequence <= m_open_unavailable_event_cutoff) { m_host->openUnavailable(false); return nullptr; }
    if (const auto closed = values->closed.find(name); closed != values->closed.end() && source_sequence <= closed->second->event_cutoff) {
        m_host->openUnavailable(true);
        return nullptr;
    }
    std::shared_ptr<OpenState> open_state;
    if (const auto found = origin->bindings.find(name); found != origin->bindings.end()) {
        open_state = found->second->opening;
        if (open_state->closed || !open_state->model || !open_state->model->available() || open_state->model->opening()->identity() != open_state->identity) {
            m_host->openUnavailable(true);
            return nullptr;
        }
    }
    WalletModel* model{open_state ? open_state->model.data() : nullptr};
    bool mismatched_opening{false};
    {
        QMutexLocker locker(&m_wallets_mutex);
        if (const auto found = m_wallet_names.find(name); found != m_wallet_names.end()) {
            mismatched_opening = model && model != found->second;
            model = found->second;
        }
    }
    if (mismatched_opening) { m_host->openUnavailable(true); return nullptr; }
    if (!open_state && model) open_state = m_cleanup->values->open_states.at(model);
    if (!open_state) open_state = retain<OpenState>([native_events] {
        auto value = std::make_unique<OpenState>();
        if (native_events.unloaded) value->unloaded = native_events.unloaded;
        return value;
    });
    if (!current()) return nullptr;
    if (!open_state) { origin->unavailable = true; m_host->openUnavailable(false); return nullptr; }
    if (!origin->bindings.contains(name)) {
        auto binding = retain<OpenOrigin::Binding>([name, open_state] {
            auto value = std::make_unique<OpenOrigin::Binding>(); value->name = name; value->opening = open_state; return value;
        });
        if (!current()) return nullptr;
        if (!binding) { origin->unavailable = true; m_host->openUnavailable(false); return nullptr; }
        origin->bindings.emplace(binding->name, binding);
    }
    if (native_events.unloaded && native_events.unloaded->load()) {
        const auto unloaded = native_events.unloaded->load();
        uint64_t empty{0}; open_state->unloaded->compare_exchange_strong(empty, unloaded);
        open_state->closed = true;
        if (model) removeModel(model, false);
        if (current()) m_host->openUnavailable(true);
        return nullptr;
    }
    const bool added = !model;
    if (added) {
        std::unique_ptr<interfaces::Handler> handler;
        auto wallet = take ? take(handler) : walletopening::Source{};
        if (!std::visit([](const auto& source) { return bool(source); }, wallet)) {
            m_host->openUnavailable(false);
            return nullptr;
        }
        model = m_host->createWalletModel(std::move(wallet), captured_name.value_or(QString{}), {m_open_clock, open_state->unloaded}, std::move(handler));
        m_cleanup->watch(model);
        if (!registerModel(model, open_state)) {
            if (!current()) return nullptr;
            const bool target = attachCleanup(model, false);
            model->beginShutdown(false);
            if (!current()) return nullptr;
            if (target) m_host->notice(Notice::CloseTarget);
            if (!current()) return nullptr;
            m_host->openUnavailable(false);
            return nullptr;
        }
        if (!model->available()) {
            const bool unloaded = open_state->unloaded->load() != 0;
            if (unloaded) open_state->closed = true;
            const bool target = attachCleanup(model, false);
            model->beginShutdown(false);
            if (!current()) return nullptr;
            if (target) m_host->notice(Notice::CloseTarget);
            if (!current()) return nullptr;
            m_host->openUnavailable(unloaded);
            return nullptr;
        }
        m_host->information(model, Information::Subscribe);
        insert(model, name);
    }
    if (origin->result_lifetime) retainResult(model, origin->result_lifetime);
    const QPointer<WalletModel> model_ref{model};
    const auto still_attached = [&] {
        return current() && model_ref && !open_state->closed && model_ref->available()
            && model_ref->opening()->identity() == open_state->identity && m_wallet_positions.contains(model_ref)
            && m_wallet_names.contains(name) && m_wallet_names.at(name) == model_ref;
    };
    const auto keep_attached = [&] {
        if (still_attached()) return true;
        if (current()) m_host->openUnavailable(true);
        return false;
    };
    const bool listed = m_open_wallet_model->addWallet(model);
    if (!keep_attached()) return nullptr;
    if (!listed) {
        m_host->openUnavailable(false);
        return nullptr;
    }
    m_host->information(model, Information::ApplyAlias);
    if (!keep_attached()) return nullptr;
    if (added) {
        m_host->notice(Notice::Inventory);
        if (!keep_attached()) return nullptr;
    }
    m_host->loadState(name, true);
    if (!keep_attached()) return nullptr;
    m_host->information(model, Information::Initialize);
    if (!keep_attached()) return nullptr;
    m_host->notice(Notice::Loaded);
    if (!keep_attached()) return nullptr;
    m_host->notice(Notice::Found);
    if (!keep_attached()) return nullptr;
    if (m_publishing_origin == origin) m_host->notice(Notice::OpenAvailable);
    return model;
}

void WalletManager::observeOpening(const std::shared_ptr<OpenOrigin>& source, const std::shared_ptr<OpenOrigin>& intent,
                                   const QString& name, WalletModel* wallet_view, uint64_t notification_sequence, uint64_t incoming_sequence)
{
    const auto manager_lifetime = shared_from_this();
    const QPointer<QObject> observer{m_host->owner};
    const auto values = m_cleanup->values;
    const auto current = [&] { return observer && !m_host->stopping() && values && m_cleanup->values == values && intent == m_command_origin; };
    if (!current() || !source || !intent || source->unavailable || intent->unavailable || !notification_sequence || !containsExact(wallet_view)) return;
    const auto existing = intent->bindings.find(name);
    if (existing != intent->bindings.end() && (existing->second->opening->closed || existing->second->opening->model != wallet_view)) return;
    const auto found = source->bindings.find(name);
    auto binding = found != source->bindings.end() ? found->second : std::shared_ptr<OpenOrigin::Binding>{};
    auto opening = binding ? binding->opening : std::shared_ptr<OpenState>{};
    if (!opening || opening->model != wallet_view) {
        // A fresh notification can still carry the GUI context of an opening
        // whose Native unload was already observed. Only an intent accepted
        // AFTER that unload may bind the exact newly attached model.
        if (!opening) {
            const auto closed = values->closed.find(name);
            if (closed == values->closed.end()) return;
            opening = closed->second->opening;
        }
        const auto unloaded = opening->unloaded->load();
        if (!opening->closed || !unloaded || incoming_sequence <= unloaded || intent->start_event <= unloaded) return;
        const auto actual = values->open_states.find(wallet_view);
        if (actual == values->open_states.end() || actual->second == opening) return;
        opening = actual->second;
        binding = retain<OpenOrigin::Binding>([name, opening] {
            auto value = std::make_unique<OpenOrigin::Binding>(); value->name = name; value->opening = opening; return value;
        });
        if (!current()) return;
        if (!binding) { intent->unavailable = true; return; }
    }
    if (opening->closed || opening->unloaded->load() || opening->model != wallet_view
        || !wallet_view->available() || wallet_view->opening()->identity() != opening->identity) return;
    if (existing != intent->bindings.end() && existing->second->opening != opening) return;
    // Only an owned transfer that just passed the source origin's attachment
    // boundaries can associate another intent with this exact opening. Name alone
    // never replaces an earlier association, including a closed same-name one.
    if (existing != intent->bindings.end()) binding = existing->second;
    if (!binding->notification_sequence || notification_sequence < binding->notification_sequence) binding->notification_sequence = notification_sequence;
    if (existing == intent->bindings.end()) intent->bindings.emplace(name, binding);
}

std::shared_ptr<WalletManager::OpenOrigin> WalletManager::newOrigin()
{
    const auto manager_lifetime = shared_from_this();
    const QPointer<QObject> observer{m_host->owner};
    if (m_origin_sequence == std::numeric_limits<uint64_t>::max()) return {};
    const auto sequence = ++m_origin_sequence;
    const auto start_event = m_open_clock->next();
    if (!start_event) return {};
    const auto state = m_cleanup;
    const auto values = state->values;
    const auto post = m_services.post;
    const auto previous_start = values->starting_origin;
    values->starting_origin = std::min(previous_start, sequence);
    const auto start_guard = qScopeGuard([state, values, previous_start] {
        values->starting_origin = previous_start;
        if (state->values == values) state->prunePendingOpens();
    });
    auto registration = retain<uint64_t>([sequence] { return std::make_unique<uint64_t>(sequence); });
    if (!registration || !observer || m_host->stopping() || state->values != values) return {};
    const std::weak_ptr<Cleanup> weak = state;
    auto origin = retain<OpenOrigin>([sequence, start_event, weak, registration, post] {
        auto value = std::make_unique<OpenOrigin>();
        value->sequence = sequence;
        value->start_event = start_event;
        value->disposed = [weak, registration, post] {
            post([weak, registration] {
                if (const auto owner = weak.lock(); owner && owner->values) {
                    owner->values->origins.erase(*registration);
                    owner->prunePendingOpens();
                }
            });
        };
        return value;
    });
    if (!observer || m_host->stopping() || state->values != values) return {};
    if (origin) values->origins.insert(sequence);
    return origin;
}

void WalletManager::closeOpening(WalletModel* wallet)
{
    const auto manager_lifetime = shared_from_this();
    const QPointer<QObject> observer{m_host->owner};
    const auto state = m_cleanup;
    const auto values = state->values;
    if (!values) return;
    const auto found = values->open_states.find(wallet);
    if (found == values->open_states.end() || found->second->closed) return;
    const auto opening = found->second;
    const auto unloaded = opening->unloaded->load();
    const auto observed = unloaded ? unloaded : m_open_clock->next();
    const auto cutoff = observed ? observed : std::numeric_limits<uint64_t>::max();
    const auto origin_cutoff = m_origin_sequence;
    const QString name = wallet->name();
    opening->closed = true; // Boundary before allocation or any reentrant signal.
    m_host->prepareForget(wallet);
    wallet->close();
    if (!observer || m_host->stopping() || state->values != values) return;
    std::shared_ptr<Cleanup::CloseBoundary> cutoff_guard;
    if (m_close_cutoff_sequence != std::numeric_limits<uint64_t>::max()) {
        cutoff_guard = retain<Cleanup::CloseBoundary>([name, origin_cutoff, cutoff, opening] {
            return std::make_unique<Cleanup::CloseBoundary>(Cleanup::CloseBoundary{name, origin_cutoff, cutoff, opening});
        });
    }
    if (!observer || m_host->stopping() || state->values != values) return;
    if (cutoff_guard && m_close_cutoff_sequence != std::numeric_limits<uint64_t>::max()) {
        const auto latest = values->closed.find(name);
        if (latest == values->closed.end() || latest->second->event_cutoff <= cutoff) values->closed.insert_or_assign(name, cutoff_guard);
        values->close_order.emplace(std::pair{origin_cutoff, ++m_close_cutoff_sequence}, cutoff_guard);
    } else {
        m_open_unavailable_event_cutoff = std::max(m_open_unavailable_event_cutoff, cutoff);
    }
    auto next_origin = newOrigin();
    if (!observer || m_host->stopping() || state->values != values) return;
    m_notification_origin = std::move(next_origin);
    m_host->contextChanged();
    if (observer && !m_host->stopping()) state->prunePendingOpens();
}

WalletManager::WalletManager(std::shared_ptr<Callbacks> host, Services services)
    : m_host(std::move(host)), m_services(std::move(services))
{
    m_cleanup = std::make_shared<Cleanup>();
    m_cleanup->shutdown = m_services.shutdown;
    m_cleanup->value_cleanup = std::make_shared<execution::ValueCleanupQueue>(m_services.value_cleanup);
    m_cleanup->bridge = m_services.bridge;
    m_cleanup->observer = m_host->owner; m_cleanup->host = m_host; m_cleanup->empty = m_services.empty;
    m_cleanup->post = m_services.post;
    auto release_on_failure = qScopeGuard([this] { m_cleanup->values.reset(); });
    m_cleanup->values = retain<Cleanup::Values>([] { return std::make_unique<Cleanup::Values>(); });
    if (!m_cleanup->values) {
        // No wallet list or form inventory may be accepted without retained cleanup.
        m_cleanup->retained = false; m_cleanup->values = std::make_shared<Cleanup::Values>();
    }
    m_cleanup->watch(m_services.empty);
    m_open_wallet_model = new OpenWalletListModel(*this, m_host->owner, m_services.post);
    m_name_list = m_open_wallet_model->walletNames();
    release_on_failure.dismiss();
}

WalletManager::~WalletManager()
{
    if (!m_cleanup->started) m_cleanup->values.reset();
}

execution::ValueCleanup WalletManager::valueCleanup() const
{
    return [queue = m_cleanup->value_cleanup](auto cleanup) { return queue->hold(std::move(cleanup)); };
}

bool WalletManager::containsExact(WalletModel* wallet) const
{
    return wallet && m_wallet_positions.contains(wallet);
}
WalletModel* WalletManager::walletForName(const QString& name) const
{
    const auto found = m_wallet_names.find(name);
    return found != m_wallet_names.end() && found->second->available() ? found->second : nullptr;
}
WalletModel* WalletManager::firstAvailable(WalletModel* except) const
{
    if (!m_open_wallet_model) return nullptr;
    // The ordered row tree already excludes unavailable models. Looking at
    // its first two rows avoids scanning the entire live opening inventory.
    for (int row = 0; row < 2; ++row) {
        const auto index = m_open_wallet_model->index(row);
        auto* wallet = m_open_wallet_model->data(index, Qt::UserRole + 1).value<WalletModel*>();
        if (wallet != except && containsExact(wallet) && wallet->available()) return wallet;
    }
    return nullptr;
}
QList<QObject*> WalletManager::openWallets() const
{
    QMutexLocker locker(&m_wallets_mutex);
    return QList<QObject*>(m_wallets.begin(), m_wallets.end());
}
void WalletManager::rememberInformation(WalletModel* wallet, WalletInformation information)
{
    if (containsExact(wallet)) m_wallet_information.insert_or_assign(wallet, std::move(information));
}
void WalletManager::insert(WalletModel* wallet, const QString& name)
{
    QMutexLocker locker(&m_wallets_mutex);
    m_wallets.push_back(wallet); m_wallet_positions.emplace(wallet, std::prev(m_wallets.end())); m_wallet_names.insert_or_assign(name, wallet);
    if (m_name_list) { std::lock_guard name_lock{m_name_list->mutex}; m_name_list->names.insert(name); }
}
void WalletManager::close()
{
    if (m_open_wallet_model) m_open_wallet_model->close();
    clearOrigins();
    m_name_list.reset();
}
bool WalletManager::attachCleanup(WalletModel* model, bool remove)
{
    m_wallet_information.erase(model);
    return m_cleanup->attachEntry(model, remove);
}
void WalletManager::detachDisplay()
{
    // Preserve the paired Qt row transaction if its callback destroys the owner.
    if (!m_open_wallet_model) return;
    m_open_wallet_model->setParent(nullptr);
    m_open_wallet_model->deleteLater();
    m_open_wallet_model = nullptr;
}
void WalletManager::detachController() { m_cleanup->observer = nullptr; m_host->owner = nullptr; }
void WalletManager::beginCleanup(std::shared_ptr<execution::Executor> executor,
                                     std::function<void(std::function<void()>)> notification_cleanup)
{
    auto state = m_cleanup; state->keep_alive = state; state->started = true;
    if (notification_cleanup) {
        state->shutdown = [dispose = std::move(notification_cleanup), shutdown = std::move(state->shutdown)](auto done) {
            dispose([shutdown, done = std::move(done)]() mutable { shutdown(std::move(done)); });
        };
    }
    if (executor) {
        state->join_when_drained = JoinThreadAfterDrain([executor = std::move(executor)] { executor->stopAndJoin(); },
            state->bridge.get(), [state] { state->notifyClosed(); });
    }
    state->values->pending = std::move(m_wallets);
    state->values->forms = std::move(m_forms);
    state->values->names = std::move(m_wallet_names);
    state->values->positions = std::move(m_wallet_positions);
    state->values->information = std::move(m_wallet_information);
    state->enqueue();
}
void WalletManager::registerForm(QObject* form, std::function<void()> close)
{
    m_forms.emplace(form, Form{form, std::move(close)});
}
void WalletManager::forgetForm(QObject* form)
{
    m_forms.erase(form);
    if (m_cleanup->values) m_cleanup->values->forms.erase(form);
}

void WalletManager::retainResult(WalletModel* wallet, const std::shared_ptr<ResultLifetime>& lifetime)
{
    const auto state = m_cleanup;
    if (!state->values || !lifetime) return;
    const auto found = state->values->open_states.find(wallet);
    if (found == state->values->open_states.end() || !found->second->pending_results.insert(lifetime).second) return;
    const std::weak_ptr<Cleanup> weak = state;
    const std::weak_ptr<ResultLifetime> item_id = lifetime;
    lifetime->whenReleased([weak, item_id, wallet, post = m_services.post] {
        post([weak, item_id, wallet] {
            const auto owner = weak.lock();
            if (!owner || !owner->values) return;
            const auto found = owner->values->open_states.find(wallet);
            if (found == owner->values->open_states.end()) return;
            const auto open_state = found->second;
            if (const auto item = item_id.lock()) open_state->pending_results.erase(item);
            const auto ready = open_state->cleanup_ready; // Completion clears its stored copy.
            if (ready) ready();
        });
    });
}

namespace {
struct ManagerCreationReservation final : walletloading::WalletListReservation {
    ManagerCreationReservation(std::shared_ptr<walletloading::Release> release, std::shared_ptr<walletloading::LoadWatcher> observed,
        std::weak_ptr<WalletManager> manager, std::shared_ptr<WalletManager::OpenOrigin> value)
        : WalletListReservation(std::move(release), std::move(observed)), owner(std::move(manager)), origin(std::move(value)) {}
    std::weak_ptr<WalletManager> owner;
    std::shared_ptr<WalletManager::OpenOrigin> origin;
};
}
std::shared_ptr<walletloading::WalletListReservation> WalletManager::reserveCreation()
{
    const auto lifetime = shared_from_this();
    if (!m_host->owner || m_host->stopping() || m_open_depth || !m_cleanup->retained) return {};
    auto origin = newOrigin();
    if (!origin || !m_host->owner || m_host->stopping()) return {};
    const auto make_status = [clock = m_open_clock] { return std::make_unique<walletloading::LoadWatcher>(clock); };
    auto native_events = retain<walletloading::LoadWatcher>(make_status);
    if (!native_events) return {};
    auto release = std::make_shared<ResultLifetime>(); origin->result_lifetime = release;
    auto reservation = std::make_shared<ManagerCreationReservation>(std::move(release), std::move(native_events), weak_from_this(), origin);
    m_command_origin = std::move(origin);
    m_host->contextChanged();
    return reservation;
}
walletloading::Result WalletManager::publishCreation(const std::shared_ptr<walletloading::WalletListReservation>& opaque,
    walletloading::TakeWallet take, const QString& wallet_id, walletopening::NativeEvents native_events)
{
    return publishWithLifetime(opaque, std::move(take), wallet_id, std::move(native_events), {});
}
walletloading::Result WalletManager::publishWithLifetime(const std::shared_ptr<walletloading::WalletListReservation>& opaque,
    walletloading::TakeWallet take, const QString& wallet_id, walletopening::NativeEvents native_events, std::shared_ptr<walletloading::Release> cell)
{
    const auto lifetime = shared_from_this();
    const auto reservation = std::dynamic_pointer_cast<ManagerCreationReservation>(opaque);
    if (!reservation || reservation->owner.lock().get() != this || !m_host->owner || m_host->stopping() || m_open_depth) return {};
    // Notification-first attachment is already guarded by the aggregate ID.
    // Attach the exact cell before releasing that aggregate, even if this
    // opening closed reentrantly before result update.
    if (cell) {
        const auto binding = reservation->origin->bindings.find(wallet_id);
        if (binding != reservation->origin->bindings.end()) retainResult(binding->second->opening->model, cell);
    }
    if (reservation->load_watcher->failed() || (m_command_origin && m_command_origin != reservation->origin)) return {};
    m_command_origin = reservation->origin;
    const auto previous = exchangePublishingOrigin(reservation->origin);
    const auto restore = qScopeGuard([lifetime, previous] { lifetime->exchangePublishingOrigin(previous); });
    const auto original_lifetime = reservation->origin->result_lifetime;
    if (cell) reservation->origin->result_lifetime = cell;
    const auto restore_lifetime = qScopeGuard([reservation, original_lifetime] { reservation->origin->result_lifetime = original_lifetime; });
    auto* exact = take ? attachWallet(std::move(take), wallet_id, reservation->origin, 0, std::move(native_events)) : nullptr;
    if (exact && exact->available() && containsExact(exact)) return {exact, walletloading::Availability::Available, {}};
    const auto binding = reservation->origin->bindings.find(wallet_id);
    if (binding != reservation->origin->bindings.end() && binding->second->opening->closed) {
        return {binding->second->opening->model, walletloading::Availability::Closed,
            QCoreApplication::translate("WalletCreationModel", "The wallet was created, then closed.")};
    }
    return {{}, walletloading::Availability::Unavailable,
        QCoreApplication::translate("WalletCreationModel", "Wallet storage was created, but its view could not be published.")};
}
void WalletManager::finishCreation(const std::shared_ptr<walletloading::WalletListReservation>& opaque)
{
    const auto lifetime = shared_from_this();
    const auto reservation = std::dynamic_pointer_cast<ManagerCreationReservation>(opaque);
    if (!reservation || reservation->owner.lock().get() != this || !m_host->owner || m_host->stopping()) return;
    if (m_command_origin != reservation->origin) return;
    m_command_origin.reset();
    m_notification_origin = newOrigin();
    if (m_host->owner && !m_host->stopping()) m_host->contextChanged();
}
