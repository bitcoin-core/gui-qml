// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/walletcreationcontroller.h>

#include <qml/models/walletmodel.h>
#include <qml/secretinput.h>
#include <qml/walletmanager.h>

#include <QQmlEngine>
#include <QScopeGuard>

WalletCreationController::WalletCreationController(Callbacks host, QObject* parent)
    : QObject(parent), m_host(std::move(host))
{
}

bool WalletCreationController::busy() const
{
    return m_host.creation_guard && m_host.creation_guard->creationPending();
}

bool WalletCreationController::canCreateExternalSignerWallet() const
{
    return !m_closed && m_signers && !m_signers->pending() && m_signers->fresh() && !m_signers->uniqueSignerId().isEmpty() &&
        m_signers->error().code == SignerDiscoveryError::None;
}

WalletCreationModel::Services WalletCreationController::creationServices()
{
    WalletCreationModel::Services services;
    services.operation.native = {m_host.node, m_host.post, m_host.creation_guard, m_host.manager->walletNames(),
        m_host.names_ready, m_host.shutdown_gate, m_host.wallet_list_queues.core, m_host.wallet_list_queues.outcomes,
        m_host.manager->valueCleanup()};
    services.operation.publisher = m_host.manager; services.operation.parent_view = this;
    const QPointer<WalletCreationController> controller{this};
    services.signer = [controller] {
        if (!controller || !controller->m_signers) return walletcreation::SignerSnapshot{};
        const auto* signers = controller->m_signers;
        return walletcreation::SignerSnapshot{signers->pending(), !signers->effectivePath().isEmpty(), signers->deviceCount(),
            signers->uniqueSignerName(), signers->error().message, signers->uniqueSignerId(), signers->versionGate(), signers->startVersion()};
    };
    return services;
}

WalletLifecycleOperation::Services WalletCreationController::operationServices() { return creationServices().operation; }

WalletCreationModel* WalletCreationController::newCreation()
{
    if (m_closed || !m_host.manager->retained()) return nullptr;
    auto editor = std::make_unique<WalletCreationModel>();
    editor->setCreation(this);
    return editor->ready() || editor->pending() ? editor.release() : nullptr;
}

// The form's setter lives with the controller that attaches it, so the model
// does not depend on the controller.
void WalletCreationModel::setCreation(WalletCreationController* creation)
{
    // A form creates through one controller for its whole life.
    if (creation == this->creation() || m_creation || m_check) return;
    m_creation = creation; m_creation_alive = creation;
    const QPointer<WalletCreationModel> guard{this};
    Q_EMIT creationChanged();
    if (guard && creation) creation->attachEntry(this);
}

void WalletCreationController::attachEntry(WalletCreationModel* editor)
{
    // A form without services reports that creation is unavailable.
    if (!editor || m_closed || !m_host.manager->retained()) return;
    const QPointer<WalletCreationController> owner{this};
    editor->setServices(creationServices());
    if (!owner) return;
    const QPointer<WalletCreationModel> editor_ref{editor};
    m_host.manager->registerForm(editor, [editor_ref] { if (editor_ref) editor_ref->discard(); });
    connect(editor, &QObject::destroyed, this, [this, editor] { if (m_host.manager) m_host.manager->forgetForm(editor); });
    connect(this, &WalletCreationController::capabilitiesChanged, editor, &WalletCreationModel::refreshCapabilities);
    connect(this, &WalletCreationController::busyChanged, editor, &WalletCreationModel::refreshCapabilities);
    connect(this, &WalletCreationController::signersChanged, editor, &WalletCreationModel::refreshCapabilities);
    connect(editor, &WalletCreationModel::operationCreated, this, &WalletCreationController::track);
}

WalletValidationModel* WalletCreationController::createValidationModel()
{
    if (m_closed || !m_host.manager->cleanup()->retained) return nullptr;
    auto* form = new WalletValidationModel(*m_host.node, m_host.post, nullptr,
        m_host.names_ready, m_host.manager->walletNames(), m_host.shutdown_gate, false, m_host.wallet_list_queues);
    QQmlEngine::setObjectOwnership(form, QQmlEngine::JavaScriptOwnership);
    const QPointer<WalletValidationModel> form_ref{form};
    m_host.manager->registerForm(form, [form_ref] { if (form_ref) form_ref->close(); });
    connect(form, &QObject::destroyed, this, [this, form] { if (m_host.manager) m_host.manager->forgetForm(form); });
    connect(this, &WalletCreationController::capabilitiesChanged, form, &WalletValidationModel::refresh);
    return form;
}

void WalletCreationController::track(WalletLifecycleOperation* operation)
{
    if (!operation || !operation->accepted() || m_closed) return;
    m_operation = operation;
    m_busy = true;
    const QPointer<WalletLifecycleOperation> op_ref{operation};
    m_host.manager->registerForm(operation, [op_ref] { if (op_ref) op_ref->close(); });
    connect(operation, &QObject::destroyed, this, [this, operation] { if (m_host.manager) m_host.manager->forgetForm(operation); });
    connect(operation, &WalletLifecycleOperation::activated, this, [this](WalletLifecycleOperation* active) {
        if (m_operation == active && m_busy) return;
        m_operation = active; m_busy = true;
        const QPointer<WalletCreationController> guard{this};
        m_host.context_changed();
        if (guard && !m_closed) Q_EMIT busyChanged();
    });
    connect(operation, &WalletLifecycleOperation::changed, this, [this, op_ref] {
        if (!op_ref || m_closed || m_operation != op_ref) return;
        const QPointer<WalletCreationController> guard{this};
        m_host.context_changed();
        if (!guard || m_closed || !op_ref || m_operation != op_ref) return;
        Q_EMIT operationChanged(); if (!guard || !op_ref) return;
        const bool running = busy();
        if (std::exchange(m_busy, running) != running) Q_EMIT busyChanged();
    });
    const QPointer<WalletCreationController> guard{this};
    m_host.context_changed();
    if (!guard || m_closed) return;
    Q_EMIT operationChanged(); if (guard) Q_EMIT busyChanged();
}

void WalletCreationController::showRefused(WalletLifecycleOperation* operation)
{
    m_operation = operation;
    Q_EMIT operationChanged();
}

WalletLifecycleOperation* WalletCreationController::create(WalletCreationModel::Kind kind, const QString& name, const QString& key, const QString& passphrase)
{
    if (m_closed || m_starting) return nullptr;
    // A second creation while one runs is ignored; an unavailable wallet list
    // or signer is a refused operation that says why.
    const bool ready = m_host.ready();
    if (ready && !m_host.accepting()) return nullptr;
    const QPointer<WalletCreationController> guard{this};
    m_starting = true;
    const auto release = qScopeGuard([guard] { if (guard) guard->m_starting = false; });
    walletcreation::Request request;
    request.kind = static_cast<walletcreation::Kind>(kind); request.submitted_name = name; request.extended_public_key = key;
    request.encrypt = !passphrase.isEmpty(); request.legacy_normalize = true;
    auto services = creationServices(); request.signer = services.signer();
    if (!ready) request.transport_error = {QStringLiteral("Unavailable"), m_host.unavailable(), {}, {}};
    else if (kind == WalletCreationModel::ExternalSigner && !canCreateExternalSignerWallet()) {
        const auto message = m_signers && m_signers->pending() ? tr("Wait for the external signer check to finish.")
            : m_signers && !m_signers->error().message.isEmpty() ? m_signers->error().message
            : tr("Connect an external signer and try again.");
        request.transport_error = {QStringLiteral("SignerUnavailable"), message, {}, {}};
    }
    if (request.transport_error.empty() && (name.size() > 32768 || key.size() > 4096)) request.transport_error = {QStringLiteral("SizeLimit"), tr("This wallet input is too long. No wallet was created."), {}, {}};
    if (kind == WalletCreationModel::Software && request.encrypt && request.transport_error.empty()) {
        auto captured = services.operation.native.capture(passphrase);
        if (!captured) request.transport_error = {QStringLiteral("InputUnavailable"), tr("The password could not be used. No wallet was created."), QStringLiteral("credentials"), {}};
        else request.passphrase = request.confirmation = std::move(captured.input);
    }
    auto* operation = WalletLifecycleOperation::Make(services.operation, std::move(request));
    if (!guard) { operation->deleteLater(); return nullptr; }
    if (!operation->accepted()) {
        showRefused(operation);
    } else {
        track(operation);
        if (guard) operation->start();
    }
    return operation;
}

WalletLifecycleOperation* WalletCreationController::startRestoration(walletrestoration::Request request)
{
    const QPointer<WalletCreationController> guard{this};
    if (!m_host.ready() || m_closed) request.transport_error = {QStringLiteral("Unavailable"), m_host.unavailable(), {}, {}};
    // A refusal while the wallet list is busy belongs to that list; it does
    // not replace what it shows.
    const bool previous_busy = m_host.loading();
    const auto operation = QPointer<WalletLifecycleOperation>{WalletLifecycleOperation::Make(creationServices().operation, std::move(request))};
    if (!guard) { if (operation) operation->deleteLater(); return nullptr; }
    if (!operation->accepted()) {
        if (!previous_busy) {
            showRefused(operation);
        }
        return operation;
    }
    track(operation); if (guard && operation) operation->start();
    return operation;
}

WalletLifecycleOperation* WalletCreationController::restore(const QUrl& source)
{
    walletrestoration::Request request; request.kind = walletrestoration::Kind::Restore; request.source = source.toString(QUrl::FullyEncoded);
    return startRestoration(std::move(request));
}

WalletLifecycleOperation* WalletCreationController::restorePath(const QString& path)
{
    walletrestoration::Request request; request.kind = walletrestoration::Kind::Restore; request.source = path;
    return startRestoration(std::move(request));
}

WalletLifecycleOperation* WalletCreationController::migrate(const QString& wallet_id)
{
    walletrestoration::Request request; request.kind = walletrestoration::Kind::Migrate; request.source = wallet_id;
    const QPointer<WalletCreationController> guard{this}; auto* operation = startRestoration(std::move(request));
    if (guard && operation && operation->accepted()) Q_EMIT migrationOffered(operation);
    return operation;
}

WalletLifecycleOperation* WalletCreationController::migrateConfirmed(const QString& path, const QString& passphrase)
{
    walletrestoration::Request request; request.kind = walletrestoration::Kind::Migrate; request.source = path; request.confirmed = true;
    if (path.size() > 32768) request.transport_error = {QStringLiteral("SizeLimit"), tr("This wallet input is too long. Nothing was changed."), {}, {}};
    if (!passphrase.isEmpty() && request.transport_error.empty()) {
        auto input = operationServices().native.capture(passphrase);
        if (!input) request.transport_error = {QStringLiteral("InputUnavailable"), tr("The password could not be used. The wallet was not updated."), {}, {}};
        else request.passphrase = std::move(input.input);
    }
    return startRestoration(std::move(request));
}

void WalletCreationController::clear()
{
    if (m_operation && m_operation->busy()) return;
    if (!m_operation) return;
    m_operation.clear();
    Q_EMIT operationChanged();
}


void WalletCreationController::setSignerExecutor(execution::Executor& executor, guithread::Post post)
{
    Q_ASSERT(!m_signers);
    m_signer_executor = &executor;
    m_signer_post = std::move(post);
}

void WalletCreationController::setSignerCallbacks(signerdiscovery::Callbacks callbacks)
{
    Q_ASSERT(!m_signers);
    m_signer_callbacks = std::move(callbacks);
}

void WalletCreationController::refreshSigners()
{
    if (m_closed || !m_signer_executor) return;
    if (!m_signers) {
        SignerDiscoveryModel::Services services;
        services.executor = m_signer_executor;
        services.discovery_post = m_signer_post ? m_signer_post : m_host.post;
        services.configuration_post = m_host.post;
        services.dispose = m_host.post;
        services.callbacks = m_signer_callbacks.configuration ? m_signer_callbacks : signerdiscovery::PersistentCallbacks(*m_host.node);
        m_signers = new SignerDiscoveryModel(std::move(services), this);
        connect(m_signers, &SignerDiscoveryModel::changed, this, [this] { if (!m_closed) Q_EMIT signersChanged(); });
        connect(m_signers, &SignerDiscoveryModel::shutdownFinished, this, &WalletCreationController::signersDrained);
    }
    m_signers->refresh();
}

void WalletCreationController::close()
{
    m_closed = true;
    // The active operation's snapshot is closed synchronously; the manager
    // closes every other retained form in its ordinary shutdown batches.
    if (m_operation) m_operation->close();
    if (m_signers) m_signers->close();
}
