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

#include "base/update/update_platform.h"

#include <QStandardPaths>

#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#include "base/linux/linux_util.h"
#endif // defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)

//--------------------------------------------------------------------------------------------------
// static
QString UpdatePlatform::os()
{
    QString os;
#if defined(Q_OS_WINDOWS)
    os = "windows";
#elif defined(Q_OS_ANDROID)
    os = "android";
#elif defined(Q_OS_LINUX)
    os = "linux";
#elif defined(Q_OS_MACOS)
    os = "macosx";
#else
#error Unknown OS
#endif

    return os;
}

//--------------------------------------------------------------------------------------------------
// static
QString UpdatePlatform::arch()
{
    QString arch;
#if defined(Q_PROCESSOR_X86_64)
    arch = "x86_64";
#elif defined(Q_PROCESSOR_X86_32)
    arch = "x86";
#elif defined(Q_PROCESSOR_ARM_32)
    arch = "arm";
#elif defined(Q_PROCESSOR_ARM_64)
    arch = "arm64";
#else
#error Unknown architecture
#endif

    return arch;
}

//--------------------------------------------------------------------------------------------------
// static
QString UpdatePlatform::format()
{
    QString format;
#if defined(Q_OS_WINDOWS)
    format = "msi";
#elif defined(Q_OS_ANDROID)
    format = "apk";
#elif defined(Q_OS_LINUX)
    // ALT Linux has apt-get, but it installs rpm packages.
    if (LinuxUtil::isAltLinux())
        format = "rpm";
    else if (!QStandardPaths::findExecutable("apt-get").isEmpty())
        format = "deb";
    else if (!QStandardPaths::findExecutable("dnf").isEmpty())
        format = "rpm";
#elif defined(Q_OS_MACOS)
    format = "pkg";
#endif

    return format;
}
