// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/monospaceoutputmodel.h>
#include <qml/guithread.h>
#include <qml/executor.h>

#include <QTextCursor>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QClipboard>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <optional>

namespace {
constexpr int CAPTURE_ROWS{32};
constexpr qsizetype CAPTURE_CHARS{16 * 1024};
constexpr qsizetype SOURCE_ROW_CHARS{8192};
constexpr qsizetype SOURCE_CHARS{4 * 1024 * 1024};
constexpr qsizetype SNAPSHOT_BYTES{8 * 1024 * 1024};
constexpr int OUTPUT_ROWS{50'000};
constexpr int ROW_CHARS{1024};
constexpr int SEARCH_ROWS{64};
constexpr int SEARCH_MATCHES{10'000};

template <typename Work, typename Done, typename Failed>
bool SubmitOutput(const UiServices::Callbacks& callbacks, Work work, Done done, Failed failed)
{
    if (!callbacks.utility) return false;
    auto packet = execution::MakeTask(std::move(work), std::move(done), std::move(failed));
    return callbacks.utility->post([packet = std::move(packet)] {
        packet->execute();
        packet->deliver();
    });
}

QString FragmentHtml(QTextDocument& document, int start, int end)
{
    QTextCursor cursor{&document};
    cursor.setPosition(start);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    QString html = cursor.selection().toHtml();
    const auto begin = html.indexOf(QStringLiteral("<!--StartFragment-->"));
    const auto finish = html.indexOf(QStringLiteral("<!--EndFragment-->"));
    if (begin >= 0 && finish >= begin) return html.mid(begin + 20, finish - begin - 20);
    const auto body = html.indexOf(QLatin1Char('>'), html.indexOf(QStringLiteral("<body")));
    const auto close = html.lastIndexOf(QStringLiteral("</body>"));
    return body >= 0 && close > body ? html.mid(body + 1, close - body - 1) : html;
}
} // namespace

struct MonospaceOutputModel::Diff {
    enum class Kind { Reset, Unchanged, Append, RemoveTail, ChangeRange, ShiftAppend, EditAndAppend, EditAndRemoveTail };
    Kind kind{Kind::Reset};
    int start{0};
    int count{0};
    int extra{0};

    static Diff compute(const Rows& prev, const Rows& next)
    {
        const int old_n = int(prev.size());
        const int new_n = int(next.size());
        if (old_n == 0 && new_n == 0) return {Kind::Unchanged, 0, 0, 0};
        if (old_n == 0 || new_n == 0) return {Kind::Reset, 0, 0, 0};

        int prefix{0};
        while (prefix < old_n && prefix < new_n && prev[prefix] == next[prefix]) ++prefix;
        if (prefix == old_n && prefix == new_n) return {Kind::Unchanged, 0, 0, 0};
        if (prefix == old_n && new_n > old_n) return {Kind::Append, old_n, new_n - old_n, 0};
        if (prefix == new_n && old_n > new_n) return {Kind::RemoveTail, new_n, old_n - new_n, 0};

        if (old_n >= 2) {
            const int max_shift = std::min(old_n - 1, 256);
            for (int shift = 1; shift <= max_shift; ++shift) {
                const int kept = old_n - shift;
                if (kept > new_n) continue;
                if (prev[shift] != next[0] || prev[old_n - 1] != next[kept - 1]) continue;
                if (std::equal(prev.cbegin() + shift, prev.cend(), next.cbegin())) {
                    return {Kind::ShiftAppend, 0, shift, new_n - kept};
                }
            }
        }

        int suffix{0};
        while (prefix + suffix < old_n && prefix + suffix < new_n &&
               prev[old_n - 1 - suffix] == next[new_n - 1 - suffix]) {
            ++suffix;
        }
        if (prefix == 0 && suffix == 0) return {Kind::Reset, 0, 0, 0};
        const int old_mid = old_n - prefix - suffix;
        const int new_mid = new_n - prefix - suffix;
        if (old_mid == new_mid) return {Kind::ChangeRange, prefix, old_mid, 0};
        if (suffix == 0) {
            if (new_n > old_n) return {Kind::EditAndAppend, prefix, old_n - prefix, new_n - old_n};
            return {Kind::EditAndRemoveTail, prefix, new_n - prefix, old_n - new_n};
        }
        return {Kind::Reset, 0, 0, 0};
    }
};

struct MonospaceOutputModel::SharedState : UiServices::Cleanup, std::enable_shared_from_this<SharedState> {
    struct UpdateRecord { quint64 generation{0}; quint64 base_version{0}; Diff diff{}; std::shared_ptr<const Rows> rows; bool truncated{false}; QString error; };
    struct CopyUpdate { quint64 generation; std::shared_ptr<const QString> text; };
    struct SearchUpdate { quint64 revision; std::shared_ptr<const Matches> matches; bool limited; bool reset; };
    Services services;
    std::function<void()> notify;
    // Retries every cleanup tracked by the services; runs on the GUI thread.
    std::function<void()> retry_all;
    std::mutex mutex;
    bool closed{false}, notice{false}, cleanup_scheduled{false};
    std::optional<UpdateRecord> update_record;
    std::optional<CopyUpdate> copy;
    std::optional<SearchUpdate> search;
    QList<std::shared_ptr<const void>> disposed;
    void wake()
    {
        bool send;
        { std::lock_guard lock{mutex}; send = !closed && !std::exchange(notice, true); }
        if (send) try { notify(); } catch (...) { std::lock_guard lock{mutex}; notice = false; }
    }
    void publish(UpdateRecord value)
    {
        UpdateRecord old{};
        {
            std::lock_guard lock{mutex};
            if (closed) return;
            if (update_record) old = std::move(*update_record);
            update_record = std::move(value);
        }
        // Replaced unpublished values die on the background caller. Keep the
        // closed value initialized independently of the optional slot state.
        old = {}; wake();
    }
    void publishSearch(SearchUpdate value)
    {
        std::optional<SearchUpdate> old;
        { std::lock_guard lock{mutex}; if (closed) return; old = std::exchange(search, std::move(value)); }
        old.reset(); wake();
    }
    void publishCopy(CopyUpdate value) {
        std::optional<CopyUpdate> old;
        { std::lock_guard lock{mutex}; if (closed) return; old = std::exchange(copy, std::move(value)); }
        old.reset(); wake();
    }
    bool dispose(std::shared_ptr<const void> value)
    {
        if (!value) return true;
        { std::lock_guard lock{mutex}; disposed.append(std::move(value)); }
        return retry();
    }
    size_t pending() override { std::lock_guard lock{mutex}; return disposed.size() + size_t(cleanup_scheduled); }
    bool retry() override
    {
        { std::lock_guard lock{mutex}; if (cleanup_scheduled || disposed.empty()) return true; cleanup_scheduled = true; }
        const auto self = shared_from_this();
        try {
        if (services.dispose && services.dispose([self] {
            QList<std::shared_ptr<const void>> values;
            { std::lock_guard lock{self->mutex}; values.swap(self->disposed); }
            values.clear();
            { std::lock_guard lock{self->mutex}; self->cleanup_scheduled = false; }
            self->wake();
            if (self->services.post) try { self->services.post([retry_all = self->retry_all] { if (retry_all) retry_all(); }); } catch (...) {}
        })) return true;
        } catch (...) {}
        std::lock_guard lock{mutex}; cleanup_scheduled = false; return false;
    }
};

struct MonospaceOutputModel::Snapshot {
    struct Source { QString text, left, right; int category; bool continuation{false}; };
    std::atomic_bool cancelled{false};
    quint64 generation{0}, source_revision{0}, base_version{0};
    int next_row{-1}, first_row{0};
    qsizetype source_chars{0}, bytes{0};
    bool rich{false}, truncated{false};
    std::shared_ptr<const Rows> previous;
    Diff diff{};
    Rows rows;
};

struct MonospaceOutputModel::Search {
    std::atomic_bool cancelled{false};
    quint64 revision;
    QString text;
    std::shared_ptr<const Rows> rows;
    std::shared_ptr<Matches> matches{std::make_shared<Matches>()};
    int row{0};
    bool reset{false}, limited{false};
};

MonospaceOutputModel::MonospaceOutputModel(QObject* parent) : QAbstractListModel(parent)
{
    m_refresh_timer.setSingleShot(true);
    m_refresh_timer.setInterval(0);
    connect(&m_refresh_timer, &QTimer::timeout, this, &MonospaceOutputModel::startCapture);
    useCallbacks({});
}

MonospaceOutputModel::~MonospaceOutputModel()
{
    close();
    // The services keep tracking a shared state with pending values after this model is gone.
    if (m_shared) m_shared->retry();
}

void MonospaceOutputModel::setServices(UiServices* services)
{
    if (!services || m_display || m_closed) return;
    m_display = services;
    connect(services, &UiServices::closed, this, &MonospaceOutputModel::close);
    Q_EMIT servicesChanged();
    if (services->isClosed()) close();
    else useCallbacks(services->callbacks());
}

void MonospaceOutputModel::useCallbacks(Services services)
{
    if (m_shared) {
        if (m_snapshot) { m_snapshot->cancelled = true; dispose(std::exchange(m_snapshot, {})); }
        if (m_search) { m_search->cancelled = true; dispose(std::exchange(m_search, {})); }
        dispose(std::exchange(m_rows, {})); dispose(std::exchange(m_matches, {}));
        m_visible_start = 0; m_visible_count = 0; ++m_rows_version;
        std::optional<SharedState::UpdateRecord> update_record;
        std::optional<SharedState::SearchUpdate> result;
        std::optional<SharedState::CopyUpdate> copy;
        { std::lock_guard lock{m_shared->mutex}; m_shared->closed = true;
          update_record = std::exchange(m_shared->update_record, {}); result = std::exchange(m_shared->search, {}); copy = std::exchange(m_shared->copy, {}); }
        if (update_record) dispose(std::move(update_record->rows));
        if (result) dispose(std::move(result->matches));
        if (copy) dispose(std::move(copy->text));
        m_shared->retry();
    }
    m_services = std::move(services);
    if (!m_services.post) m_services.post = guithread::QueuedPost();
    m_shared = std::make_shared<SharedState>();
    m_shared->services = m_services;
    if (m_display) {
        m_shared->retry_all = [services = m_display] { if (services) services->retryCleanups(); };
        m_display->track(m_shared);
    }
    const QPointer<MonospaceOutputModel> observer{this};
    m_shared->notify = [post = m_services.post, observer] {
        const auto turn = [observer] { if (observer) observer->publish(); };
        post(turn);
    };
    refresh();
}

void MonospaceOutputModel::dispose(std::shared_ptr<const void> value)
{
    if (m_shared && !m_shared->dispose(std::move(value))) {
        m_waiting_cleanup = true;
        retryCleanup();
    }
}

void MonospaceOutputModel::retryCleanup()
{
    if (m_closed || m_retry_scheduled) return;
    m_retry_scheduled = true;
    const QPointer<MonospaceOutputModel> observer{this};
    const auto retry = [observer] {
        if (!observer) return;
        observer->m_retry_scheduled = false;
        if (observer->m_shared->retry() && observer->m_shared->pending() <= 8) {
            observer->m_waiting_cleanup = false;
            observer->refresh();
        } else observer->retryCleanup();
    };
    if (m_services.retry) m_services.retry(retry);
    else QTimer::singleShot(1, this, retry);
}

void MonospaceOutputModel::close()
{
    if (std::exchange(m_closed, true)) return;
    m_refresh_timer.stop();
    if (m_snapshot) { m_snapshot->cancelled = true; dispose(std::exchange(m_snapshot, {})); }
    if (m_search) { m_search->cancelled = true; dispose(std::exchange(m_search, {})); }
    dispose(std::exchange(m_rows, {})); dispose(std::exchange(m_matches, {}));
    m_visible_start = 0; m_visible_count = 0; ++m_rows_version;
    std::optional<SharedState::UpdateRecord> update_record;
    std::optional<SharedState::SearchUpdate> search_result;
    std::optional<SharedState::CopyUpdate> copy;
    { std::lock_guard lock{m_shared->mutex}; m_shared->closed = true; update_record = std::exchange(m_shared->update_record, {}); search_result = std::exchange(m_shared->search, {}); copy = std::exchange(m_shared->copy, {}); }
    if (update_record) dispose(std::move(update_record->rows));
    if (search_result) dispose(std::move(search_result->matches));
    if (copy) dispose(std::move(copy->text));
    // Quiet boundary: no scene/model signals while the application stops accepting new requests.
}

int MonospaceOutputModel::rowCount(const QModelIndex& parent) const { return parent.isValid() || !m_rows ? 0 : m_visible_count; }
QVariant MonospaceOutputModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || !m_rows || index.row() < 0 || index.row() >= m_visible_count) return {};
    const auto& row = m_rows->at(m_visible_start + index.row());
    switch (role) {
    case ContentRole: return row.content;
    case PlainContentRole: return row.plain;
    case LeftRole: return row.left;
    case RightRole: return row.right;
    case CategoryRole: return row.category;
    default: return {};
    }
}
QHash<int, QByteArray> MonospaceOutputModel::roleNames() const
{
    return {{ContentRole, "content"}, {PlainContentRole, "plainContent"}, {LeftRole, "leftText"}, {RightRole, "rightText"}, {CategoryRole, "category"}};
}

void MonospaceOutputModel::setSourceModel(QAbstractItemModel* source)
{
    if (m_source == source) return;
    if (m_source) disconnect(m_source, nullptr, this, nullptr);
    m_source = source;
    if (source) {
        const auto changed = [this] { ++m_source_revision; refresh(); };
        connect(source, &QAbstractItemModel::modelReset, this, changed);
        connect(source, &QAbstractItemModel::rowsInserted, this, changed);
        connect(source, &QAbstractItemModel::rowsRemoved, this, changed);
        connect(source, &QAbstractItemModel::dataChanged, this, changed);
        connect(source, &QAbstractItemModel::layoutChanged, this, changed);
        connect(source, &QObject::destroyed, this, changed);
    }
    ++m_source_revision; refresh(); Q_EMIT sourceModelChanged();
}
#define OUTPUT_ROLE_SETTER(Name, Member) \
void MonospaceOutputModel::Name(const QString& role) { if (Member == role) return; Member = role.left(128); ++m_source_revision; refresh(); Q_EMIT sourceModelChanged(); }
OUTPUT_ROLE_SETTER(setContentRole, m_content_role)
OUTPUT_ROLE_SETTER(setLeftRole, m_left_role)
OUTPUT_ROLE_SETTER(setRightRole, m_right_role)
OUTPUT_ROLE_SETTER(setCategoryRole, m_category_role)
#undef OUTPUT_ROLE_SETTER
void MonospaceOutputModel::setRichText(bool rich) { if (m_rich == rich) return; m_rich = rich; ++m_source_revision; refresh(); Q_EMIT sourceModelChanged(); }
void MonospaceOutputModel::setActive(bool active)
{
    if (m_active == active || m_closed) return;
    m_active = active;
    if (active) refresh();
    else {
        m_refresh_timer.stop();
        if (m_snapshot) { m_snapshot->cancelled = true; dispose(std::exchange(m_snapshot, {})); }
        if (m_search) { m_search->cancelled = true; dispose(std::exchange(m_search, {})); }
        beginResetModel(); dispose(std::exchange(m_rows, {})); m_visible_start = 0; m_visible_count = 0; ++m_rows_version; endResetModel();
        dispose(std::exchange(m_matches, {})); m_match_index = -1;
        m_busy = m_search_busy = false;
        Q_EMIT countChanged(); Q_EMIT searchChanged(); Q_EMIT currentMatchChanged(); Q_EMIT changed();
    }
    Q_EMIT activeChanged();
}

void MonospaceOutputModel::refresh()
{
    if (!m_active || m_closed) return;
    if (m_shared->pending() > 8 || m_waiting_cleanup) {
        m_waiting_cleanup = true;
        retryCleanup();
        return;
    }
    m_refresh_timer.start();
}

void MonospaceOutputModel::startCapture()
{
    if (!m_active || m_closed) return;
    if (m_shared->pending() > 8 || m_waiting_cleanup) { m_waiting_cleanup = true; retryCleanup(); return; }
    if (!m_services.utility || !m_services.dispose) { m_error = tr("Output is temporarily unavailable."); m_busy = false; Q_EMIT changed(); return; }
    if (m_snapshot) { m_snapshot->cancelled = true; dispose(std::exchange(m_snapshot, {})); }
    auto snapshot = std::make_shared<Snapshot>();
    snapshot->generation = ++m_generation; snapshot->source_revision = m_source_revision; snapshot->rich = m_rich;
    snapshot->base_version = m_rows_version;
    snapshot->previous = m_rows;
    const int count = m_source ? m_source->rowCount() : 0;
    snapshot->next_row = count - 1; snapshot->first_row = std::max(0, count - OUTPUT_ROWS);
    snapshot->truncated = count > OUTPUT_ROWS;
    m_snapshot = snapshot; m_busy = true; m_error.clear(); Q_EMIT changed();
    captureNext(snapshot);
}

void MonospaceOutputModel::captureNext(const std::shared_ptr<Snapshot>& snapshot)
{
    if (m_closed || !m_active || snapshot != m_snapshot || snapshot->cancelled) return;
    if (snapshot->source_revision != m_source_revision) { refresh(); return; }
    QVector<Snapshot::Source> input;
    qsizetype captured{0};
    const auto roles = m_source ? m_source->roleNames() : QHash<int, QByteArray>{};
    const auto role = [&](const QString& name) { return name.isEmpty() ? -1 : roles.key(name.toUtf8(), -1); };
    const int continuation_role = role(QStringLiteral("continuation"));
    const int text_role = role(m_content_role), left_role = role(m_left_role), right_role = role(m_right_role), category_role = role(m_category_role);
    for (int i = 0; m_source && i < CAPTURE_ROWS && captured < CAPTURE_CHARS && snapshot->next_row >= snapshot->first_row; ++i) {
        const auto index = m_source->index(snapshot->next_row--, 0);
        const auto original = m_source->data(index, text_role).toString();
        auto text = original.left(SOURCE_ROW_CHARS);
        if (text.size() < original.size()) { text += tr("\n[Long output line omitted beyond viewer limit.]"); snapshot->truncated = true; }
        if (captured + text.size() > CAPTURE_CHARS && !input.isEmpty()) { ++snapshot->next_row; break; }
        if (snapshot->source_chars + text.size() > SOURCE_CHARS) { snapshot->truncated = true; snapshot->next_row = -1; break; }
        captured += text.size(); snapshot->source_chars += text.size();
        input.append({std::move(text), left_role < 0 ? QString{} : m_source->data(index, left_role).toString().left(128),
            right_role < 0 ? QString{} : m_source->data(index, right_role).toString().left(128),
            category_role < 0 ? -1 : m_source->data(index, category_role).toInt(),
            continuation_role >= 0 && m_source->data(index, continuation_role).toBool()});
    }
    const bool final = snapshot->next_row < snapshot->first_row || !m_source;
    const auto shared_state = m_shared;
    const QPointer<MonospaceOutputModel> observer{this};
    const auto accepted = SubmitOutput(m_services, [snapshot, input = std::move(input), final] {
        if (snapshot->cancelled) return false;
        for (const auto& source : input) {
            std::optional<QTextDocument> document; // Only rich text needs a document.
            QString plain = source.text;
            if (snapshot->rich) { document.emplace(); document->setHtml(source.text); plain = document->toPlainText(); }
            QVector<Row> chunks;
            int start{0};
            do {
                int end = std::min(start + ROW_CHARS, int(plain.size()));
                const auto newline = plain.indexOf(QLatin1Char('\n'), start);
                if (newline >= 0 && newline < end) end = newline;
                if (end > start && end < plain.size() && plain[end - 1].isHighSurrogate() && plain[end].isLowSurrogate()) --end;
                const auto text = plain.mid(start, end - start);
                QString content = snapshot->rich ? FragmentHtml(*document, start, end) : text;
                if (content.size() > SOURCE_ROW_CHARS) { content = text.toHtmlEscaped(); snapshot->truncated = true; }
                const qsizetype bytes = sizeof(Row) + 2 * (content.size() + text.size() + source.left.size() + source.right.size());
                if (snapshot->bytes + bytes > SNAPSHOT_BYTES || snapshot->rows.size() + chunks.size() >= OUTPUT_ROWS) { snapshot->truncated = true; break; }
                snapshot->bytes += bytes;
                chunks.append({std::move(content), text, start == 0 ? source.left : QString{}, start == 0 ? source.right : QString{}, source.category,
                    start == 0 ? source.continuation : plain[start - 1] != QLatin1Char('\n')});
                start = end + (newline == end ? 1 : 0);
                if (start == end && end == plain.size()) break;
            } while (start <= plain.size());
            for (auto it = chunks.crbegin(); it != chunks.crend(); ++it) snapshot->rows.append(*it);
        }
        if (final) {
            std::reverse(snapshot->rows.begin(), snapshot->rows.end());
            if (snapshot->previous) snapshot->diff = Diff::compute(*snapshot->previous, snapshot->rows);
            snapshot->previous.reset();
        }
        return final;
    }, [shared_state, snapshot, observer, post = m_services.post](bool done) {
        if (snapshot->cancelled) { snapshot->previous.reset(); return; }
        if (done) shared_state->publish({snapshot->generation, snapshot->base_version, snapshot->diff, std::make_shared<const Rows>(std::move(snapshot->rows)), snapshot->truncated, {}});
        else {
            const auto next = [observer, generation = snapshot->generation] {
                if (observer && observer->m_snapshot && observer->m_snapshot->generation == generation)
                    observer->captureNext(observer->m_snapshot);
            };
            post(next);
        }
    }, [shared_state, snapshot](std::exception_ptr) { snapshot->previous.reset(); shared_state->publish({snapshot->generation, 0, {}, {}, false, tr("Output could not be prepared.")}); });
    if (!accepted) { m_busy = false; m_error = tr("Output could not be shown."); Q_EMIT changed(); }
}

void MonospaceOutputModel::publish()
{
    // Take one update kind per GUI turn. Unprocessed large values stay
    // shared state-owned across reentrant Qt signals and are tracked by the services.
    const auto shared_state = m_shared;
    std::optional<SharedState::UpdateRecord> update_record;
    std::optional<SharedState::SearchUpdate> result;
    std::optional<SharedState::CopyUpdate> copy;
    {
        std::lock_guard lock{shared_state->mutex}; shared_state->notice = false;
        if (shared_state->update_record) update_record = std::exchange(shared_state->update_record, {});
        else if (shared_state->search) result = std::exchange(shared_state->search, {});
        else copy = std::exchange(shared_state->copy, {});
    }
    if (m_closed || !m_active) {
        if (update_record) shared_state->dispose(std::move(update_record->rows));
        if (result) shared_state->dispose(std::move(result->matches));
        if (copy) shared_state->dispose(std::move(copy->text));
        return;
    }
    const QPointer<MonospaceOutputModel> observer{this};
    if (update_record) {
        if (update_record->generation != m_generation) dispose(std::move(update_record->rows));
        else {
            m_busy = false; m_error = update_record->error; m_truncated = update_record->truncated;
            if (m_snapshot && m_snapshot->generation == update_record->generation) m_snapshot.reset();
            if (update_record->rows) {
                const bool diff_valid = update_record->base_version == m_rows_version && bool(m_rows) &&
                    m_visible_start == 0 && m_visible_count == static_cast<int>(m_rows->size());
                const auto diff = diff_valid ? update_record->diff : Diff{};
                bool rows_changed{true};
                bool count_changed{true};
                switch (diff.kind) {
                case Diff::Kind::Unchanged:
                    dispose(std::move(update_record->rows));
                    rows_changed = false;
                    count_changed = false;
                    break;
                case Diff::Kind::Append:
                    beginInsertRows({}, diff.start, diff.start + diff.count - 1);
                    if (!observer) { shared_state->dispose(std::move(update_record->rows)); return; }
                    if (m_closed) { endInsertRows(); shared_state->dispose(std::move(update_record->rows)); return; }
                    dispose(std::exchange(m_rows, std::move(update_record->rows)));
                    m_visible_start = 0; m_visible_count = static_cast<int>(m_rows->size()); ++m_rows_version;
                    endInsertRows();
                    if (!observer || m_closed) return;
                    break;
                case Diff::Kind::RemoveTail:
                    beginRemoveRows({}, diff.start, diff.start + diff.count - 1);
                    if (!observer) { shared_state->dispose(std::move(update_record->rows)); return; }
                    if (m_closed) { endRemoveRows(); shared_state->dispose(std::move(update_record->rows)); return; }
                    dispose(std::exchange(m_rows, std::move(update_record->rows)));
                    m_visible_start = 0; m_visible_count = static_cast<int>(m_rows->size()); ++m_rows_version;
                    endRemoveRows();
                    if (!observer || m_closed) return;
                    break;
                case Diff::Kind::ChangeRange:
                    dispose(std::exchange(m_rows, std::move(update_record->rows)));
                    m_visible_start = 0; m_visible_count = static_cast<int>(m_rows->size()); ++m_rows_version;
                    count_changed = false;
                    Q_EMIT dataChanged(index(diff.start), index(diff.start + diff.count - 1));
                    if (!observer || m_closed) return;
                    break;
                case Diff::Kind::ShiftAppend: {
                    const int kept = m_visible_count - diff.count;
                    beginRemoveRows({}, 0, diff.count - 1);
                    if (!observer) { shared_state->dispose(std::move(update_record->rows)); return; }
                    if (m_closed) { endRemoveRows(); shared_state->dispose(std::move(update_record->rows)); return; }
                    m_visible_start = diff.count; m_visible_count = kept;
                    endRemoveRows();
                    if (!observer || m_closed || !m_active || update_record->generation != m_generation) {
                        shared_state->dispose(std::move(update_record->rows)); return;
                    }
                    if (diff.extra > 0) {
                        beginInsertRows({}, kept, kept + diff.extra - 1);
                        if (!observer) { shared_state->dispose(std::move(update_record->rows)); return; }
                        if (m_closed) { endInsertRows(); shared_state->dispose(std::move(update_record->rows)); return; }
                        dispose(std::exchange(m_rows, std::move(update_record->rows)));
                        m_visible_start = 0; m_visible_count = static_cast<int>(m_rows->size()); ++m_rows_version;
                        endInsertRows();
                        if (!observer || m_closed) return;
                    } else {
                        dispose(std::exchange(m_rows, std::move(update_record->rows)));
                        m_visible_start = 0; m_visible_count = static_cast<int>(m_rows->size()); ++m_rows_version;
                    }
                    break;
                }
                case Diff::Kind::EditAndAppend: {
                    const int old_n = m_visible_count;
                    beginInsertRows({}, old_n, old_n + diff.extra - 1);
                    if (!observer) { shared_state->dispose(std::move(update_record->rows)); return; }
                    if (m_closed) { endInsertRows(); shared_state->dispose(std::move(update_record->rows)); return; }
                    dispose(std::exchange(m_rows, std::move(update_record->rows)));
                    m_visible_start = 0; m_visible_count = static_cast<int>(m_rows->size()); ++m_rows_version;
                    endInsertRows();
                    if (!observer || m_closed || !m_active || update_record->generation != m_generation) return;
                    if (diff.count > 0) Q_EMIT dataChanged(index(diff.start), index(diff.start + diff.count - 1));
                    if (!observer || m_closed) return;
                    break;
                }
                case Diff::Kind::EditAndRemoveTail: {
                    const int new_n = m_visible_count - diff.extra;
                    beginRemoveRows({}, new_n, m_visible_count - 1);
                    if (!observer) { shared_state->dispose(std::move(update_record->rows)); return; }
                    if (m_closed) { endRemoveRows(); shared_state->dispose(std::move(update_record->rows)); return; }
                    dispose(std::exchange(m_rows, std::move(update_record->rows)));
                    m_visible_start = 0; m_visible_count = static_cast<int>(m_rows->size()); ++m_rows_version;
                    endRemoveRows();
                    if (!observer || m_closed || !m_active || update_record->generation != m_generation) return;
                    if (diff.count > 0) Q_EMIT dataChanged(index(diff.start), index(diff.start + diff.count - 1));
                    if (!observer || m_closed) return;
                    break;
                }
                case Diff::Kind::Reset:
                    beginResetModel();
                    if (!observer) { shared_state->dispose(std::move(update_record->rows)); return; }
                    if (m_closed) { endResetModel(); shared_state->dispose(std::move(update_record->rows)); return; }
                    dispose(std::exchange(m_rows, std::move(update_record->rows)));
                    m_visible_start = 0; m_visible_count = static_cast<int>(m_rows->size()); ++m_rows_version;
                    endResetModel();
                    if (!observer || m_closed) return;
                    break;
                }
                if (count_changed) {
                    Q_EMIT countChanged(); if (!observer || m_closed) return;
                }
                if (rows_changed) {
                    search(false); if (!observer || m_closed) return;
                }
            }
            Q_EMIT changed(); if (!observer || m_closed) return;
        }
    }
    if (result) {
        if (result->revision != m_search_revision) dispose(std::move(result->matches));
        else {
            dispose(std::exchange(m_matches, std::move(result->matches)));
            m_search_busy = false; m_search_limited = result->limited;
            m_match_index = searchResultCount() == 0 ? -1 : result->reset || m_match_index < 0 ? 0 : std::min(m_match_index, searchResultCount() - 1);
            Q_EMIT searchChanged(); if (!observer || m_closed) return;
            Q_EMIT currentMatchChanged(); if (!observer || m_closed) return;
        }
    }
    if (copy) {
        const bool copied = copy->generation == m_generation && bool(copy->text) && QGuiApplication::clipboard();
        if (copied) QGuiApplication::clipboard()->setText(*copy->text);
        // Clipboard signals may destroy the view. The local shared state still owns
        // the cleanup transport, so this transfer needs no surviving QObject.
        shared_state->dispose(std::move(copy->text));
        if (!observer || m_closed) return;
        if (!copied) { m_error = tr("Output could not be copied."); Q_EMIT changed(); if (!observer || m_closed) return; }
        Q_EMIT copyFinished(copied); if (!observer || m_closed) return;
    }
    shared_state->retry();
    bool remaining{false};
    { std::lock_guard lock{shared_state->mutex}; remaining = shared_state->update_record || shared_state->search || shared_state->copy; }
    if (remaining) shared_state->wake();
    if (m_waiting_cleanup && shared_state->pending() <= 8) { m_waiting_cleanup = false; refresh(); }
}

void MonospaceOutputModel::setSearchText(const QString& text)
{
    const auto bounded = text.left(256);
    if (m_search_text == bounded) return;
    m_search_text = bounded; search(true); Q_EMIT searchChanged();
}

void MonospaceOutputModel::search(bool reset)
{
    if (m_search) { m_search->cancelled = true; dispose(std::exchange(m_search, {})); }
    ++m_search_revision;
    if (m_closed || !m_active || m_search_text.isEmpty() || !m_rows) {
        dispose(std::exchange(m_matches, {})); m_match_index = -1; m_search_busy = m_search_limited = false;
        Q_EMIT searchChanged(); Q_EMIT currentMatchChanged(); return;
    }
    auto work = std::make_shared<Search>();
    work->revision = m_search_revision; work->text = m_search_text; work->rows = m_rows; work->reset = reset;
    m_search = work; m_search_busy = true;
    stepSearch(work);
}

void MonospaceOutputModel::stepSearch(const std::shared_ptr<Search>& work)
{
    const auto shared_state = m_shared;
    const QPointer<MonospaceOutputModel> observer{this};
    const auto accepted = SubmitOutput(m_services, [work] {
        for (int n = 0; !work->cancelled && n < SEARCH_ROWS && work->row < work->rows->size(); ++n, ++work->row) {
            const auto& text = work->rows->at(work->row).plain;
            int start{0};
            while ((start = text.indexOf(work->text, start, Qt::CaseInsensitive)) >= 0) {
                if (work->matches->size() >= SEARCH_MATCHES) { work->limited = true; return true; }
                work->matches->append({work->row, start, start + int(work->text.size())});
                start += work->text.size();
            }
        }
        return work->row >= work->rows->size();
    }, [shared_state, observer, work, post = m_services.post](bool done) {
        if (work->cancelled) return;
        if (done) shared_state->publishSearch({work->revision, work->matches, work->limited, work->reset});
        else {
            const auto next = [observer, revision = work->revision] {
                if (observer && observer->m_search && observer->m_search->revision == revision)
                    observer->stepSearch(observer->m_search);
            };
            post(next);
        }
    }, [shared_state, work](std::exception_ptr) { shared_state->publishSearch({work->revision, std::make_shared<const Matches>(), true, work->reset}); });
    if (!accepted) { m_search_busy = false; m_search_limited = true; Q_EMIT searchChanged(); }
}

void MonospaceOutputModel::copyAll()
{
    if (m_closed || !m_active || !m_rows) { Q_EMIT copyFinished(false); return; }
    const auto shared_state = m_shared;
    const auto generation = m_generation;
    const auto submitted = SubmitOutput(m_services, [rows = m_rows] {
        QString text;
        for (int row = 0; row < rows->size(); ++row) {
            const auto& value = rows->at(row);
            if (row && !value.continuation) text += QLatin1Char('\n');
            text += value.plain;
        }
        return std::make_shared<const QString>(std::move(text));
    }, [shared_state, generation](std::shared_ptr<const QString> text) { shared_state->publishCopy({generation, std::move(text)}); },
    [shared_state, generation](std::exception_ptr) { shared_state->publishCopy({generation, {}}); });
    if (!submitted) Q_EMIT copyFinished(false);
}

int MonospaceOutputModel::searchResultCount() const { return m_matches ? m_matches->size() : 0; }
int MonospaceOutputModel::currentSearchRow() const { return m_matches && m_match_index >= 0 ? m_matches->at(m_match_index).row : -1; }
int MonospaceOutputModel::currentSearchStart() const { return m_matches && m_match_index >= 0 ? m_matches->at(m_match_index).start : -1; }
int MonospaceOutputModel::currentSearchEnd() const { return m_matches && m_match_index >= 0 ? m_matches->at(m_match_index).end : -1; }
void MonospaceOutputModel::setMatchIndex(int index) { m_match_index = index; Q_EMIT currentMatchChanged(); }
void MonospaceOutputModel::nextSearchResult() { if (searchResultCount()) setMatchIndex((m_match_index + 1) % searchResultCount()); }
void MonospaceOutputModel::previousSearchResult() { if (searchResultCount()) setMatchIndex((m_match_index + searchResultCount() - 1) % searchResultCount()); }
