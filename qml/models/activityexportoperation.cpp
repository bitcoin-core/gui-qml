// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/models/activityexportoperation.h>
#include <qml/executor.h>
#include <qml/models/activitysnapshot.h>
#include <qml/retainedvalue.h>

#include <QUuid>
#include <QPointer>

#include <mutex>
#include <utility>

namespace {
struct ExportSource {
    mutable std::mutex mutex;
    std::shared_ptr<activityexport::Request> retained;
    std::shared_ptr<activityexport::Request> hold() const {
        std::lock_guard lock{mutex}; return retained;
    }
    void clear() {
        std::shared_ptr<activityexport::Request> disposed;
        { std::lock_guard lock{mutex}; disposed = std::move(retained); }
        // Drop the reserved alias, never the large request itself on GUI.
        disposed.reset();
    }
};
} // namespace

ActivityExportOperation::ActivityExportOperation(activityexport::Request request, activityexport::Files files,
    guithread::Post post, std::function<activityexport::Result(const activityexport::Request&)> writer, QObject* parent)
    : FileSaveOperation(parent), m_id(QUuid::createUuid().toString(QUuid::WithoutBraces)),
      m_revision(request.snapshot && request.snapshot->snapshot ? QString::number(request.snapshot->snapshot->revision) : QString{}), m_unit(request.unit)
{
    if (!request.snapshot || !files.utility || !files.value_cleanup || !post || !files.inspect || !files.install || !writer) {
        m_error = tr("This Activity export is no longer available."); return;
    }
    const auto make_request = [&request] { return std::make_unique<activityexport::Request>(std::move(request)); };
    auto retained = execution::RetainValues<activityexport::Request>(files.value_cleanup, make_request);
    if (!retained) { m_error = tr("Activity export cleanup is unavailable."); return; }
    const auto path = retained->path;
    auto source = std::make_shared<ExportSource>(); source->retained = std::move(retained);
    backup::Services services;
    services.post = std::move(post);
    services.utility = files.utility;
    services.available = files.available; services.wallet_name = [] { return std::string{"activity"}; };
    services.inspect = [inspect = files.inspect](const std::string& raw, const std::string&) {
        return inspect(QString::fromUtf8(raw.data(), static_cast<qsizetype>(raw.size())));
    };
    services.write = [source, install = std::move(files.install), writer](const backup::Proposal& target, bool approved) {
        const auto held = source->hold();
        if (!held) return backup::WriteResult{backup::Error::Transport};
        return install(target, approved, [held, writer](const std::string& stage) {
            auto request = *held;
            request.path = QString::fromUtf8(stage.data(), static_cast<qsizetype>(stage.size()));
            return writer(request).saved;
        });
    };
    services.outcome = [source, outcome = files.outcome, id = m_id, revision = m_revision, unit = m_unit](backup::Snapshot state) {
        source->clear(); // Native cleanup does not wait for GUI delivery or snapshot destruction.
        if (outcome) outcome({id, revision, unit, state.error,
            state.phase == backup::Phase::Succeeded, state.error >= backup::Error::None && state.error <= backup::Error::Transport && state.error != backup::Error::Unknown});
    };
    m_abandon = [source] { source->clear(); };
    services.abandon = m_abandon;
    m_policy = new BackupFileOperation(path, std::move(services), this);
    connect(m_policy, &FileSaveOperation::changed, this, &FileSaveOperation::changed);
}
ActivityExportOperation::~ActivityExportOperation() { disposeImpl(false); }
bool ActivityExportOperation::closedWithoutWrite() const
{
    return m_stopped && m_policy && m_policy->phase() < BackupFileOperation::Phase::Succeeded && m_policy->backend()->closedBeforeWrite();
}
BackupFileOperation::Phase ActivityExportOperation::phase() const { return closedWithoutWrite() ? BackupFileOperation::Phase::Closed : m_policy ? m_policy->phase() : BackupFileOperation::Phase::Failed; }
bool ActivityExportOperation::busy() const { return !closedWithoutWrite() && m_policy && m_policy->busy(); }
bool ActivityExportOperation::confirmationRequired() const { return !closedWithoutWrite() && m_policy && m_policy->confirmationRequired(); }
bool ActivityExportOperation::replacing() const { return m_policy && m_policy->replacing(); }
bool ActivityExportOperation::cancelled() const { return phase() == BackupFileOperation::Phase::Declined || phase() == BackupFileOperation::Phase::Closed; }
ActivityExportOperation::Error ActivityExportOperation::errorCode() const
{
    if (closedWithoutWrite()) return NoError;
    if (!m_policy) return Rejected;
    switch (m_policy->errorCode()) {
    case backup::Error::None: return NoError;
    case backup::Error::InvalidPath: return InvalidPath;
    case backup::Error::Inspection: return Inspection;
    case backup::Error::UnsupportedTarget: return UnsupportedTarget;
    case backup::Error::WalletFile: return WalletFile;
    case backup::Error::Staging: return Staging;
    case backup::Error::CoreBackup: return Write;
    case backup::Error::Changed: return Changed;
    case backup::Error::Install: return Install;
    case backup::Error::Unknown: return OutcomeUnknown;
    case backup::Error::Transport: return Rejected;
    }
    return OutcomeUnknown;
}
bool ActivityExportOperation::resultPresent() const { return !busy() && !confirmationRequired(); }
bool ActivityExportOperation::saved() const { return m_policy && m_policy->saved(); }
bool ActivityExportOperation::outcomeKnown() const { return !m_policy || errorCode() != OutcomeUnknown; }
QString ActivityExportOperation::finalPath() const { return m_policy ? m_policy->finalPath() : QString{}; }
QString ActivityExportOperation::error() const {
    if (!m_policy) return m_error;
    switch (errorCode()) {
    case NoError: return {};
    case InvalidPath: return tr("Choose a local CSV file.");
    case Inspection: return tr("The export destination could not be inspected.");
    case UnsupportedTarget: return tr("Choose a regular file as the export destination.");
    case WalletFile: return tr("Choose a file that is not a wallet.");
    case Staging: case Write: return tr("The Activity CSV could not be written.");
    case Changed: return tr("The destination changed after confirmation. Choose it again.");
    case Install: return tr("The Activity CSV could not be installed at its destination.");
    case OutcomeUnknown: return tr("The export may not have finished. Check the file.");
    case Rejected: return tr("The Activity export could not start. Try again.");
    }
    return {};
}
ActivityExportResult ActivityExportOperation::result() const
{
    return {m_id, m_revision, finalPath(), error(), m_unit, resultPresent(), saved(), cancelled(), outcomeKnown()};
}
bool ActivityExportOperation::start()
{
    if (m_stopped || std::exchange(m_started, true)) return false;
    if (!m_policy) { Q_EMIT changed(); return false; }
    const QPointer<ActivityExportOperation> guard{this};
    const bool started = m_policy->start();
    if (guard && m_stopped) dispose(); // A reentrant close may precede start's start acknowledgement.
    return started;
}
bool ActivityExportOperation::confirm() { return !m_stopped && m_policy && m_policy->confirm(); }
bool ActivityExportOperation::cancel() { return !m_stopped && m_policy && m_policy->cancel(); }
void ActivityExportOperation::dispose() { disposeImpl(true); }
void ActivityExportOperation::disposeImpl(bool notify)
{
    m_stopped = true;
    if (!m_policy) return;
    const QPointer<ActivityExportOperation> guard{this};
    const auto backend = m_policy->backend();
    const auto abandon = m_abandon;
    if (!m_started) { backend->abandonBeforeStart(); if (abandon) abandon(); if (notify && guard) Q_EMIT guard->changed(); return; }
    backend->dispose();
    // An accepted write keeps the source until its actual Native outcome.
    // Closed-before-write is an atomic backend fact, never a GUI phase guess.
    if (backend->closedBeforeWrite() && abandon) abandon();
    if (notify && guard) Q_EMIT guard->changed();
}
