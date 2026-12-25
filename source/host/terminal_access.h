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

#ifndef HOST_TERMINAL_ACCESS_H
#define HOST_TERMINAL_ACCESS_H

#include "base/peer/user.h"
#include "proto/peer.h"

#if defined(Q_OS_WINDOWS)
#include <qt_windows.h>
#endif

// Only the authenticated connection supplies the identity. One-time logins have no database id.
inline bool allowsAdministratorTerminal(const User& user, qint64 authenticated_id, const QString& name)
{
    constexpr quint32 required = User::ENABLED | User::ALLOW_ADMINISTRATOR_TERMINAL;
    return authenticated_id > 0 && user.entry_id == authenticated_id &&
           !name.isEmpty() && user.name.compare(name, Qt::CaseInsensitive) == 0 &&
           (user.flags & required) == required && (user.sessions & proto::peer::SESSION_TYPE_TERMINAL);
}

#if defined(Q_OS_WINDOWS)
namespace TerminalAccess {

enum class Token { UNKNOWN, STANDARD, LIMITED, FULL };

// The two Windows queries must agree. In particular, an elevated non-split token
// cannot provide the per-request consent required by an administrator terminal.
inline Token classifyToken(TOKEN_ELEVATION_TYPE type, DWORD elevated)
{
    if (type == TokenElevationTypeLimited && elevated == 0)
        return Token::LIMITED;
    if (type == TokenElevationTypeFull && elevated == 1)
        return Token::FULL;
    if (type == TokenElevationTypeDefault && elevated == 0)
        return Token::STANDARD;
    return Token::UNKNOWN;
}

inline bool requiresSecurePrompt(DWORD enabled, DWORD secure_desktop, DWORD behavior)
{
    // Require credentials or consent on the secure desktop, including the Windows
    // default for non-Windows binaries. Reject missing, silent and unknown policy.
    return enabled == 1 && secure_desktop == 1 &&
           (behavior == 1 || behavior == 2 || behavior == 5);
}

inline bool allowsAgent(Token token, bool administrator_requested, bool consent_confirmed)
{
    if (administrator_requested)
        return consent_confirmed && token == Token::FULL;
    return token == Token::STANDARD || token == Token::LIMITED;
}

// An IPC connection is not a substitute for a successful approval result.
inline bool consentSucceeded(DWORD wait, bool exit_code_available, DWORD exit_code)
{
    return wait == WAIT_OBJECT_0 && exit_code_available && exit_code == 0;
}

Token tokenState(HANDLE token);
Token currentTokenState();
bool securePromptEnabled();

} // namespace TerminalAccess
#endif // defined(Q_OS_WINDOWS)

#endif // HOST_TERMINAL_ACCESS_H
