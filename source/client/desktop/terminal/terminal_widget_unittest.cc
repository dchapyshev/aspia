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

#include "client/desktop/terminal/terminal_widget.h"

#include <QCheckBox>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <gtest/gtest.h>

#include "base/crypto/data_cryptor.h"
#include "base/crypto/random.h"
#include "base/peer/host_id.h"
#include "base/serialization.h"
#include "client/desktop/credentials/credential_panel.h"
#include "client/desktop/terminal/terminal_window.h"
#include "client/router/router_controller.h"
#include "client/router/router_test_fixture.h"
#include "client/storage/credential_store.h"
#include "proto/terminal.h"

//--------------------------------------------------------------------------------------------------
TEST(TerminalWidgetTest, WaitsForApprovalBeforeAcceptingInput)
{
    TerminalWidget terminal;
    QSignalSpy input(&terminal, &TerminalWidget::sig_input);
    QSignalSpy size(&terminal, &TerminalWidget::sig_resize);
    QSignalSpy login(&terminal, &TerminalWidget::sig_credentials);

    terminal.login("alice", "example");
    ASSERT_TRUE(terminal.loginPending());
    ASSERT_EQ(size.size(), 1);
    terminal.login("other", "example");
    EXPECT_EQ(login.size(), 1);

    terminal.sendText("early input");
    terminal.sendKey(Qt::Key_Return, Qt::NoModifier);
    QTest::keyClick(&terminal, Qt::Key_A);
    EXPECT_TRUE(input.isEmpty());

    terminal.onResult(proto::terminal::Result::CODE_SUCCESS);
    EXPECT_FALSE(terminal.loginPending());
    EXPECT_FALSE(terminal.hasLoginPrompt());
    terminal.sendText("ok");
    ASSERT_EQ(input.size(), 1);
    EXPECT_EQ(input.first().first().toByteArray(), "ok");
}

//--------------------------------------------------------------------------------------------------
TEST(TerminalWidgetTest, EveryRejectionAllowsAnExplicitRetry)
{
    using Result = proto::terminal::Result;
    TerminalWidget terminal;
    QSignalSpy login(&terminal, &TerminalWidget::sig_credentials);
    for (auto code : { Result::CODE_ADMINISTRATOR_DENIED, Result::CODE_CONSENT_REQUIRED,
                       Result::CODE_LAUNCH_ERROR, Result::CODE_AUTHENTICATION_ERROR })
    {
        terminal.login("alice", "example");
        ASSERT_TRUE(terminal.loginPending());
        terminal.onResult(code);
        EXPECT_FALSE(terminal.loginPending());
        EXPECT_TRUE(terminal.hasLoginPrompt());
    }
    EXPECT_EQ(login.size(), 4);
}

//--------------------------------------------------------------------------------------------------
TEST(TerminalWindowTest, SendsOnlyApprovedRequestsAndWaitsForHostConfirmation)
{
    RouterController controller;
    QWidget parent;
    enum class Policy { LEGACY, DENIED, TRUSTED, OPT_IN };
    for (Policy policy : { Policy::LEGACY, Policy::DENIED, Policy::TRUSTED, Policy::OPT_IN })
    {
        TerminalWindow window(&parent);
        McpController::TerminalWindow& state = window;
        auto* terminal = window.findChild<TerminalWidget*>();
        auto* request = window.findChild<QCheckBox*>();
        ASSERT_NE(terminal, nullptr);
        ASSERT_NE(request, nullptr);
        ASSERT_TRUE(request->isHidden());

        if (policy != Policy::LEGACY)
        {
            const bool allowed = policy != Policy::DENIED;
            proto::terminal::HostToClient message;
            message.mutable_access_policy()->set_administrator_allowed(allowed);
            ASSERT_TRUE(QMetaObject::invokeMethod(&window, "onChannelMessage",
                                                 Q_ARG(QByteArray, serialize(message))));
            EXPECT_FALSE(request->isHidden());
            EXPECT_EQ(request->isEnabled(), allowed);
            EXPECT_FALSE(request->isChecked());
            if (policy == Policy::OPT_IN)
                request->click();
        }

        int attempts = 0;
        const bool administrator = policy == Policy::OPT_IN;
        QObject::connect(&window, &ClientWindow::sig_sendMessage, &window,
                         [&](quint8, const QByteArray& buffer)
        {
            proto::terminal::ClientToHost message;
            ASSERT_TRUE(parse(buffer, &message));
            if (message.has_credentials())
            {
                ++attempts;
                EXPECT_EQ(message.credentials().request_administrator(), administrator);
            }
        });
        terminal->login("alice", "example");
        ASSERT_EQ(attempts, 1);
        EXPECT_TRUE(state.mcpLoginPending());
        EXPECT_FALSE(state.mcpAdministrator());
        EXPECT_TRUE(request->isHidden());
        EXPECT_FALSE(request->isChecked());

        proto::terminal::HostToClient result;
        result.mutable_result()->set_code(proto::terminal::Result::CODE_SUCCESS);
        result.mutable_result()->set_administrator(administrator);
        ASSERT_TRUE(QMetaObject::invokeMethod(&window, "onChannelMessage",
                                             Q_ARG(QByteArray, serialize(result))));
        EXPECT_FALSE(state.mcpLoginPending());
        EXPECT_FALSE(state.mcpHasLoginPrompt());
        EXPECT_EQ(state.mcpAdministrator(), administrator);
    }
}

//--------------------------------------------------------------------------------------------------
TEST(TerminalWindowTest, RetainsPolicyReceivedDuringPendingSignInForRetry)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    DataCryptor::instance().setKey(SecureByteArray(Random::byteArray(32)));
    DatabaseTestPeer::setFilePath(dir.filePath("client.db3"));
    ASSERT_TRUE(Database::instance().isValid());

    RouterController controller;
    CredentialConfig credential;
    credential.setType(CredentialConfig::Type::OS);
    credential.setDisplayName("test");
    credential.setUsername("alice");
    credential.setPassword(SecureString(QString("example")));
    ASSERT_TRUE(CredentialStore().add(credential));

    // A temporary ID and an offline router give the retry path a session without a network worker.
    HostConfig host = HostConfig::forRouterHost(kMinTempHostId, "test");
    host.setUsername("alice");
    host.setPassword(SecureString(QString("example")));

    QWidget parent;
    for (bool allowed : { true, false })
    {
        TerminalWindow window(&parent);
        ASSERT_TRUE(window.connectToHost(host, ProfileConfig(), "test"));
        McpController::TerminalWindow& state = window;
        auto* panel = window.findChild<CredentialPanel*>();
        auto* request = window.findChild<QCheckBox*>();
        ASSERT_NE(panel, nullptr);
        ASSERT_NE(request, nullptr);
        panel->popup(credential.id());
        ASSERT_EQ(state.mcpSignIn(), McpController::SignInResult::STARTED);
        ASSERT_TRUE(state.mcpLoginPending());

        proto::terminal::HostToClient policy;
        policy.mutable_access_policy()->set_administrator_allowed(allowed);
        ASSERT_TRUE(QMetaObject::invokeMethod(&window, "onChannelMessage",
                                             Q_ARG(QByteArray, serialize(policy))));
        EXPECT_TRUE(request->isHidden());

        proto::terminal::HostToClient result;
        result.mutable_result()->set_code(proto::terminal::Result::CODE_AUTHENTICATION_ERROR);
        ASSERT_TRUE(QMetaObject::invokeMethod(&window, "onChannelMessage",
                                             Q_ARG(QByteArray, serialize(result))));
        EXPECT_TRUE(state.mcpHasLoginPrompt());
        EXPECT_FALSE(request->isHidden());
        EXPECT_EQ(request->isEnabled(), allowed);
        EXPECT_FALSE(request->isChecked());
    }
}

//--------------------------------------------------------------------------------------------------
TEST(TerminalWindowTest, AdministratorChoiceDoesNotSurviveDenialOrMcpSignIn)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    DataCryptor::instance().setKey(SecureByteArray(Random::byteArray(32)));
    DatabaseTestPeer::setFilePath(dir.filePath("client.db3"));
    ASSERT_TRUE(Database::instance().isValid());

    RouterController controller;
    CredentialConfig credential;
    credential.setType(CredentialConfig::Type::OS);
    credential.setDisplayName("test");
    credential.setUsername("alice");
    credential.setPassword(SecureString(QString("example")));
    ASSERT_TRUE(CredentialStore().add(credential));

    QWidget parent;
    TerminalWindow window(&parent);
    McpController::TerminalWindow& state = window;
    auto* request = window.findChild<QCheckBox*>();
    auto* panel = window.findChild<CredentialPanel*>();
    auto* terminal = window.findChild<TerminalWidget*>();
    ASSERT_NE(request, nullptr);
    ASSERT_NE(panel, nullptr);
    ASSERT_NE(terminal, nullptr);

    // No network session or saved host. Route the test credential to the real login
    // widget without persisting a credential selection on a host.
    QObject::disconnect(panel, nullptr, &window, nullptr);
    QObject::connect(panel, &CredentialPanel::sig_credentialSelected, &window,
                     [terminal](qint64, const QString& name, const SecureString& password)
    {
        terminal->login(name, password.toString());
    });

    proto::terminal::HostToClient policy;
    policy.mutable_access_policy()->set_administrator_allowed(true);
    ASSERT_TRUE(QMetaObject::invokeMethod(&window, "onChannelMessage", Q_ARG(QByteArray, serialize(policy))));
    QList<bool> attempts;
    QObject::connect(&window, &ClientWindow::sig_sendMessage, &window, [&](quint8, const QByteArray& data)
    {
        proto::terminal::ClientToHost message;
        ASSERT_TRUE(parse(data, &message));
        if (message.has_credentials())
            attempts.append(message.credentials().request_administrator());
    });

    panel->popup(credential.id());
    request->click();
    ASSERT_TRUE(request->isChecked());
    ASSERT_TRUE(panel->signIn());
    ASSERT_EQ(attempts, QList<bool>({ true }));
    terminal->onResult(proto::terminal::Result::CODE_ADMINISTRATOR_DENIED);
    EXPECT_FALSE(request->isChecked());
    EXPECT_TRUE(state.mcpHasLoginPrompt());
    EXPECT_FALSE(state.mcpAdministrator());

    panel->popup(credential.id());
    request->show();
    request->click();
    ASSERT_TRUE(request->isChecked());
    ASSERT_EQ(state.mcpSignIn(), McpController::SignInResult::STARTED);
    EXPECT_FALSE(request->isChecked());
    EXPECT_EQ(attempts, QList<bool>({ true, false }));
    EXPECT_TRUE(state.mcpLoginPending());
    EXPECT_EQ(state.mcpSignIn(), McpController::SignInResult::NOT_REQUESTED);
    EXPECT_EQ(attempts.size(), 2);
}
