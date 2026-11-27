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

#include "base/logging_file.h"

#if defined(Q_OS_WINDOWS)
#include <io.h>
#endif

//--------------------------------------------------------------------------------------------------
LoggingFile::LoggingFile() = default;

//--------------------------------------------------------------------------------------------------
LoggingFile::~LoggingFile()
{
    close();
}

//--------------------------------------------------------------------------------------------------
bool LoggingFile::open(const QString& path)
{
    QMutexLocker lock(&mutex_);

    if (file_.isOpen())
        file_.close();

    file_.setFileName(path);
    return file_.open(QFile::WriteOnly | QFile::Append | QFile::Text);
}

//--------------------------------------------------------------------------------------------------
void LoggingFile::close()
{
    QMutexLocker lock(&mutex_);
    file_.close();
}

//--------------------------------------------------------------------------------------------------
void LoggingFile::write(const char* data, qint64 size)
{
    QMutexLocker lock(&mutex_);
    if (!file_.isOpen())
        return;
    file_.write(data, size);
    file_.flush();
}

//--------------------------------------------------------------------------------------------------
bool LoggingFile::isOpen() const
{
    QMutexLocker lock(&mutex_);
    return file_.isOpen();
}

//--------------------------------------------------------------------------------------------------
qintptr LoggingFile::nativeHandle() const
{
    QMutexLocker lock(&mutex_);
    if (!file_.isOpen())
        return -1;

#if defined(Q_OS_WINDOWS)
    // QFile::handle() returns a C runtime descriptor on Windows, the crash handler needs a HANDLE.
    return static_cast<qintptr>(_get_osfhandle(file_.handle()));
#else
    return static_cast<qintptr>(file_.handle());
#endif
}
