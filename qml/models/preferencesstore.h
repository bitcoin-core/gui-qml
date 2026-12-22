// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_QML_MODELS_PREFERENCESSTORE_H
#define BITCOIN_QML_MODELS_PREFERENCESSTORE_H

#include <qml/executor.h>
#include <qml/strand.h>

#include <QSettings>
#include <QString>
#include <QVariant>

#include <functional>

// Sole owner of QSettings access across the application. Serializes every
// QSettings read, write, remove, and sync onto one FIFO Strand so UI models
// (OptionsQmlModel, DesktopWindowBehaviorModel, WalletListModel, WalletQmlModel)
// never race on QSettings or block the GUI thread with disk I/O.
class PreferencesStore final
{
public:
    explicit PreferencesStore(execution::Executor& pool, QString application_name = {});
    ~PreferencesStore();

    PreferencesStore(const PreferencesStore&) = delete;
    PreferencesStore& operator=(const PreferencesStore&) = delete;

    // Run a read or write transaction against the chain-scoped QSettings store
    // on the serialized preferences strand.
    bool post(std::function<void(QSettings&)> work);

    void close(std::function<void()> on_closed = {});
    execution::Strand& strand() noexcept { return m_strand; }

private:
    QSettings openSettings() const;

    execution::Strand m_strand;
    QString m_organization_name;
    QString m_application_name;
    QSettings::Format m_format;
    QSettings::Scope m_scope;
};

#endif // BITCOIN_QML_MODELS_PREFERENCESSTORE_H
