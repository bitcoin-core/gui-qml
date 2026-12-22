// Copyright (c) 2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/preferencesstore.h>

#include <utility>

PreferencesStore::PreferencesStore(execution::Executor& pool, QString application_name)
    : m_strand(pool)
{
    const QSettings defaults;
    m_organization_name = defaults.organizationName();
    m_application_name = application_name.isEmpty() ? defaults.applicationName() : std::move(application_name);
    m_format = defaults.format();
    m_scope = defaults.scope();
}

PreferencesStore::~PreferencesStore()
{
    m_strand.close();
}

QSettings PreferencesStore::openSettings() const
{
    return QSettings{m_format, m_scope, m_organization_name, m_application_name};
}

bool PreferencesStore::post(std::function<void(QSettings&)> work)
{
    if (!work) return false;
    return m_strand.post([format = m_format, scope = m_scope, org = m_organization_name, app = m_application_name,
                          work = std::move(work)] {
        QSettings settings{format, scope, org, app};
        work(settings);
    });
}

void PreferencesStore::close(std::function<void()> on_closed)
{
    m_strand.close();
    if (on_closed) m_strand.whenDrained(std::move(on_closed));
}
