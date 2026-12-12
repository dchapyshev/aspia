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

#ifndef BASE_UPDATE_UPDATE_SERVER_H
#define BASE_UPDATE_UPDATE_SERVER_H

#include <QVersionNumber>

// The source of the updates, the official server or a mirror of it.
class UpdateServer
{
public:
    // An empty |server| means the official one.
    static bool isOfficial(const QString& server);

    // The directory the files of |version| lie in. The official server keeps them at |path| the
    // manifest names, and a mirror keeps them in its files/<version> directory.
    static QString filesPath(const QString& server, const QString& path, const QVersionNumber& version);

private:
    Q_DISABLE_COPY_MOVE(UpdateServer)
};

#endif // BASE_UPDATE_UPDATE_SERVER_H
