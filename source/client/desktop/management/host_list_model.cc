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

#include "client/desktop/management/host_list_model.h"

#include <QDateTime>
#include <QIcon>
#include <QLocale>

#include "base/build_config.h"
#include "base/logging.h"
#include "proto/router_client.h"

namespace {

//--------------------------------------------------------------------------------------------------
QString timestampToString(qint64 timestamp)
{
    if (timestamp <= 0)
        return QString();

    return QLocale::system().toString(
        QDateTime::fromSecsSinceEpoch(timestamp), QLocale::ShortFormat);
}

//--------------------------------------------------------------------------------------------------
// An unnamed host is shown by the name of the computer it runs on.
QString hostName(const RouterHost& host)
{
    return host.display_name.isEmpty() ? host.computer_name : host.display_name;
}

} // namespace

//--------------------------------------------------------------------------------------------------
HostListModel::HostListModel(QList<Column> columns, QObject* parent)
    : QAbstractTableModel(parent),
      columns_(std::move(columns))
{
    // Whether the host is connected is drawn once, on the leftmost of the two columns that name
    // the host.
    const int host_id_section = static_cast<int>(columns_.indexOf(Column::HOST_ID));
    const int name_section = static_cast<int>(columns_.indexOf(Column::DISPLAY_NAME));

    if (host_id_section < 0)
        icon_section_ = name_section;
    else if (name_section < 0)
        icon_section_ = host_id_section;
    else
        icon_section_ = qMin(host_id_section, name_section);
}

//--------------------------------------------------------------------------------------------------
HostListModel::~HostListModel() = default;

//--------------------------------------------------------------------------------------------------
void HostListModel::setHosts(const QList<RouterHost>& hosts)
{
    beginResetModel();
    hosts_ = hosts;
    endResetModel();
}

//--------------------------------------------------------------------------------------------------
void HostListModel::setWorkspaceNames(const QHash<qint64, QString>& names)
{
    workspace_names_ = names;

    const int workspace_section = static_cast<int>(columns_.indexOf(Column::WORKSPACE));
    const int last_row = rowCount() - 1;
    if (workspace_section < 0 || last_row < 0)
        return;

    emit dataChanged(index(0, workspace_section), index(last_row, workspace_section),
                     { Qt::DisplayRole });
}

//--------------------------------------------------------------------------------------------------
const RouterHost* HostListModel::hostAt(int row) const
{
    if (row < 0 || row >= hosts_.size())
        return nullptr;

    return &hosts_[row];
}

//--------------------------------------------------------------------------------------------------
int HostListModel::rowOf(HostId host_id) const
{
    for (int i = 0; i < hosts_.size(); ++i)
    {
        if (hosts_[i].host_id == host_id)
            return i;
    }

    return -1;
}

//--------------------------------------------------------------------------------------------------
HostListModel::Column HostListModel::columnAt(int section) const
{
    CHECK(section >= 0 && section < columns_.size());
    return columns_[section];
}

//--------------------------------------------------------------------------------------------------
int HostListModel::sectionOf(Column column) const
{
    return static_cast<int>(columns_.indexOf(column));
}

//--------------------------------------------------------------------------------------------------
proto::router::HostSort HostListModel::hostSort(int section, Qt::SortOrder order) const
{
    proto::router::HostSort sort;
    if (section < 0 || section >= columns_.size())
        return sort;

    switch (columns_[section])
    {
        case Column::HOST_ID:
            sort.set_field(proto::router::HostSort::FIELD_HOST_ID);
            break;
        case Column::DISPLAY_NAME:
            sort.set_field(proto::router::HostSort::FIELD_NAME);
            break;
        case Column::COMPUTER_NAME:
            sort.set_field(proto::router::HostSort::FIELD_COMPUTER_NAME);
            break;
        case Column::ADDRESS:
            sort.set_field(proto::router::HostSort::FIELD_ADDRESS);
            break;
        case Column::COMMENT:
            sort.set_field(proto::router::HostSort::FIELD_COMMENT);
            break;
        case Column::WORKSPACE:
            sort.set_field(proto::router::HostSort::FIELD_WORKSPACE);
            break;
        case Column::OS:
            sort.set_field(proto::router::HostSort::FIELD_OS_NAME);
            break;
        case Column::VERSION:
            sort.set_field(proto::router::HostSort::FIELD_VERSION);
            break;
        case Column::UPDATE_CHANNEL:
            sort.set_field(proto::router::HostSort::FIELD_UPDATE_CHANNEL);
            break;
        case Column::ARCH:
            sort.set_field(proto::router::HostSort::FIELD_CPU_ARCH);
            break;
        case Column::LAST_CONNECT:
            sort.set_field(proto::router::HostSort::FIELD_LAST_CONNECT);
            break;
        case Column::LAST_MODIFY:
            sort.set_field(proto::router::HostSort::FIELD_LAST_MODIFY);
            break;
        case Column::STATUS:
            sort.set_field(proto::router::HostSort::FIELD_STATUS);
            break;
    }

    sort.set_descending(order == Qt::DescendingOrder);
    return sort;
}

//--------------------------------------------------------------------------------------------------
int HostListModel::rowCount(const QModelIndex& parent) const
{
    // A table has its rows at the root and nothing below them.
    if (parent.isValid())
        return 0;

    return static_cast<int>(hosts_.size());
}

//--------------------------------------------------------------------------------------------------
int HostListModel::columnCount(const QModelIndex& parent) const
{
    if (parent.isValid())
        return 0;

    return static_cast<int>(columns_.size());
}

//--------------------------------------------------------------------------------------------------
QVariant HostListModel::data(const QModelIndex& index, int role) const
{
    const RouterHost* host = hostAt(index.row());
    if (!host || index.column() < 0 || index.column() >= columns_.size())
        return QVariant();

    if (role == Qt::DecorationRole)
    {
        if (index.column() != icon_section_)
            return QVariant();

        return QIcon(host->online ? ":/img/computer-online.svg" : ":/img/computer-offline.svg");
    }

    if (role == Qt::ToolTipRole)
        return columns_[index.column()] == Column::COMMENT ? host->comment : QVariant();

    if (role != Qt::DisplayRole)
        return QVariant();

    return textAt(*host, columns_[index.column()]);
}

//--------------------------------------------------------------------------------------------------
QVariant HostListModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return QVariant();

    if (section < 0 || section >= columns_.size())
        return QVariant();

    switch (columns_[section])
    {
        case Column::HOST_ID:
            return tr("Host ID");

        case Column::DISPLAY_NAME:
            return tr("Display Name");

        case Column::COMPUTER_NAME:
            return tr("Computer Name");

        case Column::ADDRESS:
            return tr("Address");

        case Column::COMMENT:
            return tr("Comment");

        case Column::WORKSPACE:
            return tr("Space");

        case Column::OS:
            return tr("Operating System");

        case Column::VERSION:
            return tr("Version");

        case Column::UPDATE_CHANNEL:
            return tr("Update Channel");

        case Column::ARCH:
            return tr("Architecture");

        case Column::LAST_CONNECT:
            return tr("Last Connection");

        case Column::LAST_MODIFY:
            return tr("Last Modify");

        case Column::STATUS:
            return tr("Status");
    }

    return QVariant();
}

//--------------------------------------------------------------------------------------------------
QString HostListModel::textAt(const RouterHost& host, Column column) const
{
    switch (column)
    {
        case Column::HOST_ID:
            return QString::number(host.host_id);

        case Column::DISPLAY_NAME:
            return hostName(host);

        case Column::COMPUTER_NAME:
            return host.computer_name;

        case Column::ADDRESS:
            return host.address;

        case Column::COMMENT:
        {
            QString comment = host.comment;
            return comment.replace("\r\n", " ").replace('\n', ' ').replace('\r', ' ');
        }

        case Column::WORKSPACE:
            return workspace_names_.value(host.workspace_id);

        case Column::OS:
            return host.os_name;

        case Column::VERSION:
            return host.version;

        case Column::UPDATE_CHANNEL:
        {
            if (host.update_channel.isEmpty())
                return tr("None");
            if (host.update_channel == kStableUpdateChannel)
                return tr("Stable");
            if (host.update_channel == kBetaUpdateChannel)
                return tr("Beta");
            if (host.update_channel == kAlphaUpdateChannel)
                return tr("Alpha");
            return host.update_channel;
        }

        case Column::ARCH:
            return host.cpu_arch;

        case Column::LAST_CONNECT:
            return timestampToString(host.last_connect);

        case Column::LAST_MODIFY:
            return timestampToString(host.last_modify);

        case Column::STATUS:
            return host.online ? tr("Online") : tr("Offline");
    }

    return QString();
}
