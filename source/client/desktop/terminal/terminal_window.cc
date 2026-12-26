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

#include "client/desktop/terminal/terminal_window.h"

#include <QCheckBox>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QPixmap>
#include <QScopedValueRollback>
#include <QVBoxLayout>

#include "base/logging.h"
#include "base/serialization.h"
#include "base/codec/zstd_stream_decompressor.h"
#include "base/crypto/secure_memory.h"
#include "client/desktop/credentials/credential_panel.h"
#include "client/desktop/terminal/terminal_widget.h"
#include "client/workers/network_worker.h"
#include "proto/peer.h"
#include "proto/terminal.h"

namespace {

// Upper bound on the decompressed size of a single terminal-output message.
const qint64 kMaxTerminalOutputSize = 32 * 1024 * 1024; // 32 MB.

} // namespace

//--------------------------------------------------------------------------------------------------
TerminalWindow::TerminalWindow(QWidget* parent)
    : ClientWindow(proto::peer::SESSION_TYPE_TERMINAL, parent),
      terminal_widget_(new TerminalWidget(this)),
      credential_panel_(new CredentialPanel(this))
{
    LOG(INFO) << "Ctor";

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    request_admin_ = new QCheckBox(tr("Request administrator access"), this);
    request_admin_->hide();
    layout->addWidget(request_admin_);
    access_status_ = new QLabel(this);
    access_status_->setWordWrap(true);
    access_status_->hide();
    layout->addWidget(access_status_);
    layout->addWidget(terminal_widget_);

    setFocusProxy(terminal_widget_);
    terminal_widget_->installEventFilter(this);

    connect(terminal_widget_, &TerminalWidget::sig_credentials, this, &TerminalWindow::onCredentials);
    connect(terminal_widget_, &TerminalWidget::sig_input, this, &TerminalWindow::onInput);
    connect(terminal_widget_, &TerminalWidget::sig_resize, this, &TerminalWindow::onResize);

    connect(credential_panel_, &CredentialPanel::sig_credentialSelected,
            this, [this](qint64 credential_id, const QString& user_name, const SecureString& password)
    {
        setOsCredentialId(credential_id);
        terminal_widget_->login(user_name, password.toString());
    });
}

//--------------------------------------------------------------------------------------------------
TerminalWindow::~TerminalWindow()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
bool TerminalWindow::eventFilter(QObject* object, QEvent* event)
{
    if (object == terminal_widget_ && event->type() == QEvent::KeyPress && credential_panel_->isVisible() &&
        !static_cast<QKeyEvent*>(event)->text().isEmpty())
    {
        credential_panel_->onDismiss();
    }

    return ClientWindow::eventFilter(object, event);
}

//--------------------------------------------------------------------------------------------------
void TerminalWindow::onInternalReset()
{
    administrator_ = false;
    policy_received_ = false;
    request_admin_->setChecked(false);
    request_admin_->hide();
    access_status_->hide();
    credential_panel_->onDismiss();
    terminal_widget_->resetLogin();
}

//--------------------------------------------------------------------------------------------------
void TerminalWindow::onRegisterWorkers()
{
    output_decompressor_ = std::make_unique<ZstdStreamDecompressor>();

    connect(networkWorker(), &NetworkWorker::sig_channel_0,
            this, &TerminalWindow::onChannelMessage, Qt::QueuedConnection);
}

//--------------------------------------------------------------------------------------------------
void TerminalWindow::onSessionStarted()
{
    credential_panel_->popup(osCredentialId());
}

//--------------------------------------------------------------------------------------------------
McpController::SignInResult TerminalWindow::mcpSignIn()
{
    if (mcp_sign_in_ || !terminal_widget_->hasLoginPrompt())
        return McpController::SignInResult::NOT_REQUESTED;

    // A saved-credential request never inherits a manual administrator selection.
    QScopedValueRollback<bool> guard(mcp_sign_in_, true);
    request_admin_->setChecked(false);
    return credential_panel_->signIn() ? McpController::SignInResult::STARTED :
                                         McpController::SignInResult::NOT_SELECTED;
}

//--------------------------------------------------------------------------------------------------
bool TerminalWindow::mcpHasLoginPrompt() const
{
    return terminal_widget_->hasLoginPrompt();
}

//--------------------------------------------------------------------------------------------------
bool TerminalWindow::mcpLoginPending() const
{
    return terminal_widget_->loginPending();
}

//--------------------------------------------------------------------------------------------------
void TerminalWindow::mcpSendText(const QString& text)
{
    last_input_time_ = Clock::now();
    terminal_widget_->sendText(text);
}

//--------------------------------------------------------------------------------------------------
void TerminalWindow::mcpSendKey(int key, Qt::KeyboardModifiers modifiers)
{
    last_input_time_ = Clock::now();
    terminal_widget_->sendKey(key, modifiers);
}

//--------------------------------------------------------------------------------------------------
QSize TerminalWindow::mcpGridSize() const
{
    return terminal_widget_->gridSize();
}

//--------------------------------------------------------------------------------------------------
QPoint TerminalWindow::mcpCursorPosition() const
{
    return terminal_widget_->cursorPosition();
}

//--------------------------------------------------------------------------------------------------
QStringList TerminalWindow::mcpLines(int history) const
{
    return terminal_widget_->lines(history);
}

//--------------------------------------------------------------------------------------------------
QImage TerminalWindow::mcpScreenshot() const
{
    return terminal_widget_->grab().toImage();
}

//--------------------------------------------------------------------------------------------------
TimePoint TerminalWindow::mcpLastInputTime() const
{
    return last_input_time_;
}

//--------------------------------------------------------------------------------------------------
TimePoint TerminalWindow::mcpLastOutputTime() const
{
    return last_output_time_;
}

//--------------------------------------------------------------------------------------------------
void TerminalWindow::onChannelMessage(const QByteArray& buffer)
{
    proto::terminal::HostToClient message;
    if (!parse(buffer, &message))
    {
        LOG(ERROR) << "Unable to parse message";
        return;
    }

    if (message.has_access_policy() && !policy_received_)
    {
        policy_received_ = true;
        const bool allowed = message.access_policy().administrator_allowed();
        request_admin_->setEnabled(allowed);
        request_admin_->setChecked(false);
        request_admin_->setToolTip(allowed ? tr("Windows may ask for approval on the remote computer.") :
            tr("The host administrator must first allow administrator terminals for this Aspia user."));
        request_admin_->setVisible(terminal_widget_->hasLoginPrompt());
    }

    if (message.has_data())
    {
        last_output_time_ = Clock::now();
        terminal_widget_->writeOutput(
            output_decompressor_->decompress(message.data().data(), kMaxTerminalOutputSize));
    }

    if (message.has_result() && terminal_widget_->loginPending())
    {
        const auto code = message.result().code();
        terminal_widget_->onResult(code);
        if (code == proto::terminal::Result::CODE_SUCCESS)
        {
            administrator_ = message.result().administrator();
            request_admin_->hide();
            access_status_->setText(administrator_ ? tr("Administrator terminal") : tr("Standard terminal"));
            access_status_->setVisible(policy_received_ || administrator_);
        }
        else
        {
            access_status_->hide();
            request_admin_->setVisible(policy_received_);
            if (code == proto::terminal::Result::CODE_AUTHENTICATION_ERROR)
                credential_panel_->popup(osCredentialId(), tr("Invalid user name or password."));
            else
                credential_panel_->popup(osCredentialId());
        }
    }
}

//--------------------------------------------------------------------------------------------------
void TerminalWindow::onCredentials(const QString& user_name, const QString& password)
{
    credential_panel_->onDismiss();

    proto::terminal::ClientToHost message;
    proto::terminal::Credentials* credentials = message.mutable_credentials();
    credentials->set_user_name(user_name.toStdString());
    credentials->set_password(password.toStdString());
    const bool request_admin = !mcp_sign_in_ && policy_received_ &&
        request_admin_->isEnabled() && request_admin_->isChecked();
    // Consume the choice once, including when the host denies the request.
    request_admin_->setChecked(false);
    if (request_admin)
    {
        credentials->set_request_administrator(true);
        access_status_->setText(tr("Requesting administrator access. Check the remote computer for a Windows prompt."));
        access_status_->show();
    }
    request_admin_->hide();
    sendMessage(proto::peer::CHANNEL_ID_0, serialize(message));
    memZero(credentials->mutable_password());
}

//--------------------------------------------------------------------------------------------------
void TerminalWindow::onInput(const QByteArray& data)
{
    proto::terminal::ClientToHost message;
    message.mutable_data()->set_data(std::string(data.constData(), data.size()));
    sendMessage(proto::peer::CHANNEL_ID_0, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void TerminalWindow::onResize(int columns, int rows)
{
    proto::terminal::ClientToHost message;
    proto::terminal::Resize* resize = message.mutable_resize();
    resize->set_columns(columns);
    resize->set_rows(rows);
    sendMessage(proto::peer::CHANNEL_ID_0, serialize(message));
}
