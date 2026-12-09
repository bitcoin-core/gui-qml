// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/sendimportcontroller.h>

#include <utility>

namespace {
QString ImportedFrom(SendImportController::Source source)
{
    switch (source) {
    case SendImportController::Source::Clipboard: return SendImportController::tr("Payment request imported from clipboard");
    case SendImportController::Source::ManualEntry: return SendImportController::tr("Payment request imported from manual entry");
    case SendImportController::Source::File: return SendImportController::tr("Payment request imported from file");
    case SendImportController::Source::DragAndDrop: return SendImportController::tr("Payment request imported from drag and drop");
    case SendImportController::Source::Desktop: return SendImportController::tr("Payment request imported from desktop");
    }
    return {};
}
} // namespace

SendImportController::SendImportController(QObject* parent) : QObject(parent) {}

void SendImportController::setTarget(SendImportInterface* target)
{
    if (m_target == target) return;
    if (m_target) disconnect(m_target, nullptr, this, nullptr);
    cancelAll();
    m_start_error.clear();
    m_target = target;
    ++m_context;
    if (target) {
        connect(target, &SendImportInterface::availableChanged, this, [this] {
            ++m_context;
            if (m_target && !m_target->available()) cancelAll();
            Q_EMIT changed();
        });
        connect(target, &SendImportInterface::importPendingChanged, this, [this] {
            if (m_target && !m_target->importPending()) checkClipboard();
        });
        connect(target, &SendImportInterface::currentRecipientChanged, this, [this] {
            ++m_context;
            cancelImport();
            m_start_error.clear();
            checkClipboard();
        });
        connect(target, &SendImportInterface::recipientEdited, this, [this] {
            if (m_target && m_target->recipientAddressEmpty()) m_start_error.clear();
            checkClipboard();
        });
        connect(target, &SendImportInterface::importedReviewChanged, this, &SendImportController::presentReview);
        connect(target, &QObject::destroyed, this, [this] { cancelAll(); Q_EMIT targetChanged(); });
    }
    Q_EMIT targetChanged();
    checkClipboard();
}

void SendImportController::setActive(bool active)
{
    if (m_active == active) return;
    m_active = active;
    ++m_context;
    Q_EMIT activeChanged();
    if (active) checkClipboard();
    else cancelAll();
}

void SendImportController::setClipboardText(const QString& text)
{
    if (m_clipboard_text == text) return;
    m_clipboard_text = text;
    Q_EMIT clipboardTextChanged();
    checkClipboard();
}

bool SendImportController::canAccept() const
{
    return m_active && m_target && m_target->available() && !m_target->importPending();
}

QString SendImportController::status() const
{
    if (!m_operation) return m_start_error;
    if (const auto error = m_operation->error(); !error.isEmpty()) return error;
    return m_operation->applied() ? ImportedFrom(m_source) : QString{};
}

bool SendImportController::statusIsError() const
{
    return m_operation ? !m_operation->error().isEmpty() : !m_start_error.isEmpty();
}

QString SendImportController::message() const
{
    return m_operation && m_operation->applied() ? m_operation->message() : QString{};
}

bool SendImportController::clipboardOffered() const
{
    return m_active && m_target && m_target->available() && m_clipboard_check && m_clipboard_check->offersPayment();
}

void SendImportController::importPaste(int field, const QString& text, QObject* recipient)
{
    cancelImport();
    if (!m_active || !m_target || !m_target->available()) return;
    start(m_target->importPaste(text, field, recipient, this), Source::Clipboard, /*use=*/true, /*report_unavailable=*/true);
}

void SendImportController::importText(const QString& text, Source source)
{
    cancelImport();
    start(m_target ? m_target->importText(text, this) : nullptr, source, /*use=*/true, /*report_unavailable=*/true);
}

void SendImportController::importFile(const QString& path)
{
    cancelImport();
    start(m_target ? m_target->importFile(path, this) : nullptr, Source::File, /*use=*/true, /*report_unavailable=*/true);
}

void SendImportController::importDrop(int urlCount, const QUrl& firstUrl, const QString& text)
{
    cancelImport();
    start(m_target ? m_target->importDrop(urlCount, firstUrl, text, this) : nullptr, Source::DragAndDrop,
          /*use=*/true, /*report_unavailable=*/false);
}

bool SendImportController::beginFileChoice()
{
    cancelImport();
    auto* choice = m_target ? m_target->captureFile(this) : nullptr;
    start(choice, Source::File, /*use=*/false, /*report_unavailable=*/false);
    return choice != nullptr;
}

void SendImportController::chooseFile(ImportOperation* choice, const QUrl& file)
{
    if (choice && choice == m_operation && choice->requestFile(file)) choice->use();
}

bool SendImportController::acceptImport(ImportOperation* operation, quint64 context)
{
    if (!operation) return false;
    cancelImport();
    if (context != m_context || !canAccept()) {
        operation->cancel();
        return false;
    }
    operation->setParent(this);
    start(operation, Source::Desktop, /*use=*/false, /*report_unavailable=*/false);
    if (!m_target->attachEntry(operation)) {
        cancelImport();
        return false;
    }
    operation->use();
    return true;
}

void SendImportController::replace()
{
    if (m_operation && m_operation->promptId() != 0) m_operation->replace(m_operation->promptId());
}

void SendImportController::cancel()
{
    cancelImport();
}

void SendImportController::draftChanged()
{
    if (!(m_target && m_target->importPending())) cancelAll();
    checkClipboard();
}

void SendImportController::clearStatus()
{
    if (m_start_error.isEmpty()) return;
    m_start_error.clear();
    Q_EMIT changed();
}

void SendImportController::start(ImportOperation* operation, Source source, bool use, bool report_unavailable)
{
    if (!operation) {
        if (report_unavailable) m_start_error = tr("Payment URI services are unavailable. Try again.");
        Q_EMIT changed();
        return;
    }
    m_operation = operation;
    m_source = source;
    watch(operation);
    Q_EMIT changed();
    if (use && m_operation == operation) operation->use();
}

void SendImportController::watch(ImportOperation* operation)
{
    connect(operation, &ImportOperation::changed, this, [this, operation] {
        if (operation != m_operation) return;
        presentReview();
        Q_EMIT changed();
    });
}

void SendImportController::cancelImport()
{
    m_presented_result.clear();
    if (const auto operation = std::exchange(m_operation, nullptr)) {
        disconnect(operation, nullptr, this, nullptr);
        operation->cancel();
    }
    Q_EMIT changed();
}

void SendImportController::cancelAll()
{
    cancelImport();
    if (const auto check = std::exchange(m_clipboard_check, nullptr)) {
        disconnect(check, nullptr, this, nullptr);
        check->cancel();
    }
    Q_EMIT changed();
}

void SendImportController::checkClipboard()
{
    if (const auto check = std::exchange(m_clipboard_check, nullptr)) {
        disconnect(check, nullptr, this, nullptr);
        check->cancel();
    }
    if (m_active && m_target && m_target->available() && !m_target->importPending() && !m_clipboard_text.trimmed().isEmpty()) {
        m_offered_text = m_clipboard_text;
        m_clipboard_check = m_target->importText(m_offered_text, this);
        if (m_clipboard_check) connect(m_clipboard_check, &ImportOperation::changed, this, &SendImportController::changed);
    }
    Q_EMIT changed();
}

void SendImportController::presentReview()
{
    if (!m_operation || !m_operation->reviewOpened() || !m_target || !m_target->available()) return;
    const auto item_id = m_operation->resultKey();
    if (item_id.isEmpty() || item_id == m_presented_result || m_target->importedReviewKey() != item_id) return;
    m_presented_result = item_id;
    Q_EMIT reviewReady();
}
