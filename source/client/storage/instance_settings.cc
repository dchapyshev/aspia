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

#include "client/storage/instance_settings.h"

#include <QFile>
#include <QVersionNumber>

#include <mutex>

#include "version.h"
#include "base/logging.h"
#include "base/files/base_paths.h"
#include "client/config.h"

namespace {

QString g_test_file_path;
QString g_selected_id;

const QString kDirectoryName = "client";

const QString kVersionParam = "version";
const QString kTabStateParam = "tab_state";
const QString kQuickConnectHistoryParam = "quick_connect_history";
const QString kLocalGroupExpandedParam = "local_group_expanded";
const QString kWorkspaceExpandedParam = "workspace_expanded";
const QString kRouterGroupExpandedParam = "router_group_expanded";
const QString kFileTransferPathParam = "file_transfer_path";

//--------------------------------------------------------------------------------------------------
QString scopedKey(const QString& prefix, qint64 entry_id)
{
    return prefix + "/" + QString::number(entry_id);
}

//--------------------------------------------------------------------------------------------------
void writeExpanded(QSettings& settings, const QString& key, bool expanded, bool default_expanded)
{
    // Store only the deviation from the default to keep the file small.
    if (expanded == default_expanded)
        settings.remove(key);
    else
        settings.setValue(key, expanded);
}

//--------------------------------------------------------------------------------------------------
QString remotePathKey(const HostConfig& host)
{
    if (!host.hasPermanentId())
        return QString();

    if (host.entryId() > 0)
        return scopedKey(kFileTransferPathParam + "/remote/local", host.entryId());

    return kFileTransferPathParam + "/remote/router/" + QString::number(stringToHostId(host.address()));
}

//--------------------------------------------------------------------------------------------------
void writePath(QSettings& settings, const QString& key, const QString& path)
{
    if (path.isEmpty())
        settings.remove(key);
    else
        settings.setValue(key, path);
}

} // namespace

//--------------------------------------------------------------------------------------------------
InstanceSettings::InstanceSettings()
    : settings_(filePath(), QSettings::IniFormat)
{
    static std::once_flag version_check_flag;
    std::call_once(version_check_flag, [this]()
    {
        QVersionNumber stored = QVersionNumber::fromString(settings_.value(kVersionParam).toString());
        QVersionNumber current = QVersionNumber::fromString(ASPIA_VERSION_SHORT_STRING);

        if (stored < current)
        {
            LOG(INFO) << "Settings version changed from" << stored.toString() << "to" << current.toString();
            settings_.remove(kLocalGroupExpandedParam);
            settings_.remove(kWorkspaceExpandedParam);
            settings_.remove(kRouterGroupExpandedParam);
            settings_.remove(kFileTransferPathParam);
        }
    });
}

//--------------------------------------------------------------------------------------------------
InstanceSettings::~InstanceSettings()
{
    settings_.setValue(kVersionParam, QString::fromLatin1(ASPIA_VERSION_SHORT_STRING));
}

//--------------------------------------------------------------------------------------------------
// static
void InstanceSettings::select(const QString& id)
{
    g_selected_id = id;
}

//--------------------------------------------------------------------------------------------------
// static
void InstanceSettings::remove(const QString& id)
{
    const QString dir_path = BasePaths::appUserDataDir();
    if (dir_path.isEmpty() || id.isEmpty())
        return;

    QFile::remove(dir_path + '/' + kDirectoryName + '/' + id + ".ini");
}

//--------------------------------------------------------------------------------------------------
// static
QString InstanceSettings::filePath()
{
    if (!g_test_file_path.isEmpty())
        return g_test_file_path;

    const QString dir_path = BasePaths::appUserDataDir();
    if (dir_path.isEmpty() || g_selected_id.isEmpty())
        return QString();

    return dir_path + '/' + kDirectoryName + '/' + g_selected_id + ".ini";
}

//--------------------------------------------------------------------------------------------------
// static
void InstanceSettings::setFilePathForTesting(const QString& file_path)
{
    g_test_file_path = file_path;
}

//--------------------------------------------------------------------------------------------------
QVariantMap InstanceSettings::tabState(const QString& name) const
{
    return settings_.value(kTabStateParam + "/" + name).toMap();
}

//--------------------------------------------------------------------------------------------------
void InstanceSettings::setTabState(const QString& name, const QVariantMap& state)
{
    settings_.setValue(kTabStateParam + "/" + name, state);
}

//--------------------------------------------------------------------------------------------------
QStringList InstanceSettings::quickConnectHistory() const
{
    return settings_.value(kQuickConnectHistoryParam).toStringList();
}

//--------------------------------------------------------------------------------------------------
void InstanceSettings::setQuickConnectHistory(const QStringList& history)
{
    settings_.setValue(kQuickConnectHistoryParam, history);
}

//--------------------------------------------------------------------------------------------------
bool InstanceSettings::isLocalGroupExpanded(qint64 group_id) const
{
    return settings_.value(kLocalGroupExpandedParam + "/" + QString::number(group_id), true).toBool();
}

//--------------------------------------------------------------------------------------------------
void InstanceSettings::setLocalGroupExpanded(qint64 group_id, bool expanded)
{
    QString key = kLocalGroupExpandedParam + "/" + QString::number(group_id);

    // Default is true: store only the deviation from the default to keep the settings file small.
    if (expanded)
        settings_.remove(key);
    else
        settings_.setValue(key, false);
}

//--------------------------------------------------------------------------------------------------
void InstanceSettings::removeLocalGroupExpanded(qint64 group_id)
{
    settings_.remove(kLocalGroupExpandedParam + "/" + QString::number(group_id));
}

//--------------------------------------------------------------------------------------------------
bool InstanceSettings::isWorkspaceExpanded(qint64 workspace_id) const
{
    return settings_.value(scopedKey(kWorkspaceExpandedParam, workspace_id), false).toBool();
}

//--------------------------------------------------------------------------------------------------
void InstanceSettings::setWorkspaceExpanded(qint64 workspace_id, bool expanded)
{
    writeExpanded(settings_, scopedKey(kWorkspaceExpandedParam, workspace_id), expanded, false);
}

//--------------------------------------------------------------------------------------------------
bool InstanceSettings::isRouterGroupExpanded(qint64 group_id) const
{
    return settings_.value(scopedKey(kRouterGroupExpandedParam, group_id), true).toBool();
}

//--------------------------------------------------------------------------------------------------
void InstanceSettings::setRouterGroupExpanded(qint64 group_id, bool expanded)
{
    writeExpanded(settings_, scopedKey(kRouterGroupExpandedParam, group_id), expanded, true);
}

//--------------------------------------------------------------------------------------------------
QString InstanceSettings::fileTransferLocalPath() const
{
    return settings_.value(kFileTransferPathParam + "/local").toString();
}

//--------------------------------------------------------------------------------------------------
void InstanceSettings::setFileTransferLocalPath(const QString& path)
{
    writePath(settings_, kFileTransferPathParam + "/local", path);
}

//--------------------------------------------------------------------------------------------------
QString InstanceSettings::fileTransferRemotePath(const HostConfig& host) const
{
    const QString key = remotePathKey(host);
    if (key.isEmpty())
        return QString();

    return settings_.value(key).toString();
}

//--------------------------------------------------------------------------------------------------
void InstanceSettings::setFileTransferRemotePath(const HostConfig& host, const QString& path)
{
    const QString key = remotePathKey(host);
    if (!key.isEmpty())
        writePath(settings_, key, path);
}
