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

#include "base/linux/linux_util.h"

#include <QFile>

//--------------------------------------------------------------------------------------------------
// static
bool LinuxUtil::isAltLinux()
{
    return QFile::exists("/etc/altlinux-release");
}

//--------------------------------------------------------------------------------------------------
// static
bool LinuxUtil::isSuse()
{
    QFile file("/etc/os-release");
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return false;

    static const qint64 kMaxFileSize = 64 * 1024;

    const QList<QByteArray> lines = file.read(kMaxFileSize).split('\n');
    for (const QByteArray& line : lines)
    {
        if ((line.startsWith("ID=") || line.startsWith("ID_LIKE=")) && line.contains("suse"))
            return true;
    }

    return false;
}
