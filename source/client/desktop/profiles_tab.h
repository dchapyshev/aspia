//
// Aspia Project
// Copyright (C) 2016-2026 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#ifndef CLIENT_DESKTOP_PROFILES_TAB_H
#define CLIENT_DESKTOP_PROFILES_TAB_H

#include <memory>

#include "client/config.h"
#include "client/desktop/tab.h"

namespace Ui {
class ProfilesTab;
} // namespace Ui

class ProfilesTab final : public Tab
{
    Q_OBJECT

public:
    explicit ProfilesTab(QWidget* parent = nullptr);
    ~ProfilesTab() final;

    // Tab implementation.
    QVariantMap saveState() final;
    void restoreState(const QVariantMap& state) final;
    void activate() final;
    void deactivate() final;

signals:
    void sig_desktopConfigChanged();

protected:
    // QObject implementation.
    bool eventFilter(QObject* watched, QEvent* event) final;

private slots:
    void onProfileChanged();
    void onAddProfile();
    void onRenameProfile();
    void onDeleteProfile();
    void onContextMenu(const QPoint& pos);
    void onProfilesChanged();
    void onDesktopFeatureChanged();
    void onAudioVolumeChanged(int volume);
    void onSelectRecordingPath();

private:
    qint64 currentProfileId() const;
    void loadProfileList(qint64 profile_id, bool warn);
    void reloadProfiles(qint64 profile_id, bool warn = true);
    void showProfile(bool warn = true);
    ProfileConfig profileFromUi() const;
    QString askProfileName(const QString& title, const QString& name, qint64 own_profile_id);
    void saveProfile();

    std::unique_ptr<Ui::ProfilesTab> ui;
    qint64 profile_modify_time_ = 0;
    bool legacy_native_size_ = false;

    Q_DISABLE_COPY_MOVE(ProfilesTab)
};

#endif // CLIENT_DESKTOP_PROFILES_TAB_H
