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

#include "base/update/update_channel.h"

#include "base/build_config.h"

namespace {

//--------------------------------------------------------------------------------------------------
qsizetype channelIndex(const QString& channel)
{
    auto it = std::find(kUpdateChannels.cbegin(), kUpdateChannels.cend(), channel);
    if (it == kUpdateChannels.cend())
        return -1;

    return it - kUpdateChannels.cbegin();
}

} // namespace

//--------------------------------------------------------------------------------------------------
// static
bool UpdateChannel::isValid(const QString& channel)
{
    return channelIndex(channel) >= 0;
}

//--------------------------------------------------------------------------------------------------
// static
bool UpdateChannel::isSameOrMoreStable(const QString& channel, const QString& other_channel)
{
    const qsizetype index = channelIndex(channel);
    return index >= 0 && index <= channelIndex(other_channel);
}

//--------------------------------------------------------------------------------------------------
// static
QStringList UpdateChannel::sameAndLessStable(const QString& channel)
{
    QStringList channels;

    const qsizetype index = channelIndex(channel);
    if (index < 0)
        return channels;

    for (auto it = kUpdateChannels.cbegin() + index; it != kUpdateChannels.cend(); ++it)
        channels.emplaceBack(*it);

    return channels;
}

//--------------------------------------------------------------------------------------------------
// static
QStringList UpdateChannel::sameAndMoreStable(const QString& channel)
{
    QStringList channels;

    const qsizetype index = channelIndex(channel);
    if (index < 0)
        return channels;

    for (auto it = kUpdateChannels.cbegin(); it != kUpdateChannels.cbegin() + index + 1; ++it)
        channels.emplaceBack(*it);

    return channels;
}

//--------------------------------------------------------------------------------------------------
// static
QString UpdateChannel::nextLessStable(const QString& channel)
{
    const qsizetype index = channelIndex(channel);
    if (index < 0 || index + 1 >= std::ssize(kUpdateChannels))
        return QString();

    return kUpdateChannels[index + 1].toString();
}
