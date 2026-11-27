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

#ifndef BASE_LOGGING_FILE_H
#define BASE_LOGGING_FILE_H

#include <QFile>
#include <QMutex>

class LoggingFile
{
public:
    LoggingFile();
    ~LoggingFile();

    bool open(const QString& path);
    void close();

    // Thread-safe append.
    void write(const char* data, qint64 size);

    bool isOpen() const;
    qintptr nativeHandle() const;

private:
    mutable QMutex mutex_;
    QFile file_;

    Q_DISABLE_COPY_MOVE(LoggingFile)
};

#endif // BASE_LOGGING_FILE_H
