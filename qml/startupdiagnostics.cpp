// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/startupdiagnostics.h>

#include <chainparamsbase.h>
#include <common/args.h>
#include <util/fs.h>

#include <QEventLoop>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace startup {
namespace {
void MarkLost(const DiagnosticLoss& loss) { if (loss) *loss = true; }
bool Bounded(DiagnosticOrigin origin, const std::string& text)
{
    return origin == DiagnosticOrigin::Gui && text.size() > GUI_DIAGNOSTIC_BYTES;
}
QString Capture(const std::string& text, DiagnosticOrigin origin)
{
    return origin == DiagnosticOrigin::Gui
        ? QString::fromUtf8(text.data(), static_cast<qsizetype>(std::min(text.size(), GUI_DIAGNOSTIC_BYTES)))
        : QString::fromStdString(text);
}
}
bool RecordWarning(const std::shared_ptr<startupdiagnostics::Collection>& warnings,
                   const bilingual_str& message, DiagnosticOrigin origin, const DiagnosticLoss& loss)
{
    if (!warnings) { MarkLost(loss); return false; }
    auto warning = Capture(message.translated, origin);
    if (Bounded(origin, message.translated)) {
        MarkLost(loss);
        warning += QStringLiteral(" ") + QObject::tr("[complete warning rejected: Core startup work ran on GUI]");
    }
    const bool accepted = warnings->append(std::move(warning), true);
    if (!accepted) MarkLost(loss);
    return accepted;
}
ErrorMessage PrepareError(const bilingual_str& message, DiagnosticOrigin origin,
                               const DiagnosticCallbacks& callbacks, const DiagnosticLoss& loss)
{
    if (!callbacks.create || !callbacks.critical) throw std::invalid_argument{"Missing startup diagnostic port"};
    auto details = callbacks.create();
    const auto prepared = Capture(message.translated, origin);
    if (details && !details->append(prepared, false)) details.reset();
    if (!details) MarkLost(loss);
    else details->seal();
    if (Bounded(origin, message.translated)) MarkLost(loss);
    callbacks.critical(Capture(message.original, origin));
    const QString summary = prepared.left(static_cast<qsizetype>(GUI_DIAGNOSTIC_BYTES))
        + (Bounded(origin, message.translated)
            ? QStringLiteral(" ") + QObject::tr("[complete error rejected: Core startup work ran on GUI]") : QString{})
        + (!details ? QStringLiteral(" ") + QObject::tr("[full error not available: too many messages]") : QString{});
    return {summary, std::move(details)};
}
ErrorDetails PrepareErrorDetails(guithread::Post post, const QString& summary,
    std::shared_ptr<const startupdiagnostics::Collection> full_message,
    StartupDiagnosticsModel* existing, const DiagnosticLoss& loss, UiServices& diagnostics)
{
    ErrorDetails result;
    result.model = existing;
    if (!existing) {
        result.owned = std::make_unique<StartupDiagnosticsModel>(std::move(post), diagnostics);
        result.model = result.owned.get();
        if (full_message) result.model->attachEntry(std::move(full_message));
        if (!result.model->project(false, summary, {}, {}, false)) {
            MarkLost(loss);
            result.replacement_message = result.model->error();
        }
    }
    return result;
}
void RecordDisplayOutcome(const StartupDiagnosticsModel& details, const DiagnosticLoss& loss)
{
    if (loss && !details.error().isEmpty()) *loss = true;
}
bool DeliverError(bool canceled, bool quitting, const std::function<bool()>& present)
{
    if (canceled || quitting) return false;
    return present();
}
UiPreferencesStore* InstallPreferences(QQmlApplicationEngine& engine,
    execution::Executor& executor, execution::Queue queue_kind, guithread::Post post,
    UiPreferencesNamespace identity, PreferencesPhase phase)
{
    auto* store = new UiPreferencesStore{&executor, queue_kind, std::move(post), std::move(identity), &engine};
    engine.rootContext()->setContextProperty("uiPreferencesStore", store);
    QEventLoop ready;
    QObject::connect(store, &UiPreferencesStore::stateChanged, &ready, &QEventLoop::quit);
    store->start();
    // Error producers may already be awaiting this GUI callback on Native.
    while (phase == PreferencesPhase::BeforeWindow && !store->ready() && store->error().isEmpty()) ready.exec();
    return store;
}
void FinishPreferences(UiPreferencesStore* store, QQuickWindow* window)
{
    if (!store) return;
    if (window) window->contentItem()->setEnabled(false);
    store->close();
    QEventLoop phase;
    bool drained{false};
    store->whenDrained([&] { drained = true; phase.quit(); });
    while (!drained) phase.exec();
}
PreparationOutcome PrepareNode(const PreparationCallbacks& callbacks)
{
    if (!callbacks.configure || !callbacks.migrate || !callbacks.write_settings || !callbacks.error
        || !callbacks.initialize_logging || !callbacks.make_node || !callbacks.make_chain || !callbacks.initialize_base
        || !callbacks.reset_requested || !callbacks.reset_window_settings || !callbacks.warning)
        throw std::invalid_argument{"Missing node preparation port"};
    if (!callbacks.configure()) return PreparationOutcome::ConfigurationFailed;
    if (callbacks.profile_matches && !callbacks.profile_matches()) {
        callbacks.error(Untranslated("The startup settings changed after the request arrived. Restart with the intended data directory and network."), {});
        return PreparationOutcome::ConfigurationFailed;
    }
    const auto migration = callbacks.migrate();
    if (!migration.error.isEmpty()) {
        callbacks.error(Untranslated(migration.error.toStdString()), {});
        return PreparationOutcome::MigrationFailed;
    }
    if (migration.settings_changed) {
        const auto written = callbacks.write_settings();
        if (!written.success) {
            callbacks.error(_("Settings file could not be written"), written.errors);
            return PreparationOutcome::SettingsWriteFailed;
        }
    }
    if (migration.complete) {
        const auto completed = migration.complete();
        if (!completed.success) {
            callbacks.error(_("Legacy settings migration could not be completed"), completed.errors);
            return PreparationOutcome::MigrationFailed;
        }
    }
    callbacks.initialize_logging();
    callbacks.make_node();
    callbacks.make_chain();
    if (!callbacks.initialize_base()) return PreparationOutcome::BaseInitializationFailed;
    if (callbacks.reset_requested() && !callbacks.reset_window_settings())
        callbacks.warning(Untranslated(QObject::tr("Unable to save window settings after reset.").toStdString()));
    return PreparationOutcome::Ready;
}
ProfileIdentity CurrentProfileIdentity(const ArgsManager& args)
{
    // Resolve an existing symlink prefix without creating a missing network
    // directory. All filesystem work stays in the caller's Native effect.
    return {QString::fromStdString(fs::PathToString(fs::weakly_canonical(args.GetDataDirNet()))),
        QString::fromStdString(args.GetChainTypeString())};
}
ProfileIdentity ReadProfileIdentity(ArgsManager& args)
{
    if (!CheckDataDirOption(args)) throw std::runtime_error{"The selected data directory does not exist."};
    std::string error;
    if (!args.ReadConfigFiles(error, true)) throw std::runtime_error{error};
    SelectBaseParams(args.GetChainType());
    return CurrentProfileIdentity(args);
}
bool ResetWindowSettings(const WindowSettingsCallbacks& callbacks)
{
    if (!callbacks.remove || !callbacks.sync) throw std::invalid_argument{"Missing window settings port"};
    for (const auto* key : {"fHideTrayIcon", "fMinimizeToTray", "fMinimizeOnClose"}) callbacks.remove(QString::fromLatin1(key));
    return callbacks.sync();
}
} // namespace startup
