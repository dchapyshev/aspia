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

#ifndef COMMON_DESKTOP_DIAGNOSTICS_H
#define COMMON_DESKTOP_DIAGNOSTICS_H

#include <QString>

// Checks of the computer for known problems that affect the work of the application.
class Diagnostics
{
public:
    struct Result
    {
        // Name of the problem.
        QString name;

        // Page on the site of the application with the description of the problem and its solution.
        QString url;

        // True if the problem is detected.
        bool detected = false;
    };

    // AMD Zen 2 processor without the microcode that fixes Zenbleed (CVE-2023-20593). Such a processor
    // sometimes produces wrong results in AVX2 code, which appear as colored spots in the desktop image.
    static Result checkZenbleed();

private:
    Q_DISABLE_COPY_MOVE(Diagnostics)
};

#endif // COMMON_DESKTOP_DIAGNOSTICS_H
