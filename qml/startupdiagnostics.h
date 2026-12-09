// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#ifndef BITCOIN_QML_STARTUPDIAGNOSTICS_H
#define BITCOIN_QML_STARTUPDIAGNOSTICS_H

#include <qml/models/startupdiagnosticsmodel.h>
#include <qml/models/uipreferences.h>
#include <util/translation.h>

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class QQmlApplicationEngine;
class QQuickWindow;
class ArgsManager;

namespace startup {
using DiagnosticLoss = std::shared_ptr<std::atomic_bool>;
enum class DiagnosticOrigin { Native, Gui };
inline constexpr size_t GUI_DIAGNOSTIC_BYTES{16384};
bool RecordWarning(const std::shared_ptr<startupdiagnostics::Collection>& warnings,
                   const bilingual_str& message, DiagnosticOrigin origin, const DiagnosticLoss& loss);
struct DiagnosticCallbacks {
    std::function<std::shared_ptr<startupdiagnostics::Collection>()> create;
    std::function<void(const QString&)> critical;
};
struct ErrorMessage {
    QString summary;
    std::shared_ptr<const startupdiagnostics::Collection> details;
};
ErrorMessage PrepareError(const bilingual_str& message, DiagnosticOrigin origin,
                               const DiagnosticCallbacks& callbacks, const DiagnosticLoss& loss);

// The owner must be declared before its QQmlApplicationEngine: diagnostics
// outlive QML root destruction and singleton callbacks.
struct ErrorDetails {
    std::unique_ptr<StartupDiagnosticsModel> owned;
    StartupDiagnosticsModel* model{nullptr};
    std::optional<QString> replacement_message;
};
ErrorDetails PrepareErrorDetails(guithread::Post post, const QString& summary,
    std::shared_ptr<const startupdiagnostics::Collection> full_message,
    StartupDiagnosticsModel* existing, const DiagnosticLoss& loss, UiServices& diagnostics);
void RecordDisplayOutcome(const StartupDiagnosticsModel& details, const DiagnosticLoss& loss);
bool DeliverError(bool canceled, bool quitting, const std::function<bool()>& present);

enum class PreferencesPhase { BeforeWindow, ErrorDialog };
UiPreferencesStore* InstallPreferences(QQmlApplicationEngine& engine,
    execution::Executor& executor, execution::Queue queue_kind, guithread::Post post,
    UiPreferencesNamespace identity, PreferencesPhase phase);
void FinishPreferences(UiPreferencesStore* store, QQuickWindow* window);

struct SettingsWrite { bool success{false}; std::vector<std::string> errors; };
struct Migration {
    bool settings_changed{false};
    QString error;
    // Captured Native cleanup is accepted only after a successful target write.
    std::function<SettingsWrite()> complete{};
};
enum class PreparationOutcome { Ready, ConfigurationFailed, MigrationFailed, SettingsWriteFailed, BaseInitializationFailed };
// Native-only read/capture. Unlike common::InitConfig, this does not create
// directories or read/write the dynamic settings file. Its profile identity
// follows Core's config and chain selection before those mutation effects.
struct ProfileIdentity {
    QString directory;
    QString network;
    bool operator==(const ProfileIdentity&) const = default;
};
ProfileIdentity ReadProfileIdentity(ArgsManager& args);
ProfileIdentity CurrentProfileIdentity(const ArgsManager& args);
struct PreparationCallbacks {
    std::function<bool()> configure;
    std::function<Migration()> migrate;
    std::function<SettingsWrite()> write_settings;
    std::function<void(const bilingual_str&, const std::vector<std::string>&)> error;
    std::function<void()> initialize_logging;
    std::function<void()> make_node, make_chain;
    std::function<bool()> initialize_base;
    std::function<bool()> reset_requested;
    std::function<bool()> reset_window_settings;
    std::function<void(const bilingual_str&)> warning;
    // Optional for existing synchronous consumers. The async transport path
    // binds this to its captured identity and checks it after InitConfig,
    // before migration/base initialization. This is not an atomic config-file
    // transaction: InitConfig itself can already have written settings.
    std::function<bool()> profile_matches{};
};
PreparationOutcome PrepareNode(const PreparationCallbacks& callbacks);
struct WindowSettingsCallbacks {
    std::function<void(const QString&)> remove;
    std::function<bool()> sync;
};
bool ResetWindowSettings(const WindowSettingsCallbacks& callbacks);
} // namespace startup
#endif // BITCOIN_QML_STARTUPDIAGNOSTICS_H
