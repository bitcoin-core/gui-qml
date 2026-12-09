// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/paymentrequestdeletecontroller.h>

#include <QQmlEngine>

PaymentRequestDeleteController::PaymentRequestDeleteController(QObject* parent) : QObject(parent) {}

PaymentRequestDeleteController::~PaymentRequestDeleteController()
{
    if (!m_deletion) return;
    disconnect(m_deletion, nullptr, this, nullptr);
    if (!m_deletion->busy()) m_deletion->dispose();
    QQmlEngine::setObjectOwnership(m_deletion, QQmlEngine::JavaScriptOwnership);
}

void PaymentRequestDeleteController::setReceive(WalletReceiveModel* receive)
{
    if (m_receive == receive) return;
    reset();
    m_receive = receive;
    Q_EMIT receiveChanged();
}

bool PaymentRequestDeleteController::asking() const
{
    return m_deletion && m_deletion->closePrompt() && !m_deletion->busy();
}

bool PaymentRequestDeleteController::failed() const
{
    if (!m_refusal.isEmpty()) return true;
    if (!m_deletion || m_deletion->busy() || m_deletion->closePrompt()) return false;
    const auto result = m_deletion->saveResult();
    return (result.present && !result.erased) || m_deletion->error().code != TextEditError::None;
}

QString PaymentRequestDeleteController::error() const
{
    if (!failed()) return {};
    if (!m_refusal.isEmpty()) return m_refusal;
    const auto result = m_deletion->saveResult();
    return !result.errorText.isEmpty() ? result.errorText : m_deletion->error().message;
}

bool PaymentRequestDeleteController::request(const QString& id)
{
    // A question already open stays the one on screen.
    if (m_deletion) return false;
    if (!m_receive) return refuse(tr("Payment requests are not available."));
    auto* deletion = m_receive->deleteRequest(id);
    if (!deletion) {
        const auto reason = m_receive->error().message;
        return refuse(reason.isEmpty() ? tr("This payment request could not be deleted. Try again.") : reason);
    }
    m_refusal.clear();
    // QML does not collect the question while this controller follows it.
    QQmlEngine::setObjectOwnership(deletion, QQmlEngine::CppOwnership);
    m_deletion = deletion;
    connect(deletion, &PaymentRequestEditorModel::changed, this, &PaymentRequestDeleteController::changed);
    connect(deletion, &PaymentRequestEditorModel::keptEditing, this, &PaymentRequestDeleteController::release);
    connect(deletion, &PaymentRequestEditorModel::closed, this, &PaymentRequestDeleteController::release);
    connect(deletion, &QObject::destroyed, this, &PaymentRequestDeleteController::changed);
    connect(deletion, &PaymentRequestEditorModel::persisted, this, [this](const RequestSaveResult& result) {
        if (result.erased) Q_EMIT deleted(result.requestId);
    });
    Q_EMIT changed();
    return true;
}

void PaymentRequestDeleteController::confirm()
{
    if (asking()) m_deletion->closePrompt()->answer(TextEditClosePrompt::Save);
}

void PaymentRequestDeleteController::cancel()
{
    if (asking()) m_deletion->closePrompt()->answer(TextEditClosePrompt::KeepEditing);
}

bool PaymentRequestDeleteController::refuse(QString reason)
{
    m_refusal = std::move(reason);
    Q_EMIT changed();
    return false;
}

void PaymentRequestDeleteController::dismiss()
{
    if (!failed()) return;
    if (!m_refusal.isEmpty()) { m_refusal.clear(); Q_EMIT changed(); return; }
    m_deletion->dispose();
    release();
}

void PaymentRequestDeleteController::reset()
{
    if (!m_refusal.isEmpty()) { m_refusal.clear(); Q_EMIT changed(); }
    if (!m_deletion) return;
    if (asking()) { cancel(); return; }
    if (!m_deletion->busy()) m_deletion->dispose();
    release();
}

void PaymentRequestDeleteController::release()
{
    if (!m_deletion) return;
    disconnect(m_deletion, nullptr, this, nullptr);
    QQmlEngine::setObjectOwnership(m_deletion, QQmlEngine::JavaScriptOwnership);
    m_deletion = nullptr;
    Q_EMIT changed();
}
