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

#include "base/files/file_util.h"

#include <QFile>
#include <QSaveFile>

#if defined(Q_OS_WINDOWS)
#include <QDir>
#include <qt_windows.h>
#endif // defined(Q_OS_WINDOWS)

namespace {

//--------------------------------------------------------------------------------------------------
template <class Container>
bool readFileT(const QString& filename, Container* buffer, qint64 max_size)
{
    if (!buffer)
        return false;

    QFile file(filename);
    if (!file.open(QFile::ReadOnly))
        return false;

    qint64 size = file.size();
    buffer->clear();

    if (size > max_size)
        return false;

    if (size <= 0)
        return true;

    buffer->resize(static_cast<Container::size_type>(size));

    if (file.read(reinterpret_cast<char*>(buffer->data()), buffer->size()) != static_cast<qint64>(size))
    {
        buffer->clear();
        return false;
    }

    return true;
}

} // namespace

//--------------------------------------------------------------------------------------------------
bool writeFile(const QString& filename, const void* data, size_t size)
{
    if (!data)
        return false;

    QSaveFile file(filename);
    if (!file.open(QFile::WriteOnly))
        return false;

    if (file.write(reinterpret_cast<const char*>(data), size) != static_cast<qint64>(size))
        return false;

    return file.commit();
}

//--------------------------------------------------------------------------------------------------
bool writeFile(const QString& filename, const QByteArray& buffer)
{
    return writeFile(filename, buffer.data(), buffer.size());
}

//--------------------------------------------------------------------------------------------------
bool writeFile(const QString& filename, std::string_view buffer)
{
    return writeFile(filename, buffer.data(), buffer.size());
}

//--------------------------------------------------------------------------------------------------
bool readFile(const QString& filename, QByteArray* buffer, qint64 max_size)
{
    return readFileT<QByteArray>(filename, buffer, max_size);
}

//--------------------------------------------------------------------------------------------------
bool readFile(const QString& filename, std::string* buffer, qint64 max_size)
{
    return readFileT<std::string>(filename, buffer, max_size);
}

//--------------------------------------------------------------------------------------------------
bool removeAtNextStart(const QString& filename)
{
#if defined(Q_OS_WINDOWS)
    QString native_filename = QDir::toNativeSeparators(filename);

    return MoveFileExW(reinterpret_cast<const wchar_t*>(native_filename.utf16()), nullptr,
                       MOVEFILE_DELAY_UNTIL_REBOOT) != 0;
#else
    Q_UNUSED(filename);
    return false;
#endif // defined(Q_OS_WINDOWS)
}
