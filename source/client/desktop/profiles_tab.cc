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

#include "client/desktop/profiles_tab.h"

#include <QFileDialog>
#include <QInputDialog>
#include <QScreen>

#include "base/auto_qpointer.h"
#include "base/logging.h"
#include "base/net/udp_channel.h"
#include "client/desktop/ui_profiles_tab.h"
#include "client/router/router_controller.h"
#include "client/storage/profile_store.h"
#include "common/desktop/msg_box.h"

namespace {

// Most common screen resolutions offered in addition to the client's own monitors.
const QSize kPredefinedResolutions[] =
{
    { 3840, 2160 }, { 2560, 1440 }, { 1920, 1200 }, { 1920, 1080 }, { 1680, 1050 },
    { 1600, 900 }, { 1440, 900 }, { 1366, 768 }, { 1280, 1024 }, { 1280, 800 },
    { 1280, 720 }, { 1024, 768 }, { 800, 600 },
};

//--------------------------------------------------------------------------------------------------
QList<QSize> availableResolutions()
{
    QList<QSize> result;

    auto add = [&](const QSize& size)
    {
        if (size.width() > 0 && size.height() > 0 && !result.contains(size))
            result.append(size);
    };

    const QList<QScreen*> screens = QGuiApplication::screens();
    for (QScreen* screen : std::as_const(screens))
    {
        qreal dpr = screen->devicePixelRatio();
        add(QSize(qRound(screen->size().width() * dpr), qRound(screen->size().height() * dpr)));
    }

    for (const QSize& resolution : kPredefinedResolutions)
        add(resolution);

    std::sort(result.begin(), result.end(), [](const QSize& a, const QSize& b)
    {
        return a.width() * a.height() > b.width() * b.height();
    });

    return result;
}

} // namespace

//--------------------------------------------------------------------------------------------------
ProfilesTab::ProfilesTab(QWidget* parent)
    : Tab(Type::PROFILES, "profiles", parent),
      ui(std::make_unique<Ui::ProfilesTab>())
{
    LOG(TRACE) << "Ctor";
    ui->setupUi(this);

    // Limit content width and center horizontally.
    constexpr int kMaxContentWidth = 960;
    ui->profiles_content->setMaximumWidth(kMaxContentWidth);
    QSizePolicy policy = ui->profiles_content->sizePolicy();
    policy.setHorizontalPolicy(QSizePolicy::MinimumExpanding);
    ui->profiles_content->setSizePolicy(policy);
    ui->layout_profiles_outer->removeWidget(ui->profiles_content);
    ui->layout_profiles_outer->insertStretch(0, 1);
    ui->layout_profiles_outer->addWidget(ui->profiles_content, 2);
    ui->layout_profiles_outer->addStretch(1);

    ui->label_unsupported->setMaximumWidth(kMaxContentWidth);
    ui->layout_unsupported->insertStretch(0, 1);
    ui->layout_unsupported->setStretch(1, 2);
    ui->layout_unsupported->addStretch(1);

    // A scroll area fills the page with the window color, the pane of the tab has the base one.
    ui->scroll_profiles->viewport()->setAutoFillBackground(false);
    ui->scroll_profiles->widget()->setAutoFillBackground(false);

    ui->combo_resolution->addItem(tr("None"), QSize());
    const QList<QSize> resolutions = availableResolutions();
    for (const QSize& resolution : std::as_const(resolutions))
        ui->combo_resolution->addItem(QString("%1x%2").arg(resolution.width()).arg(resolution.height()), resolution);

    ui->combo_quality->addItem(tr("Automatic"), kAutoQuality);
    ui->combo_quality->addItem(tr("Low"), kLowQuality);
    ui->combo_quality->addItem(tr("Medium"), kMediumQuality);
    ui->combo_quality->addItem(tr("High"), kHighQuality);

    reloadProfiles(0);

    connect(&RouterController::instance(), &RouterController::sig_profilesChanged,
            this, &ProfilesTab::onProfilesChanged);

    connect(ui->combo_profile, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &ProfilesTab::onProfileChanged);
    connect(ui->action_add, &QAction::triggered, this, &ProfilesTab::onAddProfile);
    connect(ui->action_rename, &QAction::triggered, this, &ProfilesTab::onRenameProfile);
    connect(ui->action_delete, &QAction::triggered, this, &ProfilesTab::onDeleteProfile);

    connect(ui->checkbox_audio, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_clipboard, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_cursor_shape, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_enable_cursor_pos, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_desktop_effects, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_desktop_wallpaper, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_lock_at_disconnect, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_block_remote_input, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_send_key_combinations, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->combo_resolution, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->combo_quality, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_preferred_size, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);

    connect(ui->checkbox_record_autostart, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->edit_record_dir, &QLineEdit::editingFinished, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->button_select_record_dir, &QToolButton::clicked, this, &ProfilesTab::onSelectRecordingPath);

    connect(ui->checkbox_udp_direct, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_udp_hole_punching, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_udp_pcp, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_udp_natpmp, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);
    connect(ui->checkbox_udp_upnp, &QCheckBox::toggled, this, &ProfilesTab::onDesktopFeatureChanged);

    addActions(ActionRole::EDIT, { ui->action_add, ui->action_rename, ui->action_delete });
}

//--------------------------------------------------------------------------------------------------
ProfilesTab::~ProfilesTab()
{
    LOG(TRACE) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
QVariantMap ProfilesTab::saveState()
{
    return QVariantMap();
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::restoreState(const QVariantMap& /* state */)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::activate()
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::deactivate()
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::onProfileChanged()
{
    LOG(INFO) << "[ACTION] Profile changed:" << ui->combo_profile->currentData().toLongLong();
    showProfile();
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::onAddProfile()
{
    LOG(INFO) << "[ACTION] Add profile";

    const QString name = askProfileName(tr("Add Profile"), QString(), -1);
    if (name.isEmpty())
        return;

    // A new profile starts with the parameters of the one shown.
    ProfileConfig profile = profileFromUi();
    profile.setName(name);

    if (!ProfileStore().add(profile))
    {
        MsgBox::warning(this, tr("Unable to add profile."));
        return;
    }

    RouterController::startSyncRecordExchange();
    reloadProfiles(profile.id());
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::onRenameProfile()
{
    LOG(INFO) << "[ACTION] Rename profile";

    const qint64 profile_id = ui->combo_profile->currentData().toLongLong();
    if (profile_id <= 0)
        return;

    ProfileStore store;

    ProfileConfig profile;
    if (store.find(profile_id, &profile) != Database::FindResult::FOUND)
    {
        MsgBox::warning(this, tr("Failed to read the profile."));
        return;
    }

    const QString name = askProfileName(tr("Rename Profile"), profile.name(), profile_id);
    if (name.isEmpty())
        return;

    if (store.find(profile_id, &profile) != Database::FindResult::FOUND)
    {
        LOG(ERROR) << "Unable to read profile" << profile_id;
        MsgBox::warning(this, tr("Failed to read the profile."));
        return;
    }

    profile.setName(name);

    if (!store.modify(profile))
    {
        MsgBox::warning(this, tr("Unable to rename profile."));
        return;
    }

    RouterController::startSyncRecordExchange();
    reloadProfiles(profile_id);
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::onDeleteProfile()
{
    LOG(INFO) << "[ACTION] Delete profile";

    const qint64 profile_id = ui->combo_profile->currentData().toLongLong();
    if (profile_id <= 0)
        return;

    if (MsgBox::question(this,
            tr("Are you sure you want to delete profile \"%1\"?").arg(ui->combo_profile->currentText()),
            MsgBox::Yes | MsgBox::No) != MsgBox::Yes)
    {
        return;
    }

    if (!ProfileStore().remove(profile_id))
    {
        MsgBox::warning(this, tr("Unable to delete profile."));
        return;
    }

    RouterController::startSyncRecordExchange();
    reloadProfiles(0);
    emit sig_desktopConfigChanged();
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::onProfilesChanged()
{
    const qint64 shown_profile_id = ui->combo_profile->currentData().toLongLong();

    loadProfileList(shown_profile_id, false);

    const qint64 profile_id = ui->combo_profile->currentData().toLongLong();
    ProfileStore store;
    ProfileConfig profile;

    if (profile_id <= 0)
        profile = store.defaultProfile();
    else if (store.find(profile_id, &profile) != Database::FindResult::FOUND)
        LOG(ERROR) << "Profile" << profile_id << "is not read";

    if (profile_id != shown_profile_id || profile.modifyTime() != profile_modify_time_)
        showProfile(false);
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::onDesktopFeatureChanged()
{
    LOG(INFO) << "[ACTION] Desktop feature changed";
    saveProfile();
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::onSelectRecordingPath()
{
    LOG(INFO) << "[ACTION] Select recording path";

    QString path = QFileDialog::getExistingDirectory(
        this, tr("Choose path"), ui->edit_record_dir->text(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);

    if (path.isEmpty())
    {
        LOG(INFO) << "[ACTION] Recording path selection rejected";
        return;
    }

    LOG(INFO) << "[ACTION] Recording path selected:" << path;
    ui->edit_record_dir->setText(path);
    onDesktopFeatureChanged();
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::loadProfileList(qint64 profile_id, bool warn)
{
    QList<ProfileConfig> profiles;
    if (ProfileStore().list(&profiles) == Database::ReadResult::FAILED && warn)
        MsgBox::warning(this, tr("Failed to read the list of profiles."));

    {
        QSignalBlocker blocker(ui->combo_profile);

        const QIcon icon(":/img/dashboard-layout.svg");

        ui->combo_profile->clear();
        for (const ProfileConfig& profile : std::as_const(profiles))
        {
            ui->combo_profile->addItem(icon,
                                       profile.isDefault() ? tr("Default") : profile.name(),
                                       profile.isDefault() ? qint64(0) : profile.id());
        }

        const int index = ui->combo_profile->findData(profile_id);
        ui->combo_profile->setCurrentIndex(index >= 0 ? index : 0);
    }
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::reloadProfiles(qint64 profile_id, bool warn)
{
    loadProfileList(profile_id, warn);
    showProfile(warn);
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::showProfile(bool warn)
{
    ProfileStore store;
    const qint64 profile_id = ui->combo_profile->currentData().toLongLong();

    proto::control::Config desktop_config;
    quint32 udp_methods = 0;

    if (profile_id <= 0)
    {
        const ProfileConfig profile = store.defaultProfile();
        desktop_config = profile.desktopConfig();
        udp_methods = profile.udpMethods();
        profile_modify_time_ = profile.modifyTime();
    }
    else
    {
        ProfileConfig profile;
        const Database::FindResult result = store.find(profile_id, &profile);
        profile_modify_time_ = profile.modifyTime();
        if (result == Database::FindResult::FOUND)
        {
            desktop_config = profile.desktopConfig();
            udp_methods = profile.udpMethods();
        }
        else
        {
            desktop_config = defaultDesktopConfig();
            udp_methods = UDP_METHOD_ALL;

            if (!warn)
                LOG(ERROR) << "Profile" << profile_id << "is not read:" << result;
            else if (result == Database::FindResult::UNREADABLE)
                MsgBox::warning(this, tr("The profile is damaged. Fix or delete it."));
            else
                MsgBox::warning(this, tr("Failed to read the profile."));
        }
    }

    ui->action_rename->setEnabled(profile_id > 0);
    ui->action_delete->setEnabled(profile_id > 0);

    const QList<QWidget*> controls = ui->profiles_content->findChildren<QWidget*>();
    std::vector<QSignalBlocker> blockers;
    blockers.reserve(static_cast<size_t>(controls.size()));
    for (QWidget* control : controls)
        blockers.emplace_back(control);

    ui->checkbox_audio->setChecked(desktop_config.audio());
    ui->checkbox_clipboard->setChecked(desktop_config.clipboard());
    ui->checkbox_cursor_shape->setChecked(desktop_config.cursor_shape());
    ui->checkbox_enable_cursor_pos->setChecked(desktop_config.cursor_position());
    ui->checkbox_desktop_effects->setChecked(!desktop_config.effects());
    ui->checkbox_desktop_wallpaper->setChecked(!desktop_config.wallpaper());
    ui->checkbox_lock_at_disconnect->setChecked(desktop_config.lock_at_disconnect());
    ui->checkbox_block_remote_input->setChecked(desktop_config.block_input());
    ui->checkbox_send_key_combinations->setChecked(!desktop_config.disable_key_combinations());

    QSize preferred(desktop_config.preferred_resolution().width(),
                    desktop_config.preferred_resolution().height());
    int resolution_index = 0;
    if (!preferred.isEmpty())
    {
        resolution_index = ui->combo_resolution->findData(preferred);
        if (resolution_index < 0)
        {
            ui->combo_resolution->addItem(
                QString("%1x%2").arg(preferred.width()).arg(preferred.height()), preferred);
            resolution_index = ui->combo_resolution->count() - 1;
        }
    }
    ui->combo_resolution->setCurrentIndex(resolution_index);

    ui->combo_quality->setCurrentIndex(ui->combo_quality->findData(desktop_config.quality()));
    ui->checkbox_preferred_size->setChecked(!desktop_config.disable_preferred_size());

    ui->checkbox_record_autostart->setChecked(desktop_config.record_sessions());
    ui->edit_record_dir->setText(recordingPath(desktop_config));

    ui->checkbox_udp_direct->setChecked(udp_methods & UDP_METHOD_DIRECT);
    ui->checkbox_udp_hole_punching->setChecked(udp_methods & UDP_METHOD_HOLE_PUNCHING);
    ui->checkbox_udp_pcp->setChecked(udp_methods & UDP_METHOD_PCP);
    ui->checkbox_udp_natpmp->setChecked(udp_methods & UDP_METHOD_NAT_PMP);
    ui->checkbox_udp_upnp->setChecked(udp_methods & UDP_METHOD_UPNP);
}

//--------------------------------------------------------------------------------------------------
ProfileConfig ProfilesTab::profileFromUi() const
{
    proto::control::Config desktop_config;
    desktop_config.set_audio(ui->checkbox_audio->isChecked());
    desktop_config.set_clipboard(ui->checkbox_clipboard->isChecked());
    desktop_config.set_cursor_shape(ui->checkbox_cursor_shape->isChecked());
    desktop_config.set_cursor_position(ui->checkbox_enable_cursor_pos->isChecked());
    desktop_config.set_effects(!ui->checkbox_desktop_effects->isChecked());
    desktop_config.set_wallpaper(!ui->checkbox_desktop_wallpaper->isChecked());
    desktop_config.set_lock_at_disconnect(ui->checkbox_lock_at_disconnect->isChecked());
    desktop_config.set_block_input(ui->checkbox_block_remote_input->isChecked());
    desktop_config.set_disable_preferred_size(!ui->checkbox_preferred_size->isChecked());
    desktop_config.set_quality(ui->combo_quality->currentData().toUInt());
    desktop_config.set_disable_key_combinations(!ui->checkbox_send_key_combinations->isChecked());
    desktop_config.set_record_sessions(ui->checkbox_record_autostart->isChecked());
    desktop_config.set_recording_path(ui->edit_record_dir->text().toStdString());

    QSize preferred = ui->combo_resolution->currentData().toSize();
    if (preferred.isValid())
    {
        proto::control::Size* resolution = desktop_config.mutable_preferred_resolution();
        resolution->set_width(preferred.width());
        resolution->set_height(preferred.height());
    }

    quint32 udp_methods = 0;
    if (ui->checkbox_udp_direct->isChecked())
        udp_methods |= UDP_METHOD_DIRECT;
    if (ui->checkbox_udp_hole_punching->isChecked())
        udp_methods |= UDP_METHOD_HOLE_PUNCHING;
    if (ui->checkbox_udp_pcp->isChecked())
        udp_methods |= UDP_METHOD_PCP;
    if (ui->checkbox_udp_natpmp->isChecked())
        udp_methods |= UDP_METHOD_NAT_PMP;
    if (ui->checkbox_udp_upnp->isChecked())
        udp_methods |= UDP_METHOD_UPNP;

    ProfileConfig profile;
    profile.setDesktopConfig(desktop_config);
    profile.setUdpMethods(udp_methods);
    return profile;
}

//--------------------------------------------------------------------------------------------------
QString ProfilesTab::askProfileName(const QString& title, const QString& name, qint64 own_profile_id)
{
    AutoQPointer<QInputDialog> dialog(new QInputDialog(this));
    dialog->setWindowTitle(title);
    dialog->setLabelText(tr("Name:"));
    dialog->setTextValue(name);

    for (;;)
    {
        if (dialog->exec() != QDialog::Accepted)
            return QString();

        const QString value = dialog->textValue().trimmed();
        if (value.isEmpty())
        {
            MsgBox::warning(dialog, tr("Name cannot be empty."));
            continue;
        }

        if (value.length() > ProfileConfig::kMaxNameLength)
        {
            MsgBox::warning(dialog,
                tr("Too long name. The maximum length of the name is %n characters.",
                   "", ProfileConfig::kMaxNameLength));
            continue;
        }

        bool exists = false;
        for (int i = 0; i < ui->combo_profile->count(); ++i)
        {
            if (ui->combo_profile->itemData(i).toLongLong() != own_profile_id &&
                ui->combo_profile->itemText(i).compare(value, Qt::CaseInsensitive) == 0)
            {
                exists = true;
                break;
            }
        }

        if (exists)
        {
            MsgBox::warning(dialog, tr("A profile with this name already exists."));
            continue;
        }

        return value;
    }
}

//--------------------------------------------------------------------------------------------------
void ProfilesTab::saveProfile()
{
    ProfileStore store;
    const qint64 profile_id = ui->combo_profile->currentData().toLongLong();

    ProfileConfig profile = profileFromUi();

    if (profile_id <= 0)
    {
        ProfileConfig default_profile = store.defaultProfile();
        default_profile.setDesktopConfig(profile.desktopConfig());
        default_profile.setUdpMethods(profile.udpMethods());
        profile = default_profile;
    }
    else
    {
        profile.setId(profile_id);
        profile.setName(ui->combo_profile->currentText());
    }

    if (!store.modify(profile))
    {
        MsgBox::warning(this, tr("Unable to save profile."));
        return;
    }

    profile_modify_time_ = profile.modifyTime();

    RouterController::startSyncRecordExchange();
    emit sig_desktopConfigChanged();
}
