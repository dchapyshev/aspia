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

#include "host/terminal_access.h"

#include <gtest/gtest.h>

#include "proto/terminal.h"

//--------------------------------------------------------------------------------------------------
TEST(TerminalAccessTest, RequiresExplicitHostApprovalAndTerminalPermission)
{
    User user;
    user.entry_id = 17;
    user.name = "alice";
    user.flags = User::ENABLED;
    user.sessions = proto::peer::SESSION_TYPE_TERMINAL;

    EXPECT_FALSE(allowsAdministratorTerminal(user, 17, "alice"));
    user.flags |= User::ALLOW_ADMINISTRATOR_TERMINAL;
    EXPECT_TRUE(allowsAdministratorTerminal(user, 17, "Alice"));
    EXPECT_FALSE(allowsAdministratorTerminal(user, 17, "other"));
    EXPECT_FALSE(allowsAdministratorTerminal(user, 16, "alice"));

    user.sessions = proto::peer::SESSION_TYPE_DESKTOP;
    EXPECT_FALSE(allowsAdministratorTerminal(user, 17, "alice"));
    user.sessions = proto::peer::SESSION_TYPE_TERMINAL;
    user.flags &= ~User::ENABLED;
    EXPECT_FALSE(allowsAdministratorTerminal(user, 17, "alice"));
}

//--------------------------------------------------------------------------------------------------
TEST(TerminalAccessTest, NoApprovalForTransientAccounts)
{
    User user;
    user.name = "#123456";
    user.flags = User::ENABLED | User::ALLOW_ADMINISTRATOR_TERMINAL;
    user.sessions = proto::peer::SESSION_TYPE_TERMINAL;
    EXPECT_FALSE(allowsAdministratorTerminal(user, 0, user.name));
    EXPECT_FALSE(allowsAdministratorTerminal(User(), 0, QString()));
}

//--------------------------------------------------------------------------------------------------
TEST(TerminalAccessTest, LegacyPeersNeverImplyElevation)
{
    proto::terminal::Credentials credentials;
    ASSERT_TRUE(credentials.ParseFromString("\x0a\x05" "alice"));
    EXPECT_FALSE(credentials.request_administrator());

    proto::terminal::HostToClient response;
    ASSERT_TRUE(response.ParseFromString("\x12\x02\x08\x01"));
    EXPECT_EQ(response.result().code(), proto::terminal::Result::CODE_SUCCESS);
    EXPECT_FALSE(response.result().administrator());
    EXPECT_FALSE(response.has_access_policy());
}

#if defined(Q_OS_WINDOWS)
//--------------------------------------------------------------------------------------------------
TEST(TerminalAccessTest, OnlyExplicitSecurePromptPoliciesAreEligible)
{
    using TerminalAccess::requiresSecurePrompt;
    EXPECT_FALSE(requiresSecurePrompt(0, 1, 5));
    EXPECT_FALSE(requiresSecurePrompt(1, 0, 5));
    EXPECT_FALSE(requiresSecurePrompt(1, 1, 0));
    EXPECT_FALSE(requiresSecurePrompt(1, 1, 3));
    EXPECT_FALSE(requiresSecurePrompt(1, 1, 4));
    EXPECT_FALSE(requiresSecurePrompt(1, 1, 6));
    EXPECT_TRUE(requiresSecurePrompt(1, 1, 1));
    EXPECT_TRUE(requiresSecurePrompt(1, 1, 2));
    EXPECT_TRUE(requiresSecurePrompt(1, 1, 5));
}

//--------------------------------------------------------------------------------------------------
TEST(TerminalAccessTest, UnknownOrInconsistentTokenStateFailsClosed)
{
    using TerminalAccess::Token;
    using TerminalAccess::classifyToken;
    EXPECT_EQ(classifyToken(TokenElevationTypeDefault, 1), Token::UNKNOWN);
    EXPECT_EQ(classifyToken(TokenElevationTypeFull, 0), Token::UNKNOWN);
    EXPECT_EQ(classifyToken(TokenElevationTypeLimited, 1), Token::UNKNOWN);
    EXPECT_EQ(classifyToken(TokenElevationTypeDefault, 0), Token::STANDARD);
    EXPECT_EQ(classifyToken(TokenElevationTypeLimited, 0), Token::LIMITED);
    EXPECT_EQ(classifyToken(TokenElevationTypeFull, 1), Token::FULL);

    using TerminalAccess::allowsAgent;
    EXPECT_FALSE(allowsAgent(Token::UNKNOWN, false, false));
    EXPECT_FALSE(allowsAgent(Token::UNKNOWN, true, true));
    EXPECT_FALSE(allowsAgent(Token::STANDARD, true, true));
    EXPECT_FALSE(allowsAgent(Token::LIMITED, true, true));
    EXPECT_FALSE(allowsAgent(Token::FULL, false, true));
    EXPECT_FALSE(allowsAgent(Token::FULL, true, false));
    EXPECT_TRUE(allowsAgent(Token::LIMITED, false, false));
    EXPECT_TRUE(allowsAgent(Token::STANDARD, false, false));
    EXPECT_TRUE(allowsAgent(Token::FULL, true, true));
}

//--------------------------------------------------------------------------------------------------
TEST(TerminalAccessTest, ApprovalHelperMustHaveCompletedSuccessfully)
{
    using TerminalAccess::consentSucceeded;
    EXPECT_FALSE(consentSucceeded(WAIT_TIMEOUT, true, 0));
    EXPECT_FALSE(consentSucceeded(WAIT_FAILED, true, 0));
    EXPECT_FALSE(consentSucceeded(WAIT_OBJECT_0, false, 0));
    EXPECT_FALSE(consentSucceeded(WAIT_OBJECT_0, true, ERROR_CANCELLED));
    EXPECT_FALSE(consentSucceeded(WAIT_OBJECT_0, true, STILL_ACTIVE));
    EXPECT_TRUE(consentSucceeded(WAIT_OBJECT_0, true, 0));
}
#endif // defined(Q_OS_WINDOWS)
