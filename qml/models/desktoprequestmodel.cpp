// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include <qml/models/desktoprequestmodel.h>
#include <bitcoin-build-config.h> // IWYU pragma: keep
#include <qml/executor.h>
#include <qml/guithread.h>
#ifdef ENABLE_WALLET
#include <qml/models/bitcoinurimodel.h>
#include <qml/paymentimportcreation.h>
#endif
#include <QTimer>
#include <QCoreApplication>
#include <QFileOpenEvent>
#include <QStringList>
#include <limits>
#include <map>
#include <mutex>
#include <utility>

DesktopRequestModel::DesktopRequestModel(execution::Executor& executor, guithread::Post post_to_gui, bool wallet_enabled, QObject* parent)
    : QObject(parent), m_post(guithread::ReliablePost(std::move(post_to_gui))),
      m_queue(std::make_shared<execution::SerialQueue>(executor.makeQueue(execution::Queue::Utility))),
      m_wallet_enabled(wallet_enabled)
{
    const QPointer<DesktopRequestModel> observer{this};
    const auto post = m_post;
    const auto timer = guithread::MakeGuiObject();
    desktoprequest::Services services;
    services.available = [gate = m_parent_closed] { const auto parent = gate->load(); return !parent || !parent->load(); };
    services.wake = [post, timer](auto delay, auto callback) {
        post([timer, delay, callback = std::move(callback)] { QTimer::singleShot(delay, timer.get(), callback); });
    };
    m_service = desktoprequest::Service::Create(std::move(services), [observer, post](auto snapshot) {
        post([observer, snapshot = std::move(snapshot)]() mutable { if (observer) observer->project(std::move(snapshot)); });
    }, m_queue);
}
DesktopRequestModel::~DesktopRequestModel()
{
    if (QCoreApplication::instance()) QCoreApplication::instance()->removeEventFilter(this);
    close();
}
bool DesktopRequestModel::hasPendingRequest() const
{
#ifdef ENABLE_WALLET
    return !m_inspection.isNull();
#else
    return false;
#endif
}
bool DesktopRequestModel::pendingRequestLoading() const
{
#ifdef ENABLE_WALLET
    return m_inspection && m_inspection->pending();
#else
    return false;
#endif
}
bool DesktopRequestModel::canContinue() const
{
#ifdef ENABLE_WALLET
    return !m_closed && m_inspection && !m_inspection->pending() && m_inspection->state() == PaymentImportOperation::State::Inspecting;
#else
    return false;
#endif
}
QString DesktopRequestModel::pendingRequestText() const
{
#ifdef ENABLE_WALLET
    if (m_inspection) {
        if (!m_inspection->error().isEmpty()) return m_inspection->error();
        if (m_inspection->pending()) return tr("Inspecting the desktop request…");
        if (m_inspection->sourceKind() == PaymentImportOperation::SourceKind::PaymentSource) {
            QStringList fields{m_inspection->address()};
            if (!m_inspection->publicLabel().isEmpty()) fields.push_back(m_inspection->publicLabel());
            if (m_inspection->hasAmount()) fields.push_back(tr("Amount: %1 satoshis").arg(QString::number(m_inspection->amount())));
            if (!m_inspection->message().isEmpty()) fields.push_back(m_inspection->message());
            return fields.join(QLatin1Char('\n'));
        }
        if (m_inspection->sourceKind() == PaymentImportOperation::SourceKind::PsbtSource) return tr("A transaction is ready for inspection in a wallet.");
    }
#endif
    return {};
}
void DesktopRequestModel::installFileOpenHandler()
{
    if (!m_closed && QCoreApplication::instance()) QCoreApplication::instance()->installEventFilter(this);
}
bool DesktopRequestModel::eventFilter(QObject*, QEvent* event)
{
    if (event->type() != QEvent::FileOpen) return false;
    if (m_closed || !m_service || m_file_sequence == std::numeric_limits<uint64_t>::max()) return true;
    const auto& open = *static_cast<QFileOpenEvent*>(event);
    // Copy the native event payload only. Path validation and all file reads
    // belong to the Source worker; no QFileInfo/QDir/filesystem calls here.
    desktoprequest::Input input;
    input.producer_key = QStringLiteral("file-open:") + QString::number(QCoreApplication::applicationPid()) + QLatin1Char(':') + QString::number(++m_file_sequence);
    input.origin = desktoprequest::Origin::FileOpen;
    input.value = open.file();
    input.kind = desktoprequest::Kind::File;
    if (input.value.isEmpty()) {
        input.value = open.url().toString(QUrl::FullyEncoded);
        if (input.value.startsWith(QLatin1String{"bitcoin:"}, Qt::CaseInsensitive)) input.kind = desktoprequest::Kind::Text;
    }
    const QPointer<DesktopRequestModel> self{this};
    m_incoming_error.clear();
    const auto accepted = m_service->acceptWork({std::move(input)}, {});
    if (!accepted && self && !self->m_closed) {
        self->m_incoming_error = tr("The request could not be opened. Try opening it again.");
        Q_EMIT self->changed();
    }
    return true;
}
void DesktopRequestModel::setWalletEnabled(bool enabled)
{
    if (m_closed || m_wallet_enabled == enabled) return;
    m_wallet_enabled = enabled;
    const QPointer<DesktopRequestModel> self{this};
    setReady(m_ready);
    if (self) Q_EMIT self->changed();
}
QString DesktopRequestModel::error() const
{
    if (m_closed) return {};
    if (!m_service) return tr("Desktop request services are unavailable.");
    if (!m_incoming_error.isEmpty()) return m_incoming_error;
    if (!m_wallet_enabled && m_snapshot.pending) return tr("Wallet support is unavailable. The request remains unapplied.");
    switch (m_snapshot.error) {
    case desktoprequest::Error::None: return {};
    case desktoprequest::Error::Invalid: return tr("The desktop request is invalid.");
    case desktoprequest::Error::Capacity: return tr("The desktop request queue is full.");
    case desktoprequest::Error::Closed: return tr("The application is stopping.");
    case desktoprequest::Error::UnknownDelivery: return tr("The request may not have been handled. Check its status before continuing.");
    case desktoprequest::Error::TargetUnavailable: return tr("The request cannot be opened right now. It is kept for later.");
    }
    return {};
}
void DesktopRequestModel::project(desktoprequest::Snapshot snapshot)
{
    if (snapshot.sequence <= m_snapshot.sequence) return;
    const bool attention = snapshot.pending > m_snapshot.pending && !m_closed;
    m_snapshot = std::move(snapshot);
    const QPointer<DesktopRequestModel> self{this};
    Q_EMIT changed();
    if (self && attention) Q_EMIT self->requestAttention();
}
void DesktopRequestModel::setReady(bool ready)
{
    m_ready = ready && !m_closed;
    if (m_service && m_readiness < std::numeric_limits<uint64_t>::max())
        m_service->readiness(++m_readiness, m_ready && static_cast<bool>(m_handler));
}
void DesktopRequestModel::close()
{
    if (std::exchange(m_closed, true)) return;
    m_closed_gate->store(true);
    if (const auto owner = std::exchange(m_service, {})) owner->stop();
#ifdef ENABLE_WALLET
    if (m_inspection) m_inspection->close();
#endif
}
void DesktopRequestModel::whenDrained(std::function<void()> done)
{
    m_queue->whenDrained(std::move(done));
}
void DesktopRequestModel::inspectNext()
{
    if (!canInspect() || !m_service) return;
    setReady(m_ready); // Explicit retry after a known refusal; Unknown cannot enter this path.
    m_service->review(m_handler);
}
void DesktopRequestModel::dismiss()
{
    if (!canDismiss() || !m_service) return;
    m_incoming_error.clear();
    m_service->dismiss();
}
void DesktopRequestModel::recheck() { if (canRecheck() && m_service) m_service->recheck(); }

#ifdef ENABLE_WALLET
namespace {
struct Creation {
    std::shared_ptr<paymentimport::CreationResult> result{std::make_shared<paymentimport::CreationResult>()};
    QPointer<PaymentImportOperation> operation; // Access only on GUI.
};
struct Creations {
    std::mutex mutex;
    std::map<desktoprequest::DeliveryKey, std::shared_ptr<Creation>> records;
};
desktoprequest::InspectionResult ReadCreation(const Creation& creation)
{
    using State = paymentimport::CreationResult::State;
    switch (creation.result->state()) {
    case State::Accepted: return {desktoprequest::Knowledge::Accepted, creation.result->source()};
    case State::NotAccepted: return {desktoprequest::Knowledge::NotAccepted, 0};
    case State::Reserved:
    case State::Creating: return {};
    }
    return {};
}
}
void DesktopRequestModel::setFactory(BitcoinUriModel* factory)
{
    // A receiver is installed once; captured keys cannot target a replacement.
    if (m_closed || m_handler || !factory || !m_wallet_enabled) return;
    const QPointer<DesktopRequestModel> self{this}; const QPointer<BitcoinUriModel> factory_ref{factory};
    const auto records = std::make_shared<Creations>();
    const auto post = m_post;
    const auto closed = m_closed_gate;
    const auto available = [closed, gate = m_parent_closed] {
        const auto parent = gate->load();
        return !closed->load() && (!parent || !parent->load());
    };
    const auto weak_owner = std::weak_ptr<desktoprequest::Service>{m_service};
    auto output_handler = std::make_shared<desktoprequest::Handler>(); output_handler->identity = 1;
    output_handler->inspect = [self, factory_ref, records, post, available, weak_owner](auto delivery, auto done) {
        std::shared_ptr<Creation> creation;
        {
            std::lock_guard lock{records->mutex};
            if (const auto found = records->records.find(delivery.key); found != records->records.end()) {
                creation = found->second;
            } else {
                while (records->records.size() >= desktoprequest::Queue::MAX_ACKS) {
                    const auto oldest = records->records.begin();
                    if (ReadCreation(*oldest->second).knowledge == desktoprequest::Knowledge::Unknown)
                        return execution::SubmitResult{{}, execution::Rejection::Capacity};
                    records->records.erase(oldest);
                }
                creation = std::make_shared<Creation>();
                records->records.emplace(delivery.key, creation);
            }
        }
        post([self, factory_ref, creation, delivery = std::move(delivery), done = std::move(done), available, weak_owner]() mutable {
            // Native start may close after Domain posts this transfer while
            // the terminal QML model is still queued.
            if (!available() || !self || !factory_ref) creation->result->withdraw();
            if (creation->result->state() == paymentimport::CreationResult::State::Reserved) {
                try {
                    const paymentimport::Input input{delivery.input.kind == desktoprequest::Kind::File
                        ? paymentimport::Input::Kind::File : paymentimport::Input::Kind::Text, delivery.input.value};
                    creation->operation = factory_ref->requestImport(input, {}, self, creation->result);
                } catch (...) { creation->result->notAccepted(); }
                if (self && creation->operation && available()) {
                    self->m_inspection = creation->operation;
                    self->m_inspection_handle = delivery.key;
                    QObject::connect(creation->operation, &PaymentImportOperation::changed, self, &DesktopRequestModel::pendingRequestChanged);
                    QObject::connect(creation->operation, &QObject::destroyed, self, [self, weak_owner, key = delivery.key] {
                        if (!self || self->m_inspection_handle != key) return;
                        self->m_inspection = nullptr; self->m_inspection_handle.reset();
                        if (const auto owner = weak_owner.lock()) owner->releaseDisplay(key);
                        Q_EMIT self->pendingRequestChanged(); if (self) Q_EMIT self->changed();
                    });
                    Q_EMIT self->pendingRequestChanged();
                    if (self) Q_EMIT self->changed();
                }
            }
            if ((!self || !creation->operation || !available()) && ReadCreation(*creation).knowledge == desktoprequest::Knowledge::Accepted) {
                if (const auto owner = weak_owner.lock()) owner->releaseDisplay(delivery.key);
            }
            done(ReadCreation(*creation));
        });
        return execution::SubmitResult{};
    };
    output_handler->query = [records](auto key, auto done) {
        std::shared_ptr<Creation> creation;
        { std::lock_guard lock{records->mutex}; const auto found = records->records.find(key);
          if (found != records->records.end()) creation = found->second; }
        done(creation ? ReadCreation(*creation) : desktoprequest::InspectionResult{});
        return execution::SubmitResult{};
    };
    output_handler->dispose = [records, post](auto key) {
        std::shared_ptr<Creation> creation;
        { std::lock_guard lock{records->mutex}; const auto found = records->records.find(key);
          if (found != records->records.end()) creation = found->second; }
        if (!creation) return;
        creation->result->withdraw();
        post([creation] { if (creation->operation) creation->operation->cancel(); });
    };
    m_handler = std::move(output_handler);
    if (m_service) m_service->registerReceiver(m_handler);
    setReady(m_ready);
}
PaymentImportOperation* DesktopRequestModel::takePendingRequest(QObject* receiver)
{
    if (m_closed || !receiver || !m_inspection) return nullptr;
    const QPointer<DesktopRequestModel> self{this};
    const QPointer<PaymentImportOperation> operation{m_inspection};
    const auto key = std::exchange(m_inspection_handle, {}); const auto owner = m_service;
    m_inspection = nullptr;
    QObject::disconnect(operation, nullptr, this, nullptr);
    operation->setParent(receiver);
    if (key && owner) owner->releaseDisplay(*key);
    if (self) { Q_EMIT self->pendingRequestChanged(); if (self) Q_EMIT self->changed(); }
    return operation;
}
void DesktopRequestModel::closePendingRequest()
{
    const QPointer<DesktopRequestModel> self{this};
    const QPointer<PaymentImportOperation> operation{m_inspection};
    const auto key = std::exchange(m_inspection_handle, {}); const auto owner = m_service;
    m_inspection = nullptr;
    if (operation) QObject::disconnect(operation, nullptr, this, nullptr);
    if (operation) { operation->cancel(); if (operation) operation->deleteLater(); }
    if (key && owner) owner->releaseDisplay(*key);
    if (self) { Q_EMIT self->pendingRequestChanged(); if (self) Q_EMIT self->changed(); }
}
#else
void DesktopRequestModel::closePendingRequest() {}
#endif
