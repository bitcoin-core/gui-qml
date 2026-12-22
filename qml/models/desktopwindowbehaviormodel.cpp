// Copyright (c) 2021-2026 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <qml/models/desktopwindowbehaviormodel.h>

#include <qml/guithread.h>

#include <QSettings>

namespace {
bool DefaultDesktopPlatform()
{
#ifdef Q_OS_ANDROID
    return false;
#else
    return true;
#endif
}
} // namespace

DesktopWindowBehaviorModel::DesktopWindowBehaviorModel(PreferencesStore* preferences, QObject* parent)
    : DesktopWindowBehaviorModel(DefaultDesktopPlatform(), preferences, parent)
{
}

DesktopWindowBehaviorModel::DesktopWindowBehaviorModel(bool desktop_platform, PreferencesStore* preferences, QObject* parent)
    : QObject(parent),
      m_preferences(preferences),
      m_alive(std::make_shared<std::atomic<DesktopWindowBehaviorModel*>>(this)),
      m_desktop_platform(desktop_platform)
{
    if (!m_desktop_platform) {
        m_show_tray_icon = false;
        m_minimize_to_tray = false;
        m_minimize_on_close = false;
        return;
    }
    loadFromSettings();
}

DesktopWindowBehaviorModel::~DesktopWindowBehaviorModel()
{
    m_alive->store(nullptr, std::memory_order_release);
}

void DesktopWindowBehaviorModel::loadFromSettings()
{
    auto read_state = [](QSettings& settings) {
        LoadedState state;
        state.show_tray_icon = !settings.value(KEY_HIDE_TRAY_ICON, false).toBool();
        const bool raw_minimize_to_tray = settings.value(KEY_MINIMIZE_TO_TRAY, false).toBool();
        state.minimize_to_tray = raw_minimize_to_tray && state.show_tray_icon;
        if (raw_minimize_to_tray && !state.show_tray_icon) {
            settings.setValue(KEY_MINIMIZE_TO_TRAY, false);
        }
        state.minimize_on_close = settings.value(KEY_MINIMIZE_ON_CLOSE, false).toBool();
        return state;
    };

    if (m_preferences) {
        m_preferences->post([alive = m_alive, read_state](QSettings& settings) {
            const LoadedState loaded = read_state(settings);
            guithread::PostToGui([alive, loaded] {
                if (auto* self = alive->load(std::memory_order_acquire)) {
                    self->applyLoadedState(loaded);
                }
            });
        });
        return;
    }

    QSettings settings;
    applyLoadedState(read_state(settings));
}

void DesktopWindowBehaviorModel::applyLoadedState(const LoadedState& state)
{
    if (!m_desktop_platform) return;
    if (!m_user_modified_show_tray && m_show_tray_icon != state.show_tray_icon) {
        m_show_tray_icon = state.show_tray_icon;
        Q_EMIT showTrayIconChanged(m_show_tray_icon);
    }
    const bool effective_minimize = state.minimize_to_tray && m_show_tray_icon;
    if (!m_user_modified_minimize_to_tray && m_minimize_to_tray != effective_minimize) {
        m_minimize_to_tray = effective_minimize;
        Q_EMIT minimizeToTrayChanged(m_minimize_to_tray);
    }
    if (!m_user_modified_minimize_on_close && m_minimize_on_close != state.minimize_on_close) {
        m_minimize_on_close = state.minimize_on_close;
        Q_EMIT minimizeOnCloseChanged(m_minimize_on_close);
    }
}

void DesktopWindowBehaviorModel::persistValue(const char* key, bool value)
{
    if (m_preferences) {
        m_preferences->post([key, value](QSettings& settings) {
            settings.setValue(key, value);
        });
        return;
    }
    QSettings settings;
    settings.setValue(key, value);
}

bool DesktopWindowBehaviorModel::desktopPlatform() const { return m_desktop_platform; }
bool DesktopWindowBehaviorModel::showTrayIcon() const { return m_show_tray_icon; }

void DesktopWindowBehaviorModel::setShowTrayIcon(bool show)
{
    m_user_modified_show_tray = true;
    if (m_show_tray_icon == show) return;

    m_show_tray_icon = show;
    persistValue(KEY_HIDE_TRAY_ICON, !show);

    if (!show && m_minimize_to_tray) {
        setMinimizeToTray(false);
    }

    Q_EMIT showTrayIconChanged(m_show_tray_icon);
}

bool DesktopWindowBehaviorModel::minimizeToTray() const { return m_minimize_to_tray; }

void DesktopWindowBehaviorModel::setMinimizeToTray(bool minimize)
{
    if (!m_show_tray_icon && minimize) return;
    m_user_modified_minimize_to_tray = true;
    if (m_minimize_to_tray == minimize) return;

    m_minimize_to_tray = minimize;
    persistValue(KEY_MINIMIZE_TO_TRAY, minimize);
    Q_EMIT minimizeToTrayChanged(m_minimize_to_tray);
}

bool DesktopWindowBehaviorModel::minimizeOnClose() const { return m_minimize_on_close; }

void DesktopWindowBehaviorModel::setMinimizeOnClose(bool minimize)
{
    m_user_modified_minimize_on_close = true;
    if (m_minimize_on_close == minimize) return;

    m_minimize_on_close = minimize;
    persistValue(KEY_MINIMIZE_ON_CLOSE, minimize);
    Q_EMIT minimizeOnCloseChanged(m_minimize_on_close);
}

bool DesktopWindowBehaviorModel::shouldHideToTrayOnMinimize() const
{
    return m_desktop_platform && m_show_tray_icon && m_minimize_to_tray;
}

bool DesktopWindowBehaviorModel::shouldMinimizeWindowOnClose() const
{
    return m_desktop_platform && m_minimize_on_close;
}
