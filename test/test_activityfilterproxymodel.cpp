// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <QtTest/QtTest>

#include <qml/models/activityfilterproxymodel.h>
#include <key_io.h>
#include <QTimeZone>
#include <map>
#include <set>
#include <qml/asyncjoin.h>
#include <qml/guithread.h>
#include <qml/retainedvalue.h>
#include <test/mocks/manualnodeobservations.h>
#include <test/mocks/manualstartupexecution.h>
#include <test/mocks/mockwallet.h>
#include <test/mocks/walletsession.h>
#include <test/mocks/inputwork.h>
#include <QPersistentModelIndex>
#include <atomic>
#include <thread>
#include <QSemaphore>
#include <qml/models/transactionactivitymodel.h>
#include <qml/models/transaction.h>

#include <QAbstractListModel>
#include <QClipboard>
#include <QDateTime>
#include <QFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QUrl>

#include <ctime>

namespace activityfiltertest {
struct ActivityRow {
    QString address;
    QString amount;
    QString date;
    int depth{0};
    QString label;
    int status{Transaction::Confirmed};
    int type{Transaction::Other};
    qint64 timestamp{0};
    QString txid;
    bool pending_request{false};
    bool has_payment_request{false};
    qlonglong net_amount_sat{0};
};

//! Accepts every path as a new file and writes it in place, so a test sees
//! the proxy and its writer without the destination policy.
activityexport::Files DirectFiles()
{
    activityexport::Files files;
    files.inspect = [](const QString& path) {
        backup::Proposal target; const auto bytes = path.toUtf8(); target.path = {bytes.constData(), size_t(bytes.size())}; return target;
    };
    files.install = [](const backup::Proposal& target, bool, const activityexport::Files::Producer& producer) {
        return producer(target.path) ? backup::WriteResult{} : backup::WriteResult{backup::Error::CoreBackup};
    };
    return files;
}

class TestActivityModel : public QAbstractListModel, public activityview::Source
{
    Q_OBJECT
    Q_INTERFACES(activityview::Source)
public:
    explicit TestActivityModel(std::shared_ptr<walletopening::Session> opening = {})
        : m_executor(opening ? nullptr : std::make_shared<execution::Executor>(execution::Executor::Config{})),
          m_opening(opening ? std::move(opening) : MakeWalletSession(*m_executor, [] {}))
    {
        if (m_executor && !m_opening->start(std::make_shared<StubWallet>())) {
            throw std::logic_error{"Activity fixture wallet could not start"};
        }
    }
    explicit TestActivityModel(ManualNodeObservations& worker)
        : m_opening(MakeWalletSession(worker.executor(), [] {})), m_worker(&worker)
    {
        if (!m_opening->start(std::make_shared<StubWallet>())) {
            throw std::logic_error{"Activity fixture wallet could not start"};
        }
        worker.drain();
    }
    ~TestActivityModel() override
    {
        m_snapshot.reset();
        if (m_worker) {
            m_opening->stop(false, {});
            m_worker->drain();
        }
        if (m_executor) {
            // The proxy may still hold the current snapshot until QObject
            // destruction notifies it that its source has gone away.
            auto drained = JoinThreadAfterDrain([executor = m_executor] { executor->stopAndJoin(); }, qApp, [] {});
            m_opening->stop(false, std::move(drained));
        }
    }
    std::shared_ptr<const activityview::Hold> preparedSnapshot() const override { return m_snapshot; }
    std::shared_ptr<walletopening::Session> opening() const override { return m_opening; }
    bool activityLoading() const override { return false; }
    QString activityError() const override { return {}; }
    activityexport::Files activityFiles() const override
    {
        auto files = m_files;
        if (m_worker) {
            files.utility = export_queue;
            if (!files.value_cleanup) files.value_cleanup = export_work.hold();
        } else if (const auto opening = this->opening()) {
            files.utility = opening->utilityQueue();
            files.value_cleanup = [opening](auto cleanup) { return opening->holdValues(std::move(cleanup)); };
        }
        return files;
    }
    InputWork export_work;
    const std::shared_ptr<execution::SerialQueue> export_queue =
        std::make_shared<execution::SerialQueue>(export_work.worker.executor().makeQueue(execution::Queue::Utility));
    void controlFiles(activityexport::Files files) { m_files = std::move(files); }
    void controlRawTransaction(std::function<QString(const QString&)> read) { m_raw = std::move(read); }
    int activityRowForId(const QString& id) const override {
        if (!m_snapshot) return -1;
        const auto found = m_snapshot->snapshot->source_positions.find(id);
        return found == m_snapshot->snapshot->source_positions.end() ? -1 : found->second;
    }
    QList<QMetaObject::Connection> observeActivity(QObject* receiver, std::function<void()> callback) override {
        return {connect(this, &TestActivityModel::preparedChanged, receiver, std::move(callback))};
    }
Q_SIGNALS:
    void preparedChanged();
public:
    int rowCount(const QModelIndex& parent = QModelIndex()) const override
    {
        return parent.isValid() ? 0 : m_rows.size();
    }

    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size()) return {};

        const ActivityRow& row = m_rows.at(index.row());
        switch (role) {
        case TransactionActivityModel::AddressRole:
            return row.address;
        case TransactionActivityModel::AmountRole:
            return row.amount;
        case TransactionActivityModel::DateTimeRole:
            return row.date;
        case TransactionActivityModel::DepthRole:
            return row.depth;
        case TransactionActivityModel::LabelRole:
            return row.label;
        case TransactionActivityModel::StatusRole:
            return row.status;
        case TransactionActivityModel::TypeRole:
            return row.type;
        case TransactionActivityModel::TimestampRole:
            return row.timestamp;
        case TransactionActivityModel::TxidRole:
            return row.pending_request ? QString{} : row.txid;
        case TransactionActivityModel::IsPendingRequestRole:
            return row.pending_request;
        case TransactionActivityModel::HasPaymentRequestRole:
            return row.pending_request || row.has_payment_request;
        case TransactionActivityModel::IdRole:
            return row.txid.isEmpty() ? row.label : row.txid;
        case TransactionActivityModel::StatusKnownRole:
            return true;
        case TransactionActivityModel::IsPendingRole:
            return row.pending_request || row.status == Transaction::Unconfirmed;
        case TransactionActivityModel::ActivityTypeRole:
            switch (row.type) {
            case Transaction::RecvWithAddress: case Transaction::RecvFromOther: return int(TransactionActivityModel::Receive);
            case Transaction::SendToAddress: case Transaction::SendToOther: return int(TransactionActivityModel::Send);
            case Transaction::SendToSelf: return int(TransactionActivityModel::InternalTransfer);
            case Transaction::Generated: return int(TransactionActivityModel::Mined);
            default: return int(TransactionActivityModel::Other);
            }
        case TransactionActivityModel::ActionsRole: {
            const int direction = row.type == Transaction::RecvWithAddress || row.type == Transaction::RecvFromOther
                ? TransactionActivityModel::ReceiveAction : row.type == Transaction::SendToAddress || row.type == Transaction::SendToOther
                ? TransactionActivityModel::SendAction : TransactionActivityModel::InternalAction;
            return QVariantList{QVariantMap{{"direction", direction}}};
        }
        case TransactionActivityModel::NetAmountSatRole:
            return row.net_amount_sat;
        default:
            return {};
        }
    }

    QHash<int, QByteArray> roleNames() const override
    {
        return {
            {TransactionActivityModel::AddressRole, "address"},
            {TransactionActivityModel::AmountRole, "amount"},
            {TransactionActivityModel::DateTimeRole, "date"},
            {TransactionActivityModel::DepthRole, "depth"},
            {TransactionActivityModel::LabelRole, "label"},
            {TransactionActivityModel::StatusRole, "status"},
            {TransactionActivityModel::TypeRole, "type"},
            {TransactionActivityModel::TimestampRole, "timestamp"},
            {TransactionActivityModel::TxidRole, "txid"},
            {TransactionActivityModel::IsPendingRequestRole, "isPendingRequest"},
            {TransactionActivityModel::HasPaymentRequestRole, "hasPaymentRequest"},
            {TransactionActivityModel::NetAmountSatRole, "netAmountSat"},
        };
    }

    void setRows(QList<ActivityRow> rows)
    {
        beginResetModel();
        m_rows = std::move(rows);
        endResetModel();
        prepare();
    }

    void setAmount(int row, qint64 amount)
    {
        m_rows[row].net_amount_sat = amount;
        Q_EMIT dataChanged(index(row, 0), index(row, 0), {TransactionActivityModel::NetAmountSatRole});
        prepare();
    }

private:
    void prepare() {
        // Fixture setup supplies the same immutable boundary as production;
        // filtering, reductions and CSV still run through the real actor.
        auto anchor = std::make_shared<std::shared_ptr<const activityview::Snapshot>>();
        const auto release = [anchor] { anchor->reset(); };
        auto submitted = m_opening->holdValues(release);
        Q_ASSERT(submitted);
        auto value = std::make_shared<activityview::Snapshot>();
        if (m_snapshot) value->delta_base = m_snapshot->snapshot;
        value->revision = ++m_revision;
        value->raw = m_raw;
        value->statistics_valid = true;
        value->canonical_address = [](const QString& search) {
            auto compact = search; compact.remove(QLatin1Char(' '));
            return IsValidDestination(DecodeDestination(compact.toStdString())) ? compact : search;
        };
        for (int position = 0; position < m_rows.size(); ++position) {
            activityview::Row row;
            for (int role = TransactionActivityModel::AddressRole; role <= TransactionActivityModel::BlocksToMaturityRole; ++role) row[role] = data(index(position, 0), role);
            const auto id = row.value(TransactionActivityModel::IdRole).toString();
            value->source_positions.emplace(id, position);
            const auto previous = m_snapshot ? m_snapshot->snapshot->rows.find(id) : value->rows.end();
            const bool changed = !m_snapshot || previous == m_snapshot->snapshot->rows.end() || *previous->second != row;
            const auto prepared = changed ? std::make_shared<const activityview::Row>(std::move(row)) : previous->second;
            value->rows.emplace(id, prepared);
            if (changed) value->changed_ids.push_back(id);
            const bool request = prepared->value(TransactionActivityModel::IsPendingRequestRole).toBool();
            const auto amount = prepared->value(TransactionActivityModel::NetAmountSatRole).toLongLong();
            value->tree = activityview::Insert(value->tree, id, prepared,
                {request ? 0 : 1, request ? 1 : 0, !request && prepared->value(TransactionActivityModel::IsPendingRole).toBool() ? amount : 0, amount < 0 ? -amount : amount});
        }
        if (m_snapshot) for (const auto& [id, row] : m_snapshot->snapshot->rows) {
            Q_UNUSED(row); if (!value->rows.contains(id)) value->changed_ids.push_back(id);
        }
        *anchor = value;
        auto hold = std::make_shared<activityview::Hold>(); hold->snapshot = std::move(value);
        hold->hold_guard = std::move(submitted); m_snapshot = std::move(hold);
        Q_EMIT preparedChanged();
    }
    std::shared_ptr<execution::Executor> m_executor;
    std::shared_ptr<walletopening::Session> m_opening;
    ManualNodeObservations* m_worker{nullptr};
    std::shared_ptr<const activityview::Hold> m_snapshot;
    QList<ActivityRow> m_rows;
    quint64 m_revision{0};
    activityexport::Files m_files{DirectFiles()};
    std::function<QString(const QString&)> m_raw;
};

qint64 TimestampForLocalDate(const QDate& date)
{
    return QDateTime(date, QTime(12, 0)).toSecsSinceEpoch();
}

void TzSet()
{
#ifdef Q_OS_WIN
    _tzset();
#else
    tzset();
#endif
}

ActivityRow MakeRow(QString label, int type, qint64 timestamp, QString txid = {}, QString address = {})
{
    return ActivityRow{
        .address = address.isEmpty() ? QStringLiteral("bc1q%1").arg(label.toLower()) : address,
        .amount = QStringLiteral("BTC"),
        .date = QStringLiteral("date"),
        .label = std::move(label),
        .status = Transaction::Confirmed,
        .type = type,
        .timestamp = timestamp,
        .txid = txid,
        .net_amount_sat = 100'000,
    };
}

// Waits for completion, not a deadline: a loaded CI runner can take more
// than a few seconds to filter thousands of rows on real executors.
bool WaitForProxy(const ActivityFilterProxyModel& proxy) { return QTest::qWaitFor([&proxy] { return !proxy.busy(); }, 30'000) && proxy.error().isEmpty(); }
bool Export(ActivityFilterProxyModel& proxy, const QString& path) {
    if (!WaitForProxy(proxy)) return false;
    const auto export_id = proxy.requestExportCsv(path); if (!export_id) return false;
    return QTest::qWaitFor([&proxy] { return !proxy.exportBusy(); }, 5000) && proxy.exportError().isEmpty();
}
bool ContainsLabel(const ActivityFilterProxyModel& proxy, const QString& label)
{
    for (int row = 0; row < proxy.rowCount(); ++row) {
        if (proxy.index(row, 0).data(TransactionActivityModel::LabelRole).toString() == label) {
            return true;
        }
    }
    return false;
}
} // namespace activityfiltertest

using activityfiltertest::ActivityRow;
using activityfiltertest::ContainsLabel;
using activityfiltertest::Export;
using activityfiltertest::MakeRow;
using activityfiltertest::TestActivityModel;
using activityfiltertest::TimestampForLocalDate;
using activityfiltertest::TzSet;
using activityfiltertest::WaitForProxy;

class ActivityFilterProxyModelTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void cleanup()
    {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        bool drained{false};
        WaitForThreadJoins(this, [&] { drained = true; });
        QTRY_VERIFY_WITH_TIMEOUT(drained, 5000);
    }
    void persistentValuesShareUnchangedPathsAndPreserveIndependentSnapshots();
    void incrementalSourceChangeVisitsOnlyExactChangedRows();
    void staleDeltaBaseFallsBackWithoutLosingOriginalRows();
    void relativeDateRefreshUsesManualClockAndRejectsYesterdayBeforePublish();
    void automaticDateTimerMovesTodayPastMidnightWithoutAnotherEdit();
    void localeWeekAndClockFormatUseOneCapturedPolicy();
    void skippedCivilDayDoesNotExcludeValidInclusiveEnd_data();
    void skippedCivilDayDoesNotExcludeValidInclusiveEnd();
    void groupedAddressSearchPreservesOrdinaryNoteWhitespace();
    void clearDateLeavesSearchTypesAndAmountsUntouched();
    void terminalExportReceiptSurvivesReentrantObserverDeletionAndSuccessorAdmission();
    void csvConstructorReservationCanRetireItsOriginalProxy();
    void csvOwnershipRefusalPublishesItsOriginalFailure();
    void chooserCaptureKeepsTheOriginalSnapshotAndUnitAcrossLiveChanges();
    void oldChooserCompletionCannotRetargetANewSourceOrCancelItsSuccessor();
    void disjointFilterSwitchInterleavesTopRowsWithoutDrainingToZero();
    void chooserCaptureDoesNotKeepActionAdmissionOpenAfterRootClosure();
    void cancellingAnOldChooserCannotOverwriteAReentrantNewerSource();
    void heldPatchRetirementKeepsOwnerCleanupReservedAfterObserverLoss();
    void sourceDestructionRetiresCachedSnapshot();
    void reentrantSourceSwitchPreservesModelTransactions();
    void manualPublicationAndStaleFilterDecisions();
    void exportWritesItsCapturedRowsAndEndsWithItsProxy();
    void nativeExportLeavesGuiResponsiveAndReportsFailure();
    void persistentTreePreservesRanksAcrossRotationsAndRemoval();
    void searchMatchesLabelAddressAndTxid();
    void filtersByDateBuckets();
    void filtersByCustomDateRange();
    void customRangeHandlesDstGapDayBoundaries();
    void rejectsInvalidCustomRange();
    void appliesCustomRangeWithOneNotification();
    void filtersByTypeBucketsAndKeepsPendingRequestsExclusive();
    void paymentRequestFilterIncludesAssociatedTransactions();
    void filtersByMinimumAmount();
    void combinesTypeSelections();
    void filtersByInclusiveAmountRange();
    void refiltersWhenSourceAmountChanges();
    void availableMaximumUsesUnfilteredTransactionsAndUpdates();
    void sortsByTimestampDescending();
    void exportsCurrentFilteredRowsToCsv();
    void exportsCsvUsingDisplayUnit();
    void exportsCsvEscapesSignedRowsAndHandlesFailures();
    void exportsCsvNeutralizesFormulaInjection();
};

void ActivityFilterProxyModelTests::persistentValuesShareUnchangedPathsAndPreserveIndependentSnapshots()
{
    activityview::Map<int> values;
    std::map<QString, int> expected;
    for (int i{0}; i < 1024; ++i) { const auto id = QString::number((i * 67) % 1024).rightJustified(5, u'0'); values.emplace(id, i); expected.emplace(id, i); }
    const auto original = values;
    std::set<const void*> old_nodes;
    const auto collect = [](const activityview::Map<int>::Tree& root, std::set<const void*>& result) {
        std::vector<activityview::Map<int>::Tree> pending{root};
        while (!pending.empty()) {
            const auto node = pending.back(); pending.pop_back();
            if (!node) continue;
            result.insert(node.get()); pending.push_back(node->left); pending.push_back(node->right);
        }
    };
    collect(original.storage(), old_nodes);
    values.insert_or_assign("00500", -17); expected.insert_or_assign("00500", -17);
    std::set<const void*> changed_nodes; collect(values.storage(), changed_nodes);
    size_t allocated{0}; for (const auto* node : changed_nodes) if (!old_nodes.contains(node)) ++allocated;
    QVERIFY(allocated <= size_t{32}); QVERIFY(original.at("00500") != -17); QCOMPARE(values.at("00500"), -17);
    for (int i{0}; i < 1024; i += 3) { const auto id = QString::number(i).rightJustified(5, u'0'); QCOMPARE(values.erase(id), expected.erase(id)); }
    auto cursor = values.begin();
    for (const auto& [id, value] : expected) { QVERIFY(cursor != values.end()); QCOMPARE(cursor->first, id); QCOMPARE(cursor->second, value); ++cursor; }
    QVERIFY(cursor == values.end()); QCOMPARE(original.size(), size_t{1024});
    values.clear(); QVERIFY(values.empty()); QVERIFY(original.contains("00500"));
}
void ActivityFilterProxyModelTests::incrementalSourceChangeVisitsOnlyExactChangedRows()
{
    TestActivityModel source; QList<ActivityRow> rows;
    for (int i{0}; i < 2048; ++i) { auto row = MakeRow(QString::number(i), Transaction::RecvWithAddress, i + 1, QString::number(i)); row.net_amount_sat = i + 1; rows.append(row); }
    source.setRows(rows); ActivityFilterProxyModel proxy; proxy.setSourceModel(&source); QVERIFY(WaitForProxy(proxy));
    const auto retained = QPersistentModelIndex(proxy.index(2047)); const auto id = retained.data(TransactionActivityModel::IdRole).toString();
    source.setAmount(1000, 99'999); QVERIFY(WaitForProxy(proxy));
    const auto work = proxy.lastWork(); QVERIFY(work.delta); QCOMPARE(work.examined, size_t{1}); QCOMPARE(work.prepared, size_t{1}); QCOMPARE(work.patches, size_t{1}); QVERIFY(work.largestTurn <= size_t{128});
    QCOMPARE(proxy.availableMaxAmount(), CAmount{99'999}); QCOMPARE(proxy.rowCount(), 2048); QVERIFY(retained.isValid()); QCOMPARE(retained.data(TransactionActivityModel::IdRole).toString(), id);
    rows.removeAt(0); source.setRows(rows); QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 2047); QVERIFY(proxy.lastWork().delta); QCOMPARE(proxy.lastWork().examined, size_t{2}); // removed original + reverted edited row
}
void ActivityFilterProxyModelTests::staleDeltaBaseFallsBackWithoutLosingOriginalRows()
{
    ManualNodeObservations env;
    TestActivityModel source{env}; source.setRows({MakeRow("Alpha", Transaction::RecvWithAddress, 10, "a"), MakeRow("Beta", Transaction::RecvWithAddress, 20, "b")});
    ActivityFilterProxyModel::Services services; services.automaticDateRefresh = false; services.post = env.post();
    ActivityFilterProxyModel proxy{services}; proxy.setSourceModel(&source); QCoreApplication::processEvents(); env.drain(); env.publishAll(); QCoreApplication::processEvents(); QVERIFY(!proxy.busy());
    source.setAmount(0, 111); QCoreApplication::processEvents(); env.drain(); // first changed frame's GUI publication held
    source.setAmount(1, 222); env.publishAll(); QCoreApplication::processEvents(); env.drain(); env.publishAll(); QCoreApplication::processEvents();
    QVERIFY(!proxy.busy()); QCOMPARE(proxy.rowCount(), 2); QVERIFY(!proxy.lastWork().delta); QCOMPARE(proxy.lastWork().examined, size_t{2});
    QCOMPARE(proxy.index(0).data(TransactionActivityModel::NetAmountSatRole).toLongLong(), 222); QCOMPARE(proxy.index(1).data(TransactionActivityModel::NetAmountSatRole).toLongLong(), 111);
    proxy.close(); env.drain(); env.publishAll();
}
void ActivityFilterProxyModelTests::relativeDateRefreshUsesManualClockAndRejectsYesterdayBeforePublish()
{
    const QTimeZone zone{QByteArrayLiteral("UTC")}; QDate today{2026, 1, 1};
    ManualNodeObservations env;
    TestActivityModel source{env}; source.setRows({MakeRow("Yesterday", Transaction::RecvWithAddress, QDateTime(today, QTime{12, 0}, zone).toSecsSinceEpoch(), "a"), MakeRow("Successor", Transaction::RecvWithAddress, QDateTime(today.addDays(1), QTime{12, 0}, zone).toSecsSinceEpoch(), "b")});
    int writes{0}; ActivityFilterProxyModel::Services services; services.write = [&](const auto& request) { ++writes; return ActivityFilterProxyModel::CsvResult{true, request.path, {}}; }; services.automaticDateRefresh = false; services.today = [&] { return today; }; services.timezone = [zone] { return QTimeZone{zone}; }; services.post = env.post();
    ActivityFilterProxyModel proxy{services}; proxy.setSourceModel(&source); proxy.setDateFilter(ActivityFilterProxyModel::Today); QCoreApplication::processEvents(); env.drain();
    today = today.addDays(1); env.publishAll(); QCoreApplication::processEvents(); QCOMPARE(proxy.rowCount(), 0); // stale day never publishes
    env.drain(); env.publishAll(); QCoreApplication::processEvents(); QVERIFY(!proxy.busy()); QCOMPARE(proxy.rowCount(), 1); QCOMPARE(proxy.index(0).data(TransactionActivityModel::LabelRole).toString(), QStringLiteral("Successor"));
    today = today.addDays(1); QCOMPARE(proxy.requestExportCsv(QStringLiteral("unadmitted.csv")), quint64{0}); QVERIFY(proxy.busy());
    proxy.setDateFilter(ActivityFilterProxyModel::Today); QCoreApplication::processEvents(); env.drain(); env.publishAll(); QCoreApplication::processEvents(); QCOMPARE(proxy.rowCount(), 0); QCOMPARE(writes, 0);
    proxy.close(); env.drain(); env.publishAll();
}
// #1099: the real date timer, not a filter edit, moves an open Today filter past local midnight.
void ActivityFilterProxyModelTests::automaticDateTimerMovesTodayPastMidnightWithoutAnotherEdit()
{
    const QTimeZone zone{QByteArrayLiteral("UTC")}; QDate today{2026, 10, 16};
    TestActivityModel source; source.setRows({MakeRow("Before midnight", Transaction::RecvWithAddress, QDateTime(today, QTime{23, 55}, zone).toSecsSinceEpoch(), "a"), MakeRow("After midnight", Transaction::RecvWithAddress, QDateTime(today.addDays(1), QTime{0, 5}, zone).toSecsSinceEpoch(), "b")});
    ActivityFilterProxyModel::Services services; services.today = [&] { return today; }; services.timezone = [zone] { return QTimeZone{zone}; };
    QVERIFY(services.automaticDateRefresh);
    ActivityFilterProxyModel proxy{services}; proxy.setSourceModel(&source); proxy.setDateFilter(ActivityFilterProxyModel::Today); QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1); QVERIFY(ContainsLabel(proxy, "Before midnight"));
    today = today.addDays(1); // The clock crosses midnight; no search, filter or source change follows.
    QTRY_VERIFY_WITH_TIMEOUT(!proxy.busy() && ContainsLabel(proxy, "After midnight"), 5000);
    QCOMPARE(proxy.rowCount(), 1); QVERIFY(!ContainsLabel(proxy, "Before midnight")); QCOMPARE(proxy.dateFilter(), ActivityFilterProxyModel::Today);
}
void ActivityFilterProxyModelTests::localeWeekAndClockFormatUseOneCapturedPolicy()
{
    const QDate sunday{2026, 11, 15}; const QTimeZone zone{QByteArrayLiteral("UTC")};
    TestActivityModel source; source.setRows({MakeRow("Sunday", Transaction::RecvWithAddress, QDateTime(sunday, QTime{18, 30}, zone).toSecsSinceEpoch(), "a"), MakeRow("Saturday", Transaction::RecvWithAddress, QDateTime(sunday.addDays(-1), QTime{18, 30}, zone).toSecsSinceEpoch(), "b")});
    ActivityFilterProxyModel::Services services; services.automaticDateRefresh = false; services.today = [sunday] { return sunday; }; services.locale = [] { return QLocale{QLocale::English, QLocale::UnitedStates}; }; services.timezone = [zone] { return QTimeZone{zone}; };
    ActivityFilterProxyModel us{services}; us.setSourceModel(&source); us.setDateFilter(ActivityFilterProxyModel::ThisWeek); QVERIFY(WaitForProxy(us)); QCOMPARE(us.rowCount(), 1);
    services.locale = [] { return QLocale{QLocale::English, QLocale::UnitedKingdom}; };
    ActivityFilterProxyModel uk{services}; uk.setSourceModel(&source); uk.setDateFilter(ActivityFilterProxyModel::ThisWeek); uk.setGroupBy(ActivityFilterProxyModel::Day); QVERIFY(WaitForProxy(uk)); QCOMPARE(uk.rowCount(), 2);
    const auto expected = QLocale{QLocale::English, QLocale::UnitedKingdom}.toString(QTime{18, 30}, QLocale::ShortFormat);
    QCOMPARE(uk.index(0).data(ActivityFilterProxyModel::DateTimeLabelRole).toString(), expected);
}
void ActivityFilterProxyModelTests::skippedCivilDayDoesNotExcludeValidInclusiveEnd_data()
{
    QTest::addColumn<QDate>("selected");
    QTest::newRow("ordinary-successor-control") << QDate{2011, 12, 31};
    QTest::newRow("original-skipped-next-civil-day") << QDate{2011, 12, 29};
}
void ActivityFilterProxyModelTests::skippedCivilDayDoesNotExcludeValidInclusiveEnd()
{
    QFETCH(QDate, selected);
    const QByteArray previous = qgetenv("TZ"); qputenv("TZ", "Pacific/Apia"); TzSet();
    const auto restore = qScopeGuard([&] { if (previous.isEmpty()) qunsetenv("TZ"); else qputenv("TZ", previous); TzSet(); });
    const QTimeZone apia{QByteArrayLiteral("Pacific/Apia")}; QVERIFY(apia.isValid());
    TestActivityModel source; source.setRows({MakeRow("Inclusive", Transaction::RecvWithAddress, QDateTime(QDate{2011, 12, 29}, QTime{12, 0}, apia).toSecsSinceEpoch(), "a"), MakeRow("Successor", Transaction::RecvWithAddress, QDateTime(QDate{2011, 12, 31}, QTime{0, 0}, apia).toSecsSinceEpoch(), "b")});
    ActivityFilterProxyModel proxy; proxy.setSourceModel(&source);
    const auto day = selected.toString(Qt::ISODate); QVERIFY(proxy.applyCustomRange(day, day)); QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1); const QString expected = selected.day() == 29 ? QStringLiteral("Inclusive") : QStringLiteral("Successor");
    QCOMPARE(proxy.index(0).data(TransactionActivityModel::LabelRole).toString(), expected);
    QTemporaryDir directory; QVERIFY(directory.isValid()); const auto path = directory.filePath("civil-date.csv"); QVERIFY(Export(proxy, path));
    QFile file{path}; QVERIFY(file.open(QIODevice::ReadOnly)); const auto csv = file.readAll(); QVERIFY(csv.contains(expected.toUtf8()));
    QVERIFY(!csv.contains(selected.day() == 29 ? QByteArray{"Successor"} : QByteArray{"Inclusive"}));
}
void ActivityFilterProxyModelTests::groupedAddressSearchPreservesOrdinaryNoteWhitespace()
{
    const QString address{QStringLiteral("mfcEyFDJECfxJf4rnRggoDTfJHUk1e256R")};
    auto payment = MakeRow("Ordinary  spaced note", Transaction::RecvWithAddress, 1, "a"); payment.address = address;
    TestActivityModel source; source.setRows({payment}); ActivityFilterProxyModel proxy; proxy.setSourceModel(&source);
    proxy.setSearchText("mfcEyF DJECfx Jf4rnR ggoDTf JHUk1e 256R"); QVERIFY(WaitForProxy(proxy)); QCOMPARE(proxy.rowCount(), 1);
    proxy.setSearchText("Ordinary spaced note"); QVERIFY(WaitForProxy(proxy)); QCOMPARE(proxy.rowCount(), 0);
    proxy.setSearchText("Ordinary  spaced note"); QVERIFY(WaitForProxy(proxy)); QCOMPARE(proxy.rowCount(), 1);
}
void ActivityFilterProxyModelTests::clearDateLeavesSearchTypesAndAmountsUntouched()
{
    ActivityFilterProxyModel proxy; proxy.setSearchText("original"); proxy.setTypeFilter(ActivityFilterProxyModel::Received); QVERIFY(proxy.setAmountRange(10, 20)); QVERIFY(proxy.applyCustomRange("2026-01-01", "2026-01-03"));
    QSignalSpy dates{&proxy, &ActivityFilterProxyModel::dateFilterChanged}; proxy.clearDateFilter();
    QCOMPARE(proxy.dateFilter(), ActivityFilterProxyModel::DateAll); QCOMPARE(proxy.searchText(), QStringLiteral("original")); QCOMPARE(proxy.typeFilter(), ActivityFilterProxyModel::Received); QCOMPARE(proxy.minAmount(), CAmount{10}); QCOMPARE(proxy.maxAmount(), CAmount{20}); QCOMPARE(dates.count(), 1); proxy.clearDateFilter(); QCOMPARE(dates.count(), 1);
}

void ActivityFilterProxyModelTests::terminalExportReceiptSurvivesReentrantObserverDeletionAndSuccessorAdmission()
{
    ManualNodeObservations env; int effects{0}, outcomes{0}; TestActivityModel source{env};
    source.setRows({MakeRow("Original", Transaction::RecvWithAddress, 1, "original")});
    activityexport::Files files;
    files.inspect = [](const QString& path) { return backup::Proposal{path.toStdString(), {}, false, false, backup::Error::None}; };
    files.install = [&](const auto&, bool, const auto& producer) { ++effects; return backup::WriteResult{producer("staged.csv") ? backup::Error::None : backup::Error::CoreBackup}; };
    files.outcome = [&](const auto&) { ++outcomes; }; source.controlFiles(std::move(files));
    ActivityFilterProxyModel::Services services; services.post = env.post(); services.automaticDateRefresh = false;
    services.write = [](const auto& request) { return ActivityFilterProxyModel::CsvResult{true, request.path, {}}; };
    ActivityFilterProxyModel proxy{services}; proxy.setSourceModel(&source); QCoreApplication::processEvents(); source.export_work.worker.drain(); env.drain(); env.publishAll(); QCoreApplication::processEvents(); QVERIFY(!proxy.busy());
    quint64 successor{0}; bool replaced{false};
    connect(&proxy, &ActivityFilterProxyModel::exportChanged, &proxy, [&] {
        if (replaced || !proxy.exportResult().present) return;
        replaced = true; delete proxy.exportOperation();
        successor = proxy.requestExportCsv(QStringLiteral("successor.csv"));
    });
    std::vector<std::pair<quint64, QString>> terminal;
    connect(&proxy, &ActivityFilterProxyModel::exportFinished, &proxy, [&](quint64 export_id, bool saved, const QString& path, const QString& error) {
        QVERIFY(saved); QVERIFY(error.isEmpty()); terminal.emplace_back(export_id, path);
    });
    const auto original = proxy.requestExportCsv(QStringLiteral("original.csv")); QVERIFY(original);
    source.export_work.worker.drain(); env.drain(); env.publishAll(); QVERIFY(replaced); QVERIFY(successor > original); QCOMPARE(terminal.size(), size_t{1});
    QCOMPARE(terminal.front().first, original); QCOMPARE(terminal.front().second, QStringLiteral("original.csv"));
    QCOMPARE(proxy.exportResult().finalPath, QStringLiteral("original.csv"));
    source.export_work.worker.drain(); env.drain(); env.publishAll(); QCOMPARE(terminal.size(), size_t{2}); QCOMPARE(terminal.back().first, successor); QCOMPARE(terminal.back().second, QStringLiteral("successor.csv"));
    QCOMPARE(effects, 2); QCOMPARE(outcomes, 2); QCOMPARE(proxy.exportResult().finalPath, QStringLiteral("successor.csv"));
    proxy.close(); source.export_work.worker.drain(); env.drain(); env.publishAll();
}

void ActivityFilterProxyModelTests::csvConstructorReservationCanRetireItsOriginalProxy()
{
    ManualNodeObservations env;
    TestActivityModel source{env}; source.setRows({MakeRow("Original", Transaction::RecvWithAddress, 1, "original")});
    int effects{0}; activityexport::Files files;
    files.inspect = [&](const QString& path) { ++effects; return backup::Proposal{path.toStdString(), {}, false, false, backup::Error::None}; };
    files.install = [&](const auto&, bool, const auto&) { ++effects; return backup::WriteResult{}; };
    ActivityFilterProxyModel::Services services; services.post = env.post(); services.automaticDateRefresh = false;
    auto proxy = std::make_unique<ActivityFilterProxyModel>(services); proxy->setSourceModel(&source);
    QCoreApplication::processEvents(); env.drain(); env.publishAll(); QCoreApplication::processEvents(); env.drain(); env.publishAll(); QVERIFY(!proxy->busy());
    const QPointer<ActivityFilterProxyModel> original{proxy.get()};
    int reservations{0};
    files.value_cleanup = [&](auto cleanup) -> std::shared_ptr<void> { ++reservations; proxy.reset(); return source.export_work.hold()(std::move(cleanup)); };
    source.controlFiles(std::move(files));
    QCOMPARE(original->requestExportCsv(QStringLiteral("retired-constructor.csv")), quint64{0});
    QVERIFY(!original); QVERIFY(!proxy); QCOMPARE(reservations, 1);
    source.export_work.worker.drain();
    env.drain(); env.publishAll(); QCOMPARE(effects, 0); QVERIFY(env.turnsIdle() && env.publicationsIdle());
}

void ActivityFilterProxyModelTests::csvOwnershipRefusalPublishesItsOriginalFailure()
{
    ManualNodeObservations env;
    TestActivityModel source{env}; source.setRows({MakeRow("Original", Transaction::RecvWithAddress, 1, "original")});
    int effects{0}; activityexport::Files files;
    files.inspect = [&](const QString& path) { ++effects; return backup::Proposal{path.toStdString(), {}, false, false, backup::Error::None}; };
    files.install = [&](const auto&, bool, const auto&) { ++effects; return backup::WriteResult{}; };
    ActivityFilterProxyModel::Services services; services.post = env.post(); services.automaticDateRefresh = false;
    ActivityFilterProxyModel proxy{services}; proxy.setSourceModel(&source);
    QCoreApplication::processEvents(); env.drain(); env.publishAll(); QCoreApplication::processEvents(); env.drain(); env.publishAll(); QVERIFY(!proxy.busy());
    QSignalSpy terminal{&proxy, &ActivityFilterProxyModel::exportFinished};
    int reservations{0};
    files.value_cleanup = [&](auto) -> std::shared_ptr<void> { ++reservations; return {}; };
    source.controlFiles(std::move(files));
    QCOMPARE(proxy.requestExportCsv(QStringLiteral("refused-constructor.csv")), quint64{0});
    QCOMPARE(reservations, 1); QCOMPARE(effects, 0); QCOMPARE(terminal.count(), 1);
    QVERIFY(proxy.exportOperation()); QVERIFY(proxy.exportResult().present); QVERIFY(!proxy.exportResult().saved);
    QVERIFY(!proxy.exportResult().errorText.isEmpty()); QCOMPARE(proxy.exportResult().errorText, proxy.exportOperation()->error());
    QCOMPARE(proxy.exportResult().operationId, proxy.exportOperation()->operationId()); QVERIFY(!proxy.exportResult().snapshotVersion.isEmpty());
    proxy.close(); env.drain(); env.publishAll(); QCOMPARE(effects, 0); QVERIFY(env.turnsIdle() && env.publicationsIdle());
}

void ActivityFilterProxyModelTests::chooserCaptureKeepsTheOriginalSnapshotAndUnitAcrossLiveChanges()
{
    using execution::Queue;
    ManualNodeObservations gui;
    ManualStartupExecution worker;
    const auto core = std::make_shared<execution::SerialQueue>(worker.executor().makeQueue(Queue::Core));
    const auto utility = std::make_shared<execution::SerialQueue>(worker.executor().makeQueue(Queue::Utility));
    auto opening = std::make_shared<walletopening::Session>(
        std::make_shared<std::atomic_bool>(false), [] {}, walletopening::Session::Preferences{},
        std::chrono::steady_clock::now, nullptr, walletopening::NativeEvents{},
        walletopening::Session::Queues{utility, [core](auto done) {
            core->close();
            core->whenDrained(std::move(done));
        }, core, utility});
    bool stopped{false};
    const auto stop = qScopeGuard([&] {
        opening->stop(false, [&] { stopped = true; });
        worker.drain();
        gui.publishAll();
        QVERIFY(stopped);
        QVERIFY(worker.quiescent());
    });
    QVERIFY(opening->start(std::make_shared<StubWallet>()));
    worker.drain();
    TestActivityModel source{opening};
    const QString txid(64, QLatin1Char{'a'});
    source.controlRawTransaction([txid](const QString& requested) {
        return requested == txid ? QStringLiteral("0123456789abcdef") : QString{};
    });
    source.setRows({MakeRow("Original", Transaction::RecvWithAddress, 1, txid)});
    auto files = source.activityFiles();
    files.utility = utility;
    files.available = [opening] { return opening->available(); };
    files.value_cleanup = [opening](auto cleanup) { return opening->holdValues(std::move(cleanup)); };
    source.controlFiles(std::move(files));
    int effects{0}, unit{-1}; QString label;
    ActivityFilterProxyModel::Services services;
    services.post = gui.post();
    services.automaticDateRefresh = false;
    services.write = [&](const auto& request) {
        ++effects; unit = request.unit;
        label = request.snapshot->snapshot->rows.begin()->second->value(TransactionActivityModel::LabelRole).toString();
        return ActivityFilterProxyModel::CsvResult{true, request.path, {}};
    };
    ActivityFilterProxyModel proxy{services};
    proxy.setSourceModel(&source);
    const auto advance = [&] {
        QCoreApplication::processEvents();
        QVERIFY(!worker.step(Queue::Core));
        worker.drain();
        gui.publishAll();
    };
    advance();
    advance(); // Retire the first filter's transient roots before opening the chooser.
    QVERIFY(!proxy.busy());
    QCOMPARE(proxy.rowCount(), 1);
    const auto clipboard_before = QGuiApplication::clipboard()->text();
    const auto restore_clipboard = qScopeGuard([&] { QGuiApplication::clipboard()->setText(clipboard_before); });
    QSignalSpy copied{&proxy, &ActivityFilterProxyModel::copyFinished};
    QVERIFY(proxy.openRowMenu(0));
    QVERIFY(proxy.copyRowMenuRawTransaction());
    proxy.closeRowMenu();
    advance();
    QCOMPARE(copied.size(), 0);
    advance();
    QCOMPARE(copied.size(), 1);
    QVERIFY(copied.front().front().toBool());
    QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("0123456789abcdef"));

    QVERIFY(proxy.beginExport());
    QVERIFY(proxy.exportChoosing());
    QCOMPARE(effects, 0);
    QVERIFY(worker.quiescent());

    source.setRows({MakeRow("Successor", Transaction::RecvWithAddress, 2, "new")});
    proxy.setDisplayUnit(3);
    proxy.setSearchText("Successor");
    QCoreApplication::processEvents();
    QVERIFY(proxy.busy());
    QVERIFY(proxy.chooseExportFile(QStringLiteral("original.csv")));
    QVERIFY(!proxy.exportChoosing());
    advance();
    advance();
    QCOMPARE(effects, 1);
    QCOMPARE(unit, 0);
    QCOMPARE(label, QStringLiteral("Original"));
    QVERIFY(!proxy.exportBusy());
    QCOMPARE(proxy.exportedPath(), QStringLiteral("original.csv"));
    QCOMPARE(proxy.index(0).data(TransactionActivityModel::LabelRole).toString(), QStringLiteral("Successor"));
    proxy.close();
}
void ActivityFilterProxyModelTests::oldChooserCompletionCannotRetargetANewSourceOrCancelItsSuccessor()
{
    ManualNodeObservations env; TestActivityModel first{env}, second{env}; first.setRows({MakeRow("A", Transaction::RecvWithAddress, 1, "a")}); second.setRows({MakeRow("B", Transaction::RecvWithAddress, 2, "b")});
    int effects{0}; QString label; ActivityFilterProxyModel::Services services; services.post = env.post(); services.automaticDateRefresh = false;
    services.write = [&](const auto& request) { ++effects; label = request.snapshot->snapshot->rows.begin()->second->value(TransactionActivityModel::LabelRole).toString(); return ActivityFilterProxyModel::CsvResult{true, request.path, {}}; };
    ActivityFilterProxyModel proxy{services}; proxy.setSourceModel(&first); QCoreApplication::processEvents(); second.export_work.worker.drain(); env.drain(); env.publishAll(); QCoreApplication::processEvents();
    QVERIFY(proxy.beginExport()); proxy.setSourceModel(&second); QVERIFY(!proxy.exportChoosing());
    // A file chosen after the source changed finds no capture and writes nothing.
    QVERIFY(!proxy.chooseExportFile("wrong.csv")); QVERIFY(proxy.exportRejected()); QVERIFY(proxy.exportResultShown()); QCOMPARE(effects, 0);
    QCoreApplication::processEvents(); second.export_work.worker.drain(); env.drain(); env.publishAll(); QCoreApplication::processEvents(); QVERIFY(proxy.beginExport()); QVERIFY(!proxy.exportResultShown());
    QVERIFY(proxy.chooseExportFile("current.csv")); second.export_work.worker.drain(); env.drain(); env.publishAll(); QCOMPARE(effects, 1); QCOMPARE(label, QStringLiteral("B")); QCOMPARE(proxy.exportedPath(), QStringLiteral("current.csv"));
    proxy.close(); second.export_work.worker.drain(); env.drain(); env.publishAll();
}
void ActivityFilterProxyModelTests::chooserCaptureDoesNotKeepActionAdmissionOpenAfterRootClosure()
{
    ManualNodeObservations env; TestActivityModel source{env}; source.setRows({MakeRow("Original", Transaction::RecvWithAddress, 1, "old")}); int effects{0};
    ActivityFilterProxyModel::Services services; services.post = env.post(); services.automaticDateRefresh = false;
    services.write = [&](const auto& request) { ++effects; return ActivityFilterProxyModel::CsvResult{true, request.path, {}}; };
    ActivityFilterProxyModel proxy{services}; proxy.setSourceModel(&source); QCoreApplication::processEvents(); source.export_work.worker.drain(); env.drain(); env.publishAll(); QCoreApplication::processEvents();
    QVERIFY(proxy.beginExport()); source.export_queue->close();
    QVERIFY(!proxy.chooseExportFile("closed.csv")); QVERIFY(proxy.exportResultShown()); QVERIFY(!proxy.exportSucceeded()); source.export_work.worker.drain(); env.drain(); env.publishAll(); QCOMPARE(effects, 0); QVERIFY(proxy.exportRejected()); QVERIFY(!proxy.exportChoosing());
    proxy.close(); source.export_work.worker.drain(); env.drain(); env.publishAll();
}

void ActivityFilterProxyModelTests::cancellingAnOldChooserCannotOverwriteAReentrantNewerSource()
{
    TestActivityModel first, second, newest; first.setRows({MakeRow("A", Transaction::RecvWithAddress, 1, "a")}); second.setRows({MakeRow("B", Transaction::RecvWithAddress, 2, "b")}); newest.setRows({MakeRow("C", Transaction::RecvWithAddress, 3, "c")});
    ActivityFilterProxyModel proxy; proxy.setSourceModel(&first); QVERIFY(WaitForProxy(proxy)); QVERIFY(proxy.beginExport());
    bool reentered{false}; connect(&proxy, &ActivityFilterProxyModel::exportChanged, &proxy, [&] {
        if (reentered || proxy.exportChoosing()) return;
        reentered = true; proxy.setSourceModel(&newest);
    });
    proxy.setSourceModel(&second); QVERIFY(WaitForProxy(proxy)); QVERIFY(reentered); QCOMPARE(proxy.sourceModel(), &newest); QCOMPARE(proxy.rowCount(), 1); QCOMPARE(proxy.index(0).data(TransactionActivityModel::LabelRole).toString(), QStringLiteral("C"));
    QVERIFY(!proxy.chooseExportFile("stale.csv")); QVERIFY(!proxy.exportChoosing());
}

void ActivityFilterProxyModelTests::heldPatchRetirementKeepsOwnerCleanupReservedAfterObserverLoss()
{
    ManualNodeObservations env;
    TestActivityModel source{env};
    source.setRows({MakeRow("Original", Transaction::RecvWithAddress, 1, "original")});

    ActivityFilterProxyModel::Services services;
    services.post = env.post();
    services.automaticDateRefresh = false;
    auto proxy = std::make_unique<ActivityFilterProxyModel>(services);
    proxy->setSourceModel(&source);
    QCoreApplication::processEvents();
    env.drain();
    env.publishAll();
    QCoreApplication::processEvents();
    QVERIFY(!proxy->busy());
    QCOMPARE(proxy->rowCount(), 1);
    QCOMPARE(proxy->index(0).data(TransactionActivityModel::LabelRole).toString(), QStringLiteral("Original"));

    // Applying the final patch schedules disposal of its transient roots.
    // Hold that task while the GUI drops its last committed snapshot lease.
    auto cleanup_queue = env.take(execution::Queue::Utility);
    QVERIFY(cleanup_queue);
    proxy.reset();
    QVERIFY(env.turnsIdle());
    cleanup_queue();
    cleanup_queue = {};
    QVERIFY(env.hasWork(execution::Queue::Utility));
    env.drain();
    env.publishAll();
    QVERIFY(env.turnsIdle());
}

void ActivityFilterProxyModelTests::sourceDestructionRetiresCachedSnapshot()
{
    auto source = std::make_unique<TestActivityModel>();
    source->setRows({MakeRow("Original", Transaction::RecvWithAddress, 10, "original")});
    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(source.get()); QVERIFY(WaitForProxy(proxy)); QCOMPARE(proxy.rowCount(), 1);
    const QPersistentModelIndex original{proxy.index(0)};
    source.reset();
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!proxy.sourceModel()); QCOMPARE(proxy.rowCount(), 0);
    QVERIFY(!original.isValid()); QCOMPARE(proxy.availableMaxAmount(), 0);
    QVERIFY(!proxy.openRowMenu(0));
}

void ActivityFilterProxyModelTests::reentrantSourceSwitchPreservesModelTransactions()
{
    TestActivityModel original, successor;
    original.setRows({MakeRow("Original", Transaction::RecvWithAddress, 10, "original")});
    successor.setRows({MakeRow("Successor", Transaction::SendToAddress, 20, "successor")});
    ActivityFilterProxyModel proxy;
    bool inside_insert{false}, nested_reset{false}, switched{false};
    connect(&proxy, &QAbstractItemModel::rowsAboutToBeInserted, this, [&] {
        inside_insert = true;
        if (!std::exchange(switched, true)) proxy.setSourceModel(&successor);
    });
    connect(&proxy, &QAbstractItemModel::rowsInserted, this, [&] { inside_insert = false; });
    connect(&proxy, &QAbstractItemModel::modelAboutToBeReset, this, [&] { nested_reset |= inside_insert; });
    proxy.setSourceModel(&original);
    QTRY_COMPARE(proxy.sourceModel(), static_cast<QAbstractItemModel*>(&successor));
    QVERIFY(WaitForProxy(proxy)); QVERIFY(switched); QVERIFY(!nested_reset);
    QCOMPARE(proxy.rowCount(), 1);
    QCOMPARE(proxy.index(0).data(TransactionActivityModel::LabelRole).toString(), QStringLiteral("Successor"));
}

void ActivityFilterProxyModelTests::manualPublicationAndStaleFilterDecisions()
{
    ManualNodeObservations env;
    TestActivityModel source{env}; source.setRows({MakeRow("Alpha", Transaction::RecvWithAddress, 10, "a"), MakeRow("Beta", Transaction::SendToAddress, 20, "b")});

    ActivityFilterProxyModel::Services services; services.post = env.post();
    ActivityFilterProxyModel proxy{services}; proxy.setSourceModel(&source);
    QCoreApplication::processEvents(); QVERIFY(proxy.busy()); QCOMPARE(proxy.rowCount(), 0);
    proxy.setSearchText("Alpha");
    env.drain(); QCOMPARE(proxy.rowCount(), 0); // Native decisions alone cannot touch the view.
    proxy.setSearchText("Beta"); // Reject Alpha's undelivered result before any GUI publication.
    env.publishAll(); QCoreApplication::processEvents(); env.drain();
    QCOMPARE(proxy.rowCount(), 0);
    env.publishAll(); QCoreApplication::processEvents();
    QVERIFY(!proxy.busy()); QCOMPARE(proxy.rowCount(), 1);
    QCOMPARE(proxy.index(0).data(TransactionActivityModel::LabelRole).toString(), QStringLiteral("Beta"));
    const QPersistentModelIndex retained{proxy.index(0)};
    source.setAmount(1, -321); QCoreApplication::processEvents(); env.drain(); env.publishAll(); QCoreApplication::processEvents();
    QVERIFY(retained.isValid()); QCOMPARE(retained.data(TransactionActivityModel::NetAmountSatRole).toLongLong(), -321);
    proxy.close(); env.drain(); env.publishAll();
}
void ActivityFilterProxyModelTests::exportWritesItsCapturedRowsAndEndsWithItsProxy()
{
    ManualNodeObservations env;
    TestActivityModel source{env}; source.setRows({MakeRow("Original", Transaction::RecvWithAddress, 10, "original")});

    int writes{0}; QString exported_label;
    ActivityFilterProxyModel::Services services; services.post = env.post();
    services.write = [&](const auto& request) { ++writes; exported_label = request.snapshot->snapshot->rows.begin()->second->value(TransactionActivityModel::LabelRole).toString(); return ActivityFilterProxyModel::CsvResult{true, request.path, {}}; };
    auto proxy = std::make_unique<ActivityFilterProxyModel>(services); proxy->setSourceModel(&source);
    QCoreApplication::processEvents(); source.export_work.worker.drain(); env.drain(); env.publishAll(); QCoreApplication::processEvents(); QVERIFY(!proxy->busy());
    const auto export_id = proxy->requestExportCsv("retained.csv"); QVERIFY(export_id); QCOMPARE(writes, 0); QVERIFY(proxy->exportBusy());
    source.setRows({MakeRow("Replacement", Transaction::SendToAddress, 20, "replacement")});
    // The export writes the rows it captured, not the source's later rows.
    QCOMPARE(writes, 0); source.export_work.worker.drain(); env.drain(); env.publishAll();
    QCOMPARE(writes, 1); QCOMPARE(exported_label, QStringLiteral("Original"));
    for (int turn = 0; turn < 4 && (proxy->busy() || proxy->exportBusy()); ++turn) { QCoreApplication::processEvents(); source.export_work.worker.drain(); env.drain(); env.publishAll(); }
    QVERIFY(!proxy->busy()); QVERIFY(!proxy->exportBusy());
    // A save that has not started writing ends with its proxy.
    QVERIFY(proxy->requestExportCsv("ended.csv")); proxy.reset(); source.export_work.worker.drain(); env.drain(); env.publishAll();
    QCOMPARE(writes, 1);
}
void ActivityFilterProxyModelTests::nativeExportLeavesGuiResponsiveAndReportsFailure()
{
    TestActivityModel source; source.setRows({MakeRow("Original", Transaction::RecvWithAddress, 10, "original")});
    struct Writer { QSemaphore entered, release; std::atomic_bool on_gui{false}; };
    auto writer = std::make_shared<Writer>();
    ActivityFilterProxyModel::Services services;
    services.write = [writer](const auto& request) { writer->on_gui = QThread::currentThread() == qApp->thread(); writer->entered.release(); writer->release.acquire(); return ActivityFilterProxyModel::CsvResult{false, request.path, QStringLiteral("injected commit failure")}; };
    ActivityFilterProxyModel proxy{services}; proxy.setSourceModel(&source); QVERIFY(WaitForProxy(proxy));
    const auto unblock = qScopeGuard([writer] { writer->release.release(); });
    QSignalSpy completed(&proxy, &ActivityFilterProxyModel::exportFinished);
    const auto export_id = proxy.requestExportCsv("blocked.csv"); QVERIFY(export_id); QTRY_VERIFY(writer->entered.available() > 0);
    bool heartbeat{false}; QTimer::singleShot(0, [&] { heartbeat = true; }); QTRY_VERIFY(heartbeat);
    QVERIFY(proxy.exportBusy()); QCOMPARE(completed.size(), 0); QVERIFY(!writer->on_gui);
    writer->release.release(); QTRY_VERIFY(!proxy.exportBusy()); QCOMPARE(completed.size(), 1);
    QCOMPARE(completed.first()[0].toULongLong(), export_id); QVERIFY(!completed.first()[1].toBool());
    QCOMPARE(proxy.exportError(), QStringLiteral("The Activity CSV could not be written.")); QVERIFY(proxy.exportedPath().isEmpty());
}
void ActivityFilterProxyModelTests::persistentTreePreservesRanksAcrossRotationsAndRemoval()
{
    activityview::Tree root;
    std::vector<activityview::Tree> retained;
    for (int i = 1023; i >= 0; --i) { const auto id = QString::number(i).rightJustified(4, '0'); root = activityview::Insert(root, id, std::make_shared<const activityview::Row>(activityview::Row{{Qt::UserRole, i}})); if (i % 128 == 0) retained.push_back(root); }
    QCOMPARE(activityview::Size(root), 1024); QVERIFY(activityview::Height(root) <= 12);
    for (int i = 0; i < 1024; ++i) { const auto id = QString::number(i).rightJustified(4, '0'); QCOMPARE(activityview::Rank(root, id), i); QCOMPARE(activityview::At(root, i)->row->value(Qt::UserRole).toInt(), i); }
    const auto original = root;
    for (int i = 0; i < 1024; i += 2) root = activityview::Erase(root, QString::number(i).rightJustified(4, '0'));
    QCOMPARE(activityview::Size(original), 1024); QCOMPARE(activityview::Size(root), 512); QVERIFY(activityview::Height(root) <= 11);
    for (int i = 0; i < 512; ++i) QCOMPARE(activityview::At(root, i)->row->value(Qt::UserRole).toInt(), 2 * i + 1);
}

void ActivityFilterProxyModelTests::searchMatchesLabelAddressAndTxid()
{
    TestActivityModel source;
    source.setRows({
        MakeRow("Pizza night", Transaction::RecvWithAddress, 10, "aaa", "bc1qpizza"),
        MakeRow("Coffee", Transaction::SendToAddress, 20, "txid-coffee", "bc1qcoffee"),
        MakeRow("Rent", Transaction::SendToOther, 30, "zzz", "bc1qrent"),
    });

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);

    proxy.setSearchText("pizza");
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::LabelRole).toString(), QString{"Pizza night"});

    proxy.setSearchText("bc1qcoffee");
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::LabelRole).toString(), QString{"Coffee"});

    proxy.setSearchText("ZZZ");
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::LabelRole).toString(), QString{"Rent"});
}

void ActivityFilterProxyModelTests::filtersByDateBuckets()
{
    const QDate today{2026, 11, 15};
    const QDate start_of_week{2026, 11, 9}; // Monday for the captured German locale.
    const QDate start_of_month{today.year(), today.month(), 1};
    const QDate start_of_year{today.year(), 1, 1};
    const QDate start_of_next_week = start_of_week.addDays(7);
    const QDate start_of_next_month = start_of_month.addMonths(1);
    const QDate start_of_next_year = start_of_year.addYears(1);

    TestActivityModel source;
    source.setRows({
        MakeRow("Today", Transaction::RecvWithAddress, TimestampForLocalDate(today)),
        MakeRow("Yesterday", Transaction::RecvWithAddress, TimestampForLocalDate(today.addDays(-1))),
        MakeRow("Tomorrow", Transaction::RecvWithAddress, TimestampForLocalDate(today.addDays(1))),
        MakeRow("Week start", Transaction::RecvWithAddress, TimestampForLocalDate(start_of_week)),
        MakeRow("Before week", Transaction::RecvWithAddress, TimestampForLocalDate(start_of_week.addDays(-1))),
        MakeRow("Next week", Transaction::RecvWithAddress, TimestampForLocalDate(start_of_next_week)),
        MakeRow("Month start", Transaction::RecvWithAddress, TimestampForLocalDate(start_of_month)),
        MakeRow("Before month", Transaction::RecvWithAddress, TimestampForLocalDate(start_of_month.addDays(-1))),
        MakeRow("Next month", Transaction::RecvWithAddress, TimestampForLocalDate(start_of_next_month)),
        MakeRow("Year start", Transaction::RecvWithAddress, TimestampForLocalDate(start_of_year)),
        MakeRow("Before year", Transaction::RecvWithAddress, TimestampForLocalDate(start_of_year.addDays(-1))),
        MakeRow("Next year", Transaction::RecvWithAddress, TimestampForLocalDate(start_of_next_year)),
    });

    ActivityFilterProxyModel::Services services;
    services.today = [today] { return today; };
    services.locale = [] { return QLocale{QLocale::German, QLocale::Germany}; };
    services.automaticDateRefresh = false;
    ActivityFilterProxyModel proxy{std::move(services)};
    proxy.setSourceModel(&source);

    proxy.setDateFilter(ActivityFilterProxyModel::Today);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Today"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!ContainsLabel(proxy, "Yesterday"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!ContainsLabel(proxy, "Tomorrow"));

    proxy.setDateFilter(ActivityFilterProxyModel::ThisWeek);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Week start"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!ContainsLabel(proxy, "Before week"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!ContainsLabel(proxy, "Next week"));

    proxy.setDateFilter(ActivityFilterProxyModel::ThisMonth);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Month start"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!ContainsLabel(proxy, "Before month"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!ContainsLabel(proxy, "Next month"));

    proxy.setDateFilter(ActivityFilterProxyModel::ThisYear);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Year start"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!ContainsLabel(proxy, "Before year"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!ContainsLabel(proxy, "Next year"));
}

void ActivityFilterProxyModelTests::filtersByTypeBucketsAndKeepsPendingRequestsExclusive()
{
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    ActivityRow request = MakeRow("Request", Transaction::RecvWithAddress, now);
    request.pending_request = true;

    TestActivityModel source;
    source.setRows({
        MakeRow("Received", Transaction::RecvFromOther, now),
        MakeRow("Sent", Transaction::SendToAddress, now),
        MakeRow("Self", Transaction::SendToSelf, now),
        MakeRow("Mined", Transaction::Generated, now),
        MakeRow("Other", Transaction::Other, now),
        request,
    });

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);

    proxy.setTypeFilter(ActivityFilterProxyModel::Received);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::LabelRole).toString(), QString{"Received"});

    proxy.setTypeFilter(ActivityFilterProxyModel::Sent);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::LabelRole).toString(), QString{"Sent"});

    proxy.setTypeFilter(ActivityFilterProxyModel::Other);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::LabelRole).toString(), QString{"Other"});

    proxy.setTypeFilter(ActivityFilterProxyModel::SentToSelf);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::LabelRole).toString(), QString{"Self"});

    proxy.setTypeFilter(ActivityFilterProxyModel::Mined);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::LabelRole).toString(), QString{"Mined"});

    proxy.setTypeFilter(ActivityFilterProxyModel::PaymentRequest);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::LabelRole).toString(), QString{"Request"});
}

void ActivityFilterProxyModelTests::paymentRequestFilterIncludesAssociatedTransactions()
{
    auto received = MakeRow("Received", Transaction::RecvWithAddress, 30, "tx-received");
    received.has_payment_request = true;
    auto pending = MakeRow("Pending", Transaction::RecvWithAddress, 20);
    pending.pending_request = true;
    TestActivityModel source;
    source.setRows({received, pending, MakeRow("Sent", Transaction::SendToAddress, 10, "tx-sent")});
    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 3);
    proxy.setTypeFilter(ActivityFilterProxyModel::PaymentRequest);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 2);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Received"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Pending"));
    proxy.setTypeFilter(ActivityFilterProxyModel::Received);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Received"));
}

void ActivityFilterProxyModelTests::sortsByTimestampDescending()
{
    TestActivityModel source;
    source.setRows({
        MakeRow("Old", Transaction::RecvWithAddress, 10),
        MakeRow("New", Transaction::RecvWithAddress, 30),
        MakeRow("Middle", Transaction::RecvWithAddress, 20),
    });

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::LabelRole).toString(), QString{"New"});
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(1, 0).data(TransactionActivityModel::LabelRole).toString(), QString{"Middle"});
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(2, 0).data(TransactionActivityModel::LabelRole).toString(), QString{"Old"});
}

void ActivityFilterProxyModelTests::exportsCurrentFilteredRowsToCsv()
{
    const qint64 timestamp = TimestampForLocalDate(QDate::currentDate());
    ActivityRow request = MakeRow("Alice", Transaction::RecvWithAddress, timestamp, {}, "bc1qalice");
    request.pending_request = true;
    request.net_amount_sat = 10'000;
    request.status = Transaction::Unconfirmed;

    TestActivityModel source;
    source.setRows({
        request,
        MakeRow("Bob", Transaction::SendToAddress, timestamp - 1, "txid-bob", "bc1qbob"),
    });

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);
    proxy.setTypeFilter(ActivityFilterProxyModel::PaymentRequest);

    QTemporaryDir temp_dir;
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(temp_dir.isValid());
    const QString path = temp_dir.filePath("activity.csv");
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(Export(proxy, path));

    QFile file(path);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString csv = QString::fromUtf8(file.readAll());
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.startsWith("\"Confirmed\",\"Date\",\"Type\",\"Label\",\"Address\",\"Amount (BTC)\",\"ID\",\"Record\",\"Action ID\",\"Status\",\"Action amount (BTC)\"\n"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"false\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"Payment request\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"Alice\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"bc1qalice\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"0.00010000\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!csv.contains("txid-bob"));
}

void ActivityFilterProxyModelTests::exportsCsvUsingDisplayUnit()
{
    const qint64 timestamp = TimestampForLocalDate(QDate::currentDate());
    ActivityRow row = MakeRow("Alice", Transaction::RecvWithAddress, timestamp, "txid-alice", "bc1qalice");
    row.net_amount_sat = 123'456'789;

    TestActivityModel source;
    source.setRows({row});

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);
    proxy.setDisplayUnit(3);

    QTemporaryDir temp_dir;
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(temp_dir.isValid());
    const QString path = temp_dir.filePath("activity.csv");
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(Export(proxy, path));

    QFile file(path);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString csv = QString::fromUtf8(file.readAll());
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.startsWith("\"Confirmed\",\"Date\",\"Type\",\"Label\",\"Address\",\"Amount (sat)\",\"ID\",\"Record\",\"Action ID\",\"Status\",\"Action amount (sat)\"\n"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"123456789\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!csv.contains("\"1.23456789\""));
}

void ActivityFilterProxyModelTests::exportsCsvEscapesSignedRowsAndHandlesFailures()
{
    const qint64 timestamp = TimestampForLocalDate(QDate::currentDate());
    ActivityRow sent = MakeRow("Bob \"Builder\"", Transaction::SendToAddress, timestamp, "txid-bob", "bc1q,bob");
    sent.net_amount_sat = -123'456'789;

    TestActivityModel source;
    source.setRows({
        sent,
        MakeRow("Carol", Transaction::RecvWithAddress, timestamp - 1, "txid-carol", "bc1qcarol"),
    });

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);

    QTemporaryDir temp_dir;
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(temp_dir.isValid());
    const QString path = temp_dir.filePath("activity.csv");
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(Export(proxy, QUrl::fromLocalFile(path).toString()));

    QFile file(path);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString csv = QString::fromUtf8(file.readAll());
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"Sent\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"Bob \"\"Builder\"\"\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"bc1q,bob\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"-1.23456789\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"txid-bob\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"true\""));

    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!Export(proxy, temp_dir.filePath("missing/activity.csv")));
}

void ActivityFilterProxyModelTests::filtersByCustomDateRange()
{
    const QDate start{2025, 6, 10};
    const QDate end{2025, 6, 20};

    TestActivityModel source;
    source.setRows({
        MakeRow("Before", Transaction::RecvWithAddress, TimestampForLocalDate(start.addDays(-1))),
        MakeRow("On start", Transaction::RecvWithAddress, TimestampForLocalDate(start)),
        MakeRow("Inside", Transaction::RecvWithAddress, TimestampForLocalDate(QDate(2025, 6, 15))),
        MakeRow("On end", Transaction::RecvWithAddress, TimestampForLocalDate(end)),
        MakeRow("After", Transaction::RecvWithAddress, TimestampForLocalDate(end.addDays(1))),
    });

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.applyCustomRange(start.toString(Qt::ISODate), end.toString(Qt::ISODate)));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.dateFilter(), ActivityFilterProxyModel::CustomRange);

    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 3);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "On start")); // lower bound inclusive
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Inside"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "On end"));   // upper bound inclusive (whole day)
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!ContainsLabel(proxy, "Before"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!ContainsLabel(proxy, "After"));
}

void ActivityFilterProxyModelTests::customRangeHandlesDstGapDayBoundaries()
{
    // America/Sao_Paulo entered daylight saving at midnight on 2018-11-04:
    // clocks jumped from 00:00 to 01:00, so that day has no midnight.
    // QDateTime{date, QTime(0, 0)} is invalid for it and compares before
    // every valid time, which silently broke both range boundaries; the
    // date's startOfDay() is the correct first instant. In a zone without
    // the gap this degenerates to an ordinary range check and still passes.
    const QByteArray previous_tz = qgetenv("TZ");
    qputenv("TZ", "America/Sao_Paulo");
    TzSet();
    const auto restore_tz = qScopeGuard([&previous_tz] {
        if (previous_tz.isEmpty()) {
            qunsetenv("TZ");
        } else {
            qputenv("TZ", previous_tz);
        }
        TzSet();
    });

    const QDate gap_day{2018, 11, 4};

    TestActivityModel source;
    source.setRows({
        MakeRow("Before", Transaction::RecvWithAddress, TimestampForLocalDate(gap_day.addDays(-1))),
        MakeRow("On gap day", Transaction::RecvWithAddress, TimestampForLocalDate(gap_day)),
        MakeRow("After", Transaction::RecvWithAddress, TimestampForLocalDate(gap_day.addDays(1))),
    });

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);

    // A range starting on the gap day must still exclude earlier rows.
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.applyCustomRange(gap_day.toString(Qt::ISODate),
                                   gap_day.addDays(1).toString(Qt::ISODate)));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 2);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!ContainsLabel(proxy, "Before"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "On gap day"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "After"));

    // A range whose exclusive upper bound lands on the gap day (inclusive
    // end date the day before) must not collapse to rejecting every row.
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.applyCustomRange(gap_day.addDays(-1).toString(Qt::ISODate),
                                   gap_day.addDays(-1).toString(Qt::ISODate)));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Before"));
}

void ActivityFilterProxyModelTests::rejectsInvalidCustomRange()
{
    TestActivityModel source;
    source.setRows({
        MakeRow("Inside", Transaction::RecvWithAddress, TimestampForLocalDate(QDate(2025, 6, 15))),
    });

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);

    // An unparseable, empty, or inverted range leaves the model untouched: the
    // previous filter keeps applying rather than collapsing to an empty list.
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!proxy.applyCustomRange("not-a-date", "2025-06-20"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!proxy.applyCustomRange("2025-06-10", ""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!proxy.applyCustomRange("2025-06-20", "2025-06-10"));

    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.dateFilter(), ActivityFilterProxyModel::DateAll);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!proxy.rangeStart().isValid());
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!proxy.rangeEnd().isValid());
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);

    // A single-day range is not inverted and is accepted.
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.applyCustomRange("2025-06-15", "2025-06-15"));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
}

void ActivityFilterProxyModelTests::appliesCustomRangeWithOneNotification()
{
    TestActivityModel source;
    source.setRows({
        MakeRow("Inside", Transaction::RecvWithAddress, TimestampForLocalDate(QDate(2025, 6, 15))),
    });

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);
    QVERIFY(WaitForProxy(proxy));

    QSignalSpy range_spy(&proxy, &ActivityFilterProxyModel::rangeChanged);
    QSignalSpy date_filter_spy(&proxy, &ActivityFilterProxyModel::dateFilterChanged);
    QSignalSpy count_spy(&proxy, &ActivityFilterProxyModel::countChanged);

    // Setting both ends and the date filter together notifies once, not once
    // per end, so no observer sees a half-applied range.
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.applyCustomRange("2025-06-10", "2025-06-20"));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(range_spy.count(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(date_filter_spy.count(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(count_spy.count(), 1);

    // Re-applying the same range is a no-op and stays silent.
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.applyCustomRange("2025-06-10", "2025-06-20"));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(range_spy.count(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(date_filter_spy.count(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(count_spy.count(), 1);

    // A rejected range notifies nothing either.
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!proxy.applyCustomRange("2025-06-20", "2025-06-10"));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(range_spy.count(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(date_filter_spy.count(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(count_spy.count(), 1);

    // Moving only the range while the filter is already CustomRange notifies
    // the range but not the filter.
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.applyCustomRange("2025-06-11", "2025-06-21"));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(range_spy.count(), 2);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(date_filter_spy.count(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(count_spy.count(), 2);
}

void ActivityFilterProxyModelTests::filtersByMinimumAmount()
{
    ActivityRow small = MakeRow("Small", Transaction::RecvWithAddress, 10);
    small.net_amount_sat = 50'000;
    ActivityRow big_receive = MakeRow("Big receive", Transaction::RecvWithAddress, 20);
    big_receive.net_amount_sat = 200'000;
    ActivityRow big_send = MakeRow("Big send", Transaction::SendToAddress, 30);
    big_send.net_amount_sat = -200'000;

    TestActivityModel source;
    source.setRows({small, big_receive, big_send});

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);

    proxy.setMinAmount(100'000);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 2);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Big receive"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Big send")); // absolute value matches the threshold
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!ContainsLabel(proxy, "Small"));

    proxy.setMinAmount(-1); // clearing restores every row
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 3);
}

void ActivityFilterProxyModelTests::exportsCsvNeutralizesFormulaInjection()
{
    const qint64 timestamp = TimestampForLocalDate(QDate::currentDate());
    ActivityRow hostile = MakeRow("=HYPERLINK(\"http://evil.test\",\"click\")",
                                  Transaction::RecvWithAddress, timestamp,
                                  "txid-hostile", "@bc1qhostile");
    ActivityRow negative = MakeRow("-2+3+cmd", Transaction::SendToAddress, timestamp - 1,
                                   "txid-negative", "bc1qplain");
    negative.net_amount_sat = -123'456'789;
    ActivityRow linefeed = MakeRow("\n=1+2", Transaction::RecvWithAddress, timestamp - 2,
                                   "txid-linefeed", "bc1qlinefeed");

    TestActivityModel source;
    source.setRows({hostile, negative, linefeed});

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);

    QTemporaryDir temp_dir;
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(temp_dir.isValid());
    const QString path = temp_dir.filePath("activity.csv");
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(Export(proxy, QUrl::fromLocalFile(path).toString()));

    QFile file(path);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString csv = QString::fromUtf8(file.readAll());

    // Text cells with a dangerous leading character are neutralized...
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"'=HYPERLINK(\"\"http://evil.test\"\",\"\"click\"\")\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"'@bc1qhostile\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"'-2+3+cmd\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"'\n=1+2\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!csv.contains("\"=HYPERLINK"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!csv.contains("\"\n=1+2"));

    // ...while the numeric amount column keeps its minus sign untouched.
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"-1.23456789\""));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(csv.contains("\"bc1qplain\""));
}

void ActivityFilterProxyModelTests::combinesTypeSelections()
{
    auto request = MakeRow("Request", Transaction::Other, 40);
    request.pending_request = true;
    TestActivityModel source;
    source.setRows({MakeRow("Receive", Transaction::RecvWithAddress, 10),
                    MakeRow("Send", Transaction::SendToAddress, 20),
                    MakeRow("Mined", Transaction::Generated, 30), request});
    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);
    proxy.setTypeFilters({ActivityFilterProxyModel::Sent, ActivityFilterProxyModel::Received, ActivityFilterProxyModel::Sent});
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 2);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.typeFilters().size(), 2);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Send"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Receive"));
    proxy.setTypeFilters({ActivityFilterProxyModel::Sent, ActivityFilterProxyModel::PaymentRequest});
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 2);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Request"));
    proxy.setTypeFilters({});
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.typeFilter(), ActivityFilterProxyModel::TypeAll);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 4); // All transactions and unpaid requests are visible.
    proxy.setTypeFilter(ActivityFilterProxyModel::Mined); // Legacy single selection still works.
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.typeFilters(), QList<int>{ActivityFilterProxyModel::Mined});
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
}

void ActivityFilterProxyModelTests::filtersByInclusiveAmountRange()
{
    auto send = MakeRow("Send", Transaction::SendToAddress, 10);
    auto receive = MakeRow("Receive", Transaction::RecvWithAddress, 20);
    auto larger = MakeRow("Larger", Transaction::RecvWithAddress, 30);
    send.net_amount_sat = -200;
    receive.net_amount_sat = 200;
    larger.net_amount_sat = 201;
    TestActivityModel source;
    source.setRows({send, receive, larger});
    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.setAmountRange(200, 200));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 2);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Send"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Receive"));
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(!proxy.setAmountRange(201, 200));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.minAmount(), 200);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.maxAmount(), 200);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.setAmountRange(-1, 200));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 2);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.setAmountRange(-1, -1));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 3);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.setAmountRange(0, 0));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 0);
}

void ActivityFilterProxyModelTests::refiltersWhenSourceAmountChanges()
{
    auto send = MakeRow("Send", Transaction::SendToAddress, 10, "tx-send");
    auto receive = MakeRow("Receive", Transaction::RecvWithAddress, 20, "tx-receive");
    send.status = receive.status = Transaction::Unconfirmed;
    send.net_amount_sat = -150;
    receive.net_amount_sat = 250;
    TestActivityModel source;
    source.setRows({send, receive});

    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.setAmountRange(100, 200));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.count(), 1);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Send"));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.pendingBalanceSat(), -150);

    int notified_count{-1};
    connect(&proxy, &ActivityFilterProxyModel::countChanged, &proxy, [&] {
        notified_count = proxy.count();
    });

    // Only NetAmountSatRole changes: keep the filter fixed and do not reset
    // the source model or explicitly invalidate the proxy from the test.
    source.setAmount(0, -50);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.count(), 0);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(notified_count, 0);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.pendingBalanceSat(), 0);

    source.setAmount(1, 175);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.count(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(notified_count, 1);
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(ContainsLabel(proxy, "Receive"));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::NetAmountSatRole).toLongLong(), 175);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.pendingBalanceSat(), 175);

    source.setAmount(0, -125);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.count(), 2);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(notified_count, 2);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::TxidRole).toString(), QString{"tx-receive"});
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(1, 0).data(TransactionActivityModel::TxidRole).toString(), QString{"tx-send"});
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.pendingBalanceSat(), 50);

    // An already-visible row also exposes its updated data and clears the
    // cached pending balance even when the filtered row count stays the same.
    source.setAmount(1, 180);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.count(), 2);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::NetAmountSatRole).toLongLong(), 180);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.pendingBalanceSat(), 55);
}

void ActivityFilterProxyModelTests::availableMaximumUsesUnfilteredTransactionsAndUpdates()
{
    auto send = MakeRow("Send", Transaction::SendToAddress, 10);
    auto receive = MakeRow("Receive", Transaction::RecvWithAddress, 20);
    auto request = MakeRow("Request", Transaction::Other, 30);
    send.net_amount_sat = -500;
    receive.net_amount_sat = 200;
    request.pending_request = true;
    request.net_amount_sat = 9000;
    TestActivityModel source;
    source.setRows({send, receive, request});
    ActivityFilterProxyModel proxy;
    proxy.setSourceModel(&source);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.availableMaxAmount(), 9000);
    proxy.setSearchText("Receive");
    QVERIFY(WaitForProxy(proxy));
    QVERIFY(proxy.setAmountRange(0, 300));
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.rowCount(), 1);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.availableMaxAmount(), 9000);
    source.setAmount(0, -700);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.availableMaxAmount(), 9000);
    source.setRows({receive, request});
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.availableMaxAmount(), 9000);
    TestActivityModel other;
    proxy.setSourceModel(&other);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.availableMaxAmount(), 0);
    source.setRows({send}); // A previous wallet must no longer affect the range.
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.availableMaxAmount(), 0);
    other.setRows({send});
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.availableMaxAmount(), 500);
    proxy.setSourceModel(nullptr);
    QVERIFY(WaitForProxy(proxy));
    QCOMPARE(proxy.availableMaxAmount(), 0);
}

void ActivityFilterProxyModelTests::disjointFilterSwitchInterleavesTopRowsWithoutDrainingToZero()
{
    ManualNodeObservations env;
    QList<ActivityRow> rows;
    // 40 newer received rows + 40 older sent rows: switching from Received to
    // Sent crosses multiple 16-row GUI patch turns with completely disjoint keys.
    for (int i = 0; i < 40; ++i) {
        auto recv = MakeRow(QStringLiteral("Recv-%1").arg(i, 2, 10, QLatin1Char('0')),
                            Transaction::RecvWithAddress, 2000 + i,
                            QStringLiteral("recv-%1").arg(i, 2, 10, QLatin1Char('0')));
        recv.net_amount_sat = 10'000 + i;
        rows.append(std::move(recv));
    }
    for (int i = 0; i < 40; ++i) {
        auto sent = MakeRow(QStringLiteral("Sent-%1").arg(i, 2, 10, QLatin1Char('0')),
                            Transaction::SendToAddress, 1000 + i,
                            QStringLiteral("sent-%1").arg(i, 2, 10, QLatin1Char('0')));
        sent.net_amount_sat = -(10'000 + i);
        rows.append(std::move(sent));
    }
    TestActivityModel source{env};
    source.setRows(rows);

    ActivityFilterProxyModel::Services services;
    services.post = env.post();
    services.automaticDateRefresh = false;
    ActivityFilterProxyModel proxy{services};
    proxy.setSourceModel(&source);
    proxy.setTypeFilter(ActivityFilterProxyModel::Received);
    QVERIFY(QTest::qWaitFor([&] {
        QCoreApplication::processEvents();
        env.drain();
        env.publishAll();
        return !proxy.busy() && proxy.hasApplied();
    }, 5000));
    QCOMPARE(proxy.rowCount(), 40);

    bool drained_to_zero{false};
    QString first_inserted_label;
    connect(&proxy, &QAbstractItemModel::rowsRemoved, this, [&] {
        if (proxy.rowCount() == 0) drained_to_zero = true;
    });
    connect(&proxy, &QAbstractItemModel::rowsInserted, this, [&](const QModelIndex&, int first, int) {
        if (first_inserted_label.isEmpty()) {
            first_inserted_label = proxy.index(first, 0).data(TransactionActivityModel::LabelRole).toString();
        }
    });

    proxy.setTypeFilter(ActivityFilterProxyModel::Sent);
    QVERIFY(QTest::qWaitFor([&] {
        QCoreApplication::processEvents();
        env.drain();
        env.publishAll();
        return !proxy.busy();
    }, 5000));
    QCOMPARE(proxy.rowCount(), 40);
    QVERIFY(!drained_to_zero);
    // The newest matching Sent row (Sent-39, timestamp 1039) must be inserted first.
    QCOMPARE(first_inserted_label, QStringLiteral("Sent-39"));
    QCOMPARE(proxy.index(0, 0).data(TransactionActivityModel::LabelRole).toString(), QStringLiteral("Sent-39"));
    proxy.close();
    env.drain();
    env.publishAll();
}

#ifdef BITCOINQML_NO_TEST_MAIN
#include <test/qt_test_registry.h>
BITCOINQML_REGISTER_QT_TEST(ActivityFilterProxyModelTests)
#else
QTEST_MAIN(ActivityFilterProxyModelTests)
#endif
#include <test_activityfilterproxymodel.moc>
