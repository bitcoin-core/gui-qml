// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/models/walletlifecycleoperation.h>
#include <qml/models/walletmodel.h>
#include <QScopeGuard>
#include <QQmlEngine>
#include <utility>
#include <limits>
#include <algorithm>

namespace {
// A read-only terminal snapshot over the legacy Open writer's exact result.
// It does not accept a second command, retain a backend handle, or call Core.
class OpenNoticeService final : public walletcreation::OperationService {
public:
    OpenNoticeService(walletcreation::Snapshot value, QString text, std::shared_ptr<const void> lifetime) : frame(std::move(value)), warnings(std::move(text)), owner(std::move(lifetime)) {}
    void start() override {} void cancel() override {} void detach() override {}
    walletcreation::Snapshot snapshot() const override { return frame; }
    QString errorText() const override { return {}; }
    QString warningText() const override { return warnings; }
    walletopening::NativeEvents watcherForLoad() const override { return {}; }
    walletloading::TakeWallet walletForLoad() const override { return {}; }
    void updateConsumed(walletloading::Availability, QString) override {}
    void recheckLoad() override {}
private:
    const walletcreation::Snapshot frame;
    const QString warnings;
    const std::shared_ptr<const void> owner;
};
} // namespace
WalletLifecycleOperation::WalletLifecycleOperation(Services services) : QObject(nullptr), m_services(std::move(services)), m_kind(Open) {}
WalletLifecycleOperation* WalletLifecycleOperation::OpenNotice(Services services, quint64 id, QString target, QString warnings, std::shared_ptr<const void> lifetime, WalletModel* wallet)
{
    const QPointer<QObject> parent = services.parent_view;
    const QPointer<WalletModel> exact{wallet};
    auto* model = new WalletLifecycleOperation(std::move(services));
    model->m_request.id = id; model->m_snapshot.target_id = std::move(target); model->m_snapshot.phase = walletcreation::Phase::Succeeded;
    model->m_snapshot.outcome_known = true; model->m_snapshot.result.result_id = QString::number(id) + QStringLiteral(":opened");
    model->m_snapshot.result.wallet_id = model->m_snapshot.target_id; model->m_snapshot.result.effect = WalletLifecycleOperationResult::WalletOpened;
    model->m_snapshot.result.warnings = {warnings.left(1024)}; model->m_snapshot.result.warnings_truncated = warnings.size() > 1024;
    model->m_owner = model->m_services.native.retain<OpenNoticeService>(
        [frame = model->m_snapshot, warnings = std::move(warnings), lifetime = std::move(lifetime)]() mutable { return std::make_unique<OpenNoticeService>(std::move(frame), std::move(warnings), std::move(lifetime)); });
    if (model->m_owner) model->m_warnings.bind(model->m_owner);
    else {
        model->m_snapshot.error = {QStringLiteral("WarningDetailsUnavailable"), tr("Full warning details could not be shown. Read debug.log before closing the wallet."), {}, {}};
        model->m_snapshot.error_title = tr("Wallet opened with warnings"); model->m_snapshot.error_description = model->m_snapshot.error.message;
    }
    model->m_result_wallet = exact; model->m_finished = true;
    if (exact) { model->m_available = connect(exact, &WalletModel::availableChanged, model, &WalletLifecycleOperation::changed); model->m_destroyed = connect(exact, &QObject::destroyed, model, &WalletLifecycleOperation::changed); }
    if (parent) model->setParent(parent);
    QQmlEngine::setObjectOwnership(model, QQmlEngine::CppOwnership);
    return model;
}

WalletLifecycleOperation* WalletLifecycleOperation::OpenFailure(Services services, quint64 id, QString target, const QString& error)
{
    const QPointer<QObject> parent = services.parent_view;
    auto* model = new WalletLifecycleOperation(std::move(services));
    model->m_request.id = id; model->m_snapshot.target_id = std::move(target); model->m_snapshot.phase = walletcreation::Phase::Failed;
    model->m_snapshot.outcome_known = true; model->m_snapshot.result.effect = WalletLifecycleOperationResult::NoEffect;
    model->m_snapshot.error = {QStringLiteral("OpenFailed"), error.left(1024), {}, {}};
    model->m_snapshot.error_title = tr("Failed to open wallet"); model->m_snapshot.error_description = model->m_snapshot.error.message;
    // The bounded message is the whole report: no Native value is retained.
    model->m_finished = true;
    if (parent) model->setParent(parent);
    QQmlEngine::setObjectOwnership(model, QQmlEngine::CppOwnership);
    return model;
}

WalletLifecycleOperationText::WalletLifecycleOperationText(bool warning, QObject* parent) : QAbstractListModel(parent), m_warning(warning) {}
QString WalletLifecycleOperationText::text() const { return m_owner ? m_warning ? m_owner->warningText() : m_owner->errorText() : QString{}; }
int WalletLifecycleOperationText::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : int((text().size() + 1023) / 1024); }
QVariant WalletLifecycleOperationText::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount() || (role != Qt::DisplayRole && role != Qt::UserRole && role != Qt::UserRole + 1)) return {};
    return text().mid(index.row() * 1024, 1024);
}
QHash<int, QByteArray> WalletLifecycleOperationText::roleNames() const { return {{Qt::UserRole + 1, "content"}}; }
void WalletLifecycleOperationText::bind(std::shared_ptr<walletcreation::OperationService> owner) { m_owner = std::move(owner); }
void WalletLifecycleOperationText::refresh() { const QPointer<WalletLifecycleOperationText> guard{this}; beginResetModel(); if (guard) endResetModel(); }
WalletLifecycleOperation* WalletLifecycleOperation::Make(Services services, walletcreation::Request request)
{
    if (!request.id) request.id = services.native.creation_guard->allocate();
    if (!request.transport_error.empty()) { request.submitted_name = request.submitted_name.left(1024); request.extended_public_key.clear(); }
    return new WalletLifecycleOperation(std::move(services), std::move(request));
}
WalletLifecycleOperation* WalletLifecycleOperation::Make(Services services, walletrestoration::Request request)
{
    if (!request.id) request.id = services.native.creation_guard->allocate();
    return new WalletLifecycleOperation(std::move(services), std::move(request));
}
WalletLifecycleOperation::WalletLifecycleOperation(Services services, walletrestoration::Request request)
    : QObject(nullptr), m_services(std::move(services)), m_kind(request.kind == walletrestoration::Kind::Restore ? Restore : Migrate), m_source(request.source.left(32768))
{
    m_request.id = request.id; m_request.submitted_name = m_source; m_request.encrypt = false;
    const QPointer<QObject> parent{m_services.parent_view}; const bool needs_parent = parent != nullptr;
    QQmlEngine::setObjectOwnership(this, QQmlEngine::JavaScriptOwnership);
    const auto rejected = [this, parent](WalletLifecycleOperationError error) {
        m_accepted = false; m_snapshot.phase = walletcreation::Phase::Rejected; m_snapshot.error = std::move(error); m_snapshot.error_title = tr("Wallet operation could not start"); m_snapshot.error_description = m_snapshot.error.message; m_snapshot.outcome_known = true;
        m_snapshot.result.result_id = operationId() + QStringLiteral(":rejected"); m_snapshot.result.outcome_known = true;
        m_services.native.creation_guard->uiUpdated(m_request.id);
        if (m_reservation) { m_reservation->backend_release->release(); m_services.publisher->finishCreation(m_reservation); m_reservation.reset(); }
        m_services.native.open_names.reset(); m_services.publisher.reset();
        if (parent) { setParent(parent); QQmlEngine::setObjectOwnership(this, QQmlEngine::CppOwnership); }
    };
    if (!request.transport_error.empty()) { rejected(request.transport_error); return; }
    if (!request.id) { rejected({QStringLiteral("IdentityExhausted"), tr("Restart the app before another wallet action."), {}, {}}); return; }
    if (request.source.size() > 32768) { rejected({QStringLiteral("SizeLimit"), tr("This wallet input is too long. Nothing was changed."), {}, {}}); return; }
    const bool needs_start = request.kind == walletrestoration::Kind::Restore || request.confirmed;
    m_accepted = !needs_start || m_services.native.creation_guard->request(request.id);
    if (!m_accepted) { rejected({QStringLiteral("Busy"), tr("Wait for the current wallet operation to finish."), {}, {}}); return; }
    if (needs_start) m_reservation = m_services.publisher ? m_services.publisher->reserveCreation() : nullptr;
    if ((needs_start && !m_reservation) || (needs_parent && !parent)) { rejected({QStringLiteral("LoadUnavailable"), tr("The wallet action could not start. Nothing was changed."), {}, {}}); return; }
    const QPointer<WalletLifecycleOperation> guard{this};
    m_owner = walletrestoration::Service::Make(m_services.native, std::move(request), [guard, post = m_services.native.gui_post] { post([guard] { if (guard) guard->publish(); }); },
        m_reservation ? m_reservation->backend_release : nullptr, m_reservation ? m_reservation->load_watcher : nullptr);
    if (!m_owner) { rejected({QStringLiteral("TransportRejected"), tr("The wallet action could not start. Nothing was changed."), {}, {}}); return; }
    if (parent) { setParent(parent); QQmlEngine::setObjectOwnership(this, QQmlEngine::CppOwnership); }
    m_errors.bind(m_owner); m_warnings.bind(m_owner);
}
WalletLifecycleOperation::WalletLifecycleOperation(Services services, walletcreation::Request request)
    : QObject(nullptr), m_services(std::move(services)), m_request(std::move(request))
{
    auto native_request = m_request;
    m_request.passphrase.reset(); m_request.confirmation.reset();
    const QPointer<QObject> parent_view{m_services.parent_view};
    const bool needs_parent = parent_view != nullptr;
    QQmlEngine::setObjectOwnership(this, QQmlEngine::JavaScriptOwnership);
    const auto rejected_snapshot = [this, parent_view] {
        if (m_reservation) {
            m_reservation->backend_release->release();
            if (m_services.publisher) m_services.publisher->finishCreation(m_reservation);
            m_reservation.reset();
        }
        // A refused request owns no Native resource or recheck right.
        // Keep its small diagnostic handle, not a hold on the live manager.
        m_services.native.open_names.reset(); m_services.publisher.reset();
        m_snapshot.outcome_known = true; m_snapshot.result.outcome_known = true;
        m_snapshot.result.result_id = operationId() + QStringLiteral(":rejected");
        m_snapshot.target_id.clear();
        if (parent_view) { setParent(parent_view); QQmlEngine::setObjectOwnership(this, QQmlEngine::CppOwnership); }
    };
    m_snapshot.target_id = m_request.submitted_name;
    m_accepted = m_request.transport_error.empty() && m_request.id && m_services.native.creation_guard->request(m_request.id);
    if (!m_accepted) {
        m_snapshot.phase = walletcreation::Phase::Rejected;
        if (!m_request.transport_error.empty()) {
            m_snapshot.error = m_request.transport_error;
        } else if (!m_request.id) {
            m_snapshot.error = {QStringLiteral("IdentityExhausted"), tr("Restart the app before creating another wallet."), {}, {}};
        } else {
            m_snapshot.error = {QStringLiteral("Busy"), tr("Wait for the current wallet operation to finish."), {}, {}};
        }
        rejected_snapshot(); return;
    }
    if (m_services.publisher) m_reservation = m_services.publisher->reserveCreation();
    if (!m_reservation || (needs_parent && !parent_view)) {
        m_accepted = false; m_services.native.creation_guard->uiUpdated(m_request.id);
        m_snapshot.phase = walletcreation::Phase::Rejected;
        m_snapshot.error = {QStringLiteral("LoadUnavailable"), tr("Wallet creation could not start. No wallet was created."), {}, {}};
        rejected_snapshot(); return;
    }
    const QPointer<WalletLifecycleOperation> guard{this};
    m_owner = walletcreation::Service::Make(m_services.native, std::move(native_request),
        [guard, post = m_services.native.gui_post] { post([guard] { if (guard) guard->publish(); }); }, m_reservation->backend_release, m_reservation->load_watcher);
    if (!m_owner) {
        m_accepted = false; m_services.native.creation_guard->uiUpdated(m_request.id);
        m_snapshot.phase = walletcreation::Phase::Rejected;
        m_snapshot.error = {QStringLiteral("TransportRejected"), tr("Wallet creation could not start. No wallet was created."), {}, {}};
    }
    if (!m_owner) { rejected_snapshot(); return; }
    if (parent_view) { setParent(parent_view); QQmlEngine::setObjectOwnership(this, QQmlEngine::CppOwnership); }
    else if (needs_parent) { if (m_owner) m_owner->detach(); m_accepted = false; m_services.native.creation_guard->uiUpdated(m_request.id); }
    m_errors.bind(m_owner); m_warnings.bind(m_owner);
}
WalletLifecycleOperation::~WalletLifecycleOperation()
{
    if (m_owner) m_owner->detach();
    if (m_reservation && m_services.publisher) m_services.publisher->finishCreation(m_reservation);
}
void WalletLifecycleOperation::start()
{
    if (!m_accepted || !m_owner || m_closed) return;
    const QPointer<WalletLifecycleOperation> guard{this}; const auto owner = m_owner;
    Q_EMIT activated(this);
    if (guard && !m_closed) owner->start(); else owner->detach();
}
void WalletLifecycleOperation::close()
{
    if (std::exchange(m_closed, true)) return;
    if (m_owner) {
        m_snapshot = m_owner->snapshot();
        m_owner->detach();
        if (walletcreation::Busy(m_snapshot.phase)) {
            m_snapshot.phase = walletcreation::Phase::Uncertain; m_snapshot.outcome_known = false;
            m_snapshot.error = {QStringLiteral("OperationClosed"), tr("The window closed before the wallet action finished. Check the wallet directory before trying again."), {}, {}};
        }
    }
    m_errors.bind({}); m_warnings.bind({}); m_owner.reset();
    m_reservation.reset(); m_services.publisher.reset(); m_services.native.open_names.reset();
}
WalletModel* WalletLifecycleOperation::resultWallet() const { return m_result_wallet; }
QQmlListProperty<WalletModel> WalletLifecycleOperation::resultWallets()
{
    return {this, this, nullptr, [](QQmlListProperty<WalletModel>* value) -> qsizetype { const auto* model = static_cast<WalletLifecycleOperation*>(value->data); return qsizetype(model->m_result_wallets.size()) + (model->m_result_wallet ? 1 : 0); },
        [](QQmlListProperty<WalletModel>* value, qsizetype index) -> WalletModel* { const auto* model = static_cast<WalletLifecycleOperation*>(value->data); if (model->m_result_wallet) { if (!index) return model->m_result_wallet; --index; } return index >= 0 && size_t(index) < model->m_result_wallets.size() ? model->m_result_wallets[size_t(index)].data() : nullptr; }, nullptr};
}
bool WalletLifecycleOperation::canOpenResult() const
{
    return !m_closed && (phase() == Succeeded || phase() == Partial) && m_result_wallet && m_result_wallet->available() && m_services.publisher && m_services.publisher->containsExact(m_result_wallet);
}
bool WalletLifecycleOperation::canRecheck() const
{
    return !m_closed && phase() == Partial && !m_rechecked && m_reservation && m_owner && m_owner->recheckAvailable()
        && !m_reservation->load_watcher->failed() && !m_services.native.creation_guard->creationPending() && !m_services.native.creation_guard->legacyBusy();
}
QString WalletLifecycleOperation::errorText() const { return m_owner ? m_owner->errorText() : m_snapshot.error.message; }
QString WalletLifecycleOperation::warningText() const { return m_owner ? m_owner->warningText() : QString{}; }
void WalletLifecycleOperation::publish()
{
    if (m_closed || !m_owner || m_publishing) return;
    const auto frame = m_owner->snapshot();
    if (frame.revision <= m_snapshot.revision) return;
    const QPointer<WalletLifecycleOperation> guard{this};
    m_publishing = true;
    const auto restore = qScopeGuard([guard] { if (guard) guard->m_publishing = false; });
    m_snapshot = frame; m_command_pending = false;
    if (frame.update_requested && frame.phase == walletcreation::Phase::Opening && !m_update_in_flight) {
        m_update_in_flight = true;
        std::vector<walletloading::Availability> values;
        QString error;
        const auto count = m_owner->loadCount();
        for (size_t index = 0; index < count && index < 3; ++index) {
            auto published = m_services.publisher ? m_services.publisher->publishWithLifetime(m_reservation, m_owner->loadWallet(index), m_owner->loadName(index), m_owner->loadWatcherEntry(index), m_owner->publicationRelease(index)) : walletloading::Result{};
            if (!guard) return;
            if (m_owner->loadPrimary(index)) {
                if (m_result_wallet && published.wallet && m_result_wallet != published.wallet) published = {{}, walletloading::Availability::Unavailable, tr("Finish with this wallet result before opening another wallet.")};
                else if (!m_result_wallet && published.wallet) {
                    m_result_wallet = published.wallet;
                    m_available = connect(published.wallet, &WalletModel::availableChanged, this, &WalletLifecycleOperation::changed);
                    m_destroyed = connect(published.wallet, &QObject::destroyed, this, &WalletLifecycleOperation::changed);
                }
            } else if (published.wallet) {
                if (std::find(m_result_wallets.begin(), m_result_wallets.end(), published.wallet) == m_result_wallets.end()) {
                    m_result_wallets.push_back(published.wallet);
                    connect(published.wallet, &WalletModel::availableChanged, this, &WalletLifecycleOperation::changed);
                    connect(published.wallet, &QObject::destroyed, this, &WalletLifecycleOperation::changed);
                }
            }
            values.push_back(published.availability);
            if (!published.error.isEmpty()) { if (!error.isEmpty()) error += QLatin1Char('\n'); error += published.error; }
        }
        m_owner->updatesConsumed(std::move(values), std::move(error));
    }
    if (m_snapshot.rejected_command != m_last_rejected && !m_snapshot.rejected_command.isEmpty()) {
        m_last_rejected = m_snapshot.rejected_command; Q_EMIT commandRejected(m_last_rejected, m_snapshot.command_error); if (!guard) return;
    }
    if (phase() == AwaitingConfirmation || phase() == AwaitingPassphrase) {
        m_errors.refresh(); if (!guard) return;
        if (m_reservation && m_services.publisher) m_services.publisher->finishCreation(m_reservation);
        if (!guard) return;
        m_reservation.reset(); m_update_in_flight = false;
        m_services.native.creation_guard->uiUpdated(m_request.id);
    }
    if ((phase() == AwaitingConfirmation || phase() == AwaitingPassphrase) && (!m_prompt || m_prompt->promptId() != m_snapshot.prompt_id)) {
        m_prompt = new WalletLifecycleOperationPrompt(this, m_snapshot.prompt_id, phase() == AwaitingPassphrase ? WalletLifecycleOperationPrompt::Passphrase : WalletLifecycleOperationPrompt::Confirmation);
        if (phase() == AwaitingPassphrase) m_passphrase_prompt = m_prompt; else m_confirmation_prompt = m_prompt;
        m_prompts.push_back(m_prompt); Q_EMIT promptsChanged(); if (!guard) return;
    }
    if (m_prompt) m_prompt->refresh();
    if (!guard) return;
    if (terminal()) {
        m_errors.refresh(); if (!guard) return;
        m_warnings.refresh(); if (!guard) return;
        if (!m_finished) { m_finished = true; Q_EMIT finished(operationId(), m_snapshot.result.result_id); if (!guard) return; }
        if (m_reservation && m_services.publisher) m_services.publisher->finishCreation(m_reservation);
        if (!guard) return;
        m_services.native.creation_guard->uiUpdated(m_request.id);
        m_publishing = false; // Idle may accept a successor after terminal delivery.
    }
    Q_EMIT changed();
}
WalletActionResult WalletLifecycleOperation::reject(const char* command, const QString& message)
{
    WalletActionResult action_result{operationId() + QLatin1Char(':') + QString::fromLatin1(command), false,
        {QStringLiteral("UnsupportedTransition"), message, {}, {}}};
    Q_EMIT commandRejected(action_result.command_id, action_result.error); return action_result;
}
WalletActionResult WalletLifecycleOperation::cancel()
{
    if (m_closed || !canCancel()) return reject("cancel", tr("This wallet change has already started and cannot be cancelled."));
    m_owner->cancel(); return {operationId() + QStringLiteral(":cancel"), true, {}};
}
WalletActionResult WalletLifecycleOperation::retry()
{
    return reject("retry", tr("Edit the creation form and submit a new operation. A created wallet must not be created again."));
}
WalletActionResult WalletLifecycleOperation::recheck()
{
    if (!canRecheck() || !m_services.native.creation_guard->request(m_request.id)) return reject("recheck", tr("This result cannot be checked now."));
    const QPointer<WalletLifecycleOperation> guard{this};
    const auto owner = m_owner; const auto services = m_services; const auto id = m_request.id; const QString command = operationId() + QStringLiteral(":recheck");
    const auto previous_req_id = m_reservation; const bool new_req_id = owner->recheckNeedsHandle();
    if (new_req_id) {
        auto request_id = services.publisher ? services.publisher->reserveCreation() : nullptr;
        if (!guard || m_closed) {
            services.native.creation_guard->uiUpdated(id);
            if (request_id) { request_id->backend_release->release(); services.publisher->finishCreation(request_id); }
            return {command, false, {QStringLiteral("Closed"), tr("The operation view closed."), {}, {}}};
        }
        if (!request_id) { services.native.creation_guard->uiUpdated(id); return reject("recheck", tr("The wallet could not be shown. Try again.")); }
        m_reservation = std::move(request_id);
    }
    const auto request_id = m_reservation;
    const bool previous_finished = m_finished;
    m_command_pending = true; m_finished = false; m_update_in_flight = false;
    Q_EMIT activated(this);
    if (!guard || m_closed) {
        services.native.creation_guard->uiUpdated(id);
        if (new_req_id && request_id) { request_id->backend_release->release(); services.publisher->finishCreation(request_id); }
        return {command, false, {QStringLiteral("Closed"), tr("The operation view closed."), {}, {}}};
    }
    const auto started = services.native.post(execution::Queue::Utility, [owner, request_id] { owner->recheckWithLoad(request_id->backend_release, request_id->load_watcher); });
    if (!started) {
        m_command_pending = false; m_finished = previous_finished; m_reservation = previous_req_id;
        services.native.creation_guard->uiUpdated(id);
        if (new_req_id && request_id) { request_id->backend_release->release(); services.publisher->finishCreation(request_id); }
        if (guard && !m_closed) Q_EMIT changed();
        if (guard && !m_closed) return reject("recheck", tr("The status check could not start. Try again."));
        return {command, false, {QStringLiteral("TransportRejected"), tr("The status check could not start. Try again."), {}, {}}};
    }
    m_rechecked = true; m_acknowledged = false;
    return {command, true, {}};
}
WalletActionResult WalletLifecycleOperation::acknowledge(const QString& result_id)
{
    if (!canAcknowledge() || result_id != m_snapshot.result.result_id) return reject("acknowledge", tr("This answer does not belong to the current result."));
    m_acknowledged = true; Q_EMIT changed(); return {operationId() + QStringLiteral(":acknowledge"), true, {}};
}

WalletActionResult WalletLifecycleOperation::answerPrompt(const QString& prompt_id, const QString& secret, bool passphrase)
{
    if (m_closed || !m_owner) return reject("answer", tr("This wallet operation is closed."));
    const QPointer<WalletLifecycleOperation> guard{this};
    const auto owner = m_owner; const auto services = m_services; const auto id = m_request.id;
    const auto frame = owner->snapshot();
    if (frame.prompt_id != prompt_id || (frame.phase != walletcreation::Phase::AwaitingConfirmation && frame.phase != walletcreation::Phase::AwaitingPassphrase)) return reject("answer", tr("This answer is for a question that is no longer open."));
    if (passphrase != (frame.phase == walletcreation::Phase::AwaitingPassphrase) || (passphrase && secret.isEmpty())) return reject("answer", tr("Use the response requested by this wallet prompt."));
    if (m_command_revision == std::numeric_limits<quint64>::max()) return reject("answer", tr("Restart the app to keep using this wallet."));
    const QString command = operationId() + QStringLiteral(":answer:") + QString::number(++m_command_revision);
    if (!services.native.creation_guard->request(id)) return reject("answer", tr("Wait for the current wallet operation to finish."));
    const auto closed = [&] { return WalletActionResult{command, false, {QStringLiteral("Closed"), tr("The window closed before the answer was sent."), {}, {}}}; };
    secretinput::Captured captured;
    if (passphrase) {
        auto input = services.native.capture(secret);
        if (!guard || m_closed) { services.native.creation_guard->uiUpdated(id); return closed(); }
        if (!input) { services.native.creation_guard->uiUpdated(id); return reject("answer", tr("The password could not be used. Nothing was changed.")); }
        captured = std::move(input.input);
    }
    auto request_id = services.publisher ? services.publisher->reserveCreation() : nullptr;
    if (!guard || m_closed) {
        services.native.creation_guard->uiUpdated(id);
        if (request_id) { request_id->backend_release->release(); services.publisher->finishCreation(request_id); }
        return closed();
    }
    if (!request_id) { services.native.creation_guard->uiUpdated(id); return reject("answer", tr("The wallet action could not start. Nothing was changed.")); }
    m_reservation = request_id; m_update_in_flight = false; m_command_pending = true;
    Q_EMIT activated(this);
    if (!guard || m_closed) { request_id->backend_release->release(); services.native.creation_guard->uiUpdated(id); services.publisher->finishCreation(request_id); return closed(); }
    const auto started = services.native.post(execution::Queue::Utility, [owner, command, prompt_id, request_id, captured = std::move(captured)]() mutable {
        owner->answer(command, prompt_id, request_id->backend_release, request_id->load_watcher, std::move(captured));
    });
    if (!started) {
        services.native.creation_guard->uiUpdated(id); request_id->backend_release->release();
        if (guard && !m_closed) { m_reservation.reset(); m_command_pending = false; }
        services.publisher->finishCreation(request_id);
        if (guard && !m_closed) Q_EMIT changed();
        return guard && !m_closed ? reject("answer", tr("Your answer could not be sent to the wallet. The question is still open.")) : WalletActionResult{command, false, {QStringLiteral("TransportRejected"), tr("Your answer could not be sent to the wallet."), {}, {}}};
    }
    return {command, true, {}};
}
WalletLifecycleOperationPrompt::WalletLifecycleOperationPrompt(WalletLifecycleOperation* operation, QString id, Kind kind) : QObject(operation), m_operation(operation), m_id(std::move(id)), m_kind(kind)
{
    connect(operation, &WalletLifecycleOperation::commandRejected, this, [this](const QString&, const WalletLifecycleOperationError& error) { m_submission_error = error; m_submitting = false; Q_EMIT changed(); });
}
QString WalletLifecycleOperationPrompt::promptId() const { return m_id; }
QString WalletLifecycleOperationPrompt::operationId() const { return m_operation->operationId(); }
WalletLifecycleOperationPrompt::Kind WalletLifecycleOperationPrompt::kind() const { return m_kind; }
QString WalletLifecycleOperationPrompt::title() const { return kind() == Passphrase ? tr("Enter wallet password") : tr("Wallet update required"); }
QString WalletLifecycleOperationPrompt::message() const
{
    const auto name = m_operation->targetWalletId().isEmpty() ? tr("Default wallet") : m_operation->targetWalletId().left(1024);
    auto message = kind() == Passphrase ? tr("Enter the password for %1. It is used only for this action.").arg(name) : tr("Update the legacy wallet %1 to the current format. Core will preserve a recovery backup.").arg(name);
    if (m_operation->result().effect != WalletLifecycleOperationResult::NoEffect) message += QLatin1Char('\n') + tr("Wallet files already exist. Cancelling stops further work and keeps those files and their recovery backups.");
    return message;
}
bool WalletLifecycleOperationPrompt::busy() const { return m_submitting || m_operation->busy(); }
WalletLifecycleOperationError WalletLifecycleOperationPrompt::error() const { return m_submission_error.empty() ? m_operation->error() : m_submission_error; }
const QObject* WalletLifecycleOperation::activePrompt() const
{
    return hasPrompt() && m_prompt && m_prompt->promptId() == m_snapshot.prompt_id ? m_prompt : nullptr;
}
WalletActionResult WalletLifecycleOperationPrompt::answer(const QString& prompt, Response response)
{
    if (prompt != m_id) return m_operation->reject("answer", tr("This answer does not belong to this immutable prompt."));
    if (response == Decline) return dismiss(prompt);
    const QPointer<WalletLifecycleOperationPrompt> guard{this}; const auto action_result = m_operation->answerPrompt(prompt, {}, false);
    if (guard && action_result.accepted) { m_submission_error = {}; m_submitting = true; Q_EMIT changed(); } return action_result;
}
WalletActionResult WalletLifecycleOperationPrompt::submitSecret(const QString& prompt, const QString& secret)
{
    if (prompt != m_id) return m_operation->reject("answer", tr("This answer does not belong to this immutable prompt."));
    const QPointer<WalletLifecycleOperationPrompt> guard{this}; const auto action_result = m_operation->answerPrompt(prompt, secret, true);
    if (guard && action_result.accepted) { m_submission_error = {}; m_submitting = true; Q_EMIT changed(); } return action_result;
}
WalletActionResult WalletLifecycleOperationPrompt::dismiss(const QString& prompt)
{
    if (prompt != promptId() || m_operation->m_snapshot.prompt_id != m_id) return m_operation->reject("dismiss", tr("This dismissal does not belong to the active wallet prompt."));
    return m_operation->cancel();
}
void WalletLifecycleOperationPrompt::refresh()
{
    m_submitting = false;

    Q_EMIT changed();
}

QQmlListProperty<WalletLifecycleOperationPrompt> WalletLifecycleOperation::prompts()
{
    return {this, this, [](QQmlListProperty<WalletLifecycleOperationPrompt>* list) -> qsizetype { return qsizetype(static_cast<WalletLifecycleOperation*>(list->data)->m_prompts.size()); },
        [](QQmlListProperty<WalletLifecycleOperationPrompt>* list, qsizetype index) -> WalletLifecycleOperationPrompt* { const auto& values = static_cast<WalletLifecycleOperation*>(list->data)->m_prompts; return index >= 0 && size_t(index) < values.size() ? values[size_t(index)] : nullptr; }};
}
