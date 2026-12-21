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

#ifndef BASE_CRASH_HANDLER_H
#define BASE_CRASH_HANDLER_H

#include <QString>

// This function installs the crash handler. After a crash, the crash handler writes a report to the
// log file, and there is a minidump or a core dump. |dump_file_prefix| is the first part of the
// minidump file name. For some operating systems, this function has no effect.
void installCrashHandler(const QString& dump_file_prefix);

// |handle| is the native descriptor of the active log file. The crash handler writes the report
// directly to the log file without the CRT and without user-space locks. If |handle| is -1, this
// function disconnects the log file. For some operating systems, this function has no effect.
void setCrashLogHandle(qintptr handle);

// This function gives a string with the stack trace (with function names) of the thread that calls
// this function. |skip_frames| is the number of frames at the top of the stack that the string does
// not contain. With the default value, the first frame is the caller of this function.
QString captureStackTrace(int skip_frames = 1);

#endif // BASE_CRASH_HANDLER_H
