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

#ifndef BASE_UPDATE_UPDATE_CHANNEL_H
#define BASE_UPDATE_UPDATE_CHANNEL_H

#include <QStringList>

// The order of the update channels. What holds for a channel holds for the less stable ones as well.
class UpdateChannel
{
public:
    static bool isValid(const QString& channel);
    static bool isSameOrMoreStable(const QString& channel, const QString& other_channel);
    static QStringList sameAndLessStable(const QString& channel);
    static QStringList sameAndMoreStable(const QString& channel);
    static QString nextLessStable(const QString& channel);

private:
    Q_DISABLE_COPY_MOVE(UpdateChannel)
};

#endif // BASE_UPDATE_UPDATE_CHANNEL_H
