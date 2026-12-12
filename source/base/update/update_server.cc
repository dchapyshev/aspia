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

#include "base/update/update_server.h"

#include <QUrl>

#include "base/build_config.h"

//--------------------------------------------------------------------------------------------------
// static
bool UpdateServer::isOfficial(const QString& server)
{
    if (server.isEmpty())
        return true;

    // The official server is told by its host and path, however the scheme and the port are written.
    const QUrl official_url(kUpdateServer);
    const QUrl server_url(server);

    return server_url.host() == official_url.host() &&
           server_url.adjusted(QUrl::StripTrailingSlash).path() == official_url.path();
}

//--------------------------------------------------------------------------------------------------
// static
QString UpdateServer::filesPath(const QString& server, const QString& path, const QVersionNumber& version)
{
    QString files_path = isOfficial(server) ? path : server + "/files/" + version.toString();
    while (files_path.endsWith('/'))
        files_path.chop(1);

    return files_path;
}
