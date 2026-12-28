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

#include "client/desktop/standalone_client.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QVBoxLayout>

#include "base/logging.h"
#include "client/application.h"
#include "client/desktop/client_tab.h"
#include "client/desktop/chat/chat_window.h"
#include "client/desktop/desktop/desktop_window.h"
#include "client/desktop/file_transfer/file_transfer_window.h"
#include "client/desktop/management/router_status_widget.h"
#include "client/desktop/sys_info/system_info_window.h"
#include "client/desktop/terminal/terminal_window.h"
#include "client/router/router_controller.h"
#include "client/storage/profile_store.h"
#include "client/storage/user_settings.h"
#include "common/desktop/dialog_button_box.h"
#include "common/desktop/msg_box.h"
#include "common/desktop/session_type.h"
#include "common/desktop/two_factor_code_dialog.h"
#include "common/desktop/two_factor_enroll_dialog.h"

namespace {

constexpr QSize kClientWindowSize(1024, 768);

} // namespace

//--------------------------------------------------------------------------------------------------
StandaloneClient::StandaloneClient(QWidget* parent)
    : QWidget(parent),
      status_widget_(new RouterStatusWidget(this))
{
    LOG(TRACE) << "Ctor";

    setWindowTitle(tr("Router"));
    resize(640, 360);

    DialogButtonBox* button_box = new DialogButtonBox(QDialogButtonBox::Close, this);

    QHBoxLayout* button_layout = new QHBoxLayout();
    button_layout->setContentsMargins(9, 9, 9, 9);
    button_layout->addWidget(button_box);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(status_widget_);
    layout->addLayout(button_layout);

    connect(status_widget_, &RouterStatusWidget::sig_twoFactorClicked, this, &StandaloneClient::onTwoFactorRequired);
    connect(button_box, &QDialogButtonBox::rejected, this, &QWidget::close);
}

//--------------------------------------------------------------------------------------------------
StandaloneClient::~StandaloneClient()
{
    LOG(TRACE) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
bool StandaloneClient::start(const HostConfig& host, const QString& display_name,
                             proto::peer::SessionType session_type)
{
    LOG(INFO) << "Connecting to host" << host.address();
    display_name_ = display_name;
    return openSession(host, session_type);
}

//--------------------------------------------------------------------------------------------------
void StandaloneClient::closeEvent(QCloseEvent* event)
{
    if (!waiting_windows_.isEmpty())
    {
        LOG(INFO) << "[ACTION] Router login cancelled, closing the sessions";
        closeWaitingWindows();
    }

    QWidget::closeEvent(event);
}

//--------------------------------------------------------------------------------------------------
bool StandaloneClient::eventFilter(QObject* object, QEvent* event)
{
    if (event->type() == QEvent::Close)
    {
        ClientWindow* client_window = qobject_cast<ClientWindow*>(object);
        if (client_window && client_window->isVisible())
            ClientTab::saveWindowState(client_window);
    }

    return QWidget::eventFilter(object, event);
}

//--------------------------------------------------------------------------------------------------
void StandaloneClient::onConnectRequested(const HostConfig& host, proto::peer::SessionType session_type)
{
    openSession(host, session_type);
}

//--------------------------------------------------------------------------------------------------
void StandaloneClient::onRouterRequired(bool required)
{
    ClientWindow* client_window = qobject_cast<ClientWindow*>(sender());
    if (!client_window)
        return;

    if (!required)
    {
        waiting_windows_.remove(client_window);
        QMetaObject::invokeMethod(this, &StandaloneClient::onReleaseRouter, Qt::QueuedConnection);
        return;
    }

    waiting_windows_.insert(client_window);

    if (router_controller_)
        return;

    LOG(INFO) << "Starting the router";

    router_controller_ = new RouterController(this);
    connect(router_controller_, &RouterController::sig_statusChanged, this, &StandaloneClient::onRouterStatusChanged);
    connect(router_controller_, &RouterController::sig_twoFactorRequired, this, &StandaloneClient::onTwoFactorRequired);
    connect(router_controller_, &RouterController::sig_keyChanged, this, &StandaloneClient::onRouterKeyChanged);
    connect(router_controller_, &RouterController::sig_event, status_widget_, &RouterStatusWidget::onEvent);
    connect(router_controller_, &RouterController::sig_statusChanged, status_widget_, &RouterStatusWidget::onStatusChanged);

    status_widget_->showRouter(router_controller_->events());
    show();

    router_controller_->reload();

    if (RouterController::status() == RouterStatus::OFFLINE)
        fetchConnectionOffers();
}

//--------------------------------------------------------------------------------------------------
void StandaloneClient::onRouterStatusChanged(RouterStatus status)
{
    if (status == RouterStatus::ONLINE || status == RouterStatus::UNREADABLE)
        fetchConnectionOffers();
    else
        show();
}

//--------------------------------------------------------------------------------------------------
void StandaloneClient::onTwoFactorRequired()
{
    if (two_factor_dialog_)
        return;

    QPointer<TwoFactorPrompt> prompt(RouterController::twoFactorPrompt());
    if (!prompt || prompt->blockedSeconds() > 0)
        return;

    const QString otpauth_uri = prompt->otpauthUri();
    const bool code_refused = prompt->codeRefused();

    QDialog* dialog = nullptr;
    std::function<QString()> code;

    if (otpauth_uri.isEmpty())
    {
        TwoFactorCodeDialog* code_dialog = new TwoFactorCodeDialog(code_refused, this);
        code = [code_dialog]() { return code_dialog->code(); };
        dialog = code_dialog;
    }
    else
    {
        TwoFactorEnrollDialog* enroll_dialog = new TwoFactorEnrollDialog(otpauth_uri, code_refused, this);
        code = [enroll_dialog]() { return enroll_dialog->code(); };
        dialog = enroll_dialog;
    }

    connect(dialog, &QDialog::finished, this, [this, prompt, code](int result)
    {
        two_factor_dialog_.clear();

        if (result == QDialog::Accepted && prompt)
            prompt->submitCode(code());
    });

    connect(prompt, &QObject::destroyed, dialog, &QWidget::close);

    dialog->setAttribute(Qt::WA_DeleteOnClose);
    two_factor_dialog_ = dialog;
    dialog->open();
}

//--------------------------------------------------------------------------------------------------
void StandaloneClient::onRouterKeyChanged(const QString& address)
{
    const QString text =
        tr("The key of router %1 does not match the key saved at the first connection.\n\n"
           "This happens when the router is reinstalled or its keys are recreated. Otherwise someone "
           "may be impersonating the router to intercept the connection and your password.\n\n"
           "Replace the saved key and connect?").arg(address);

    if (MsgBox::question(this, text) != MsgBox::Yes)
    {
        LOG(INFO) << "[ACTION] Replacing the router key rejected";
        close();
        return;
    }

    if (!router_controller_)
        return;

    LOG(INFO) << "[ACTION] Replacing the router key";

    if (!router_controller_->replaceKey())
        MsgBox::warning(this, tr("Failed to save the router."));
}

//--------------------------------------------------------------------------------------------------
void StandaloneClient::onReleaseRouter()
{
    if (!router_controller_ || !waiting_windows_.isEmpty())
        return;

    LOG(INFO) << "Stopping the router";
    delete router_controller_;
    close();
}

//--------------------------------------------------------------------------------------------------
bool StandaloneClient::openSession(const HostConfig& host, proto::peer::SessionType session_type)
{
    const ProfileConfig profile = Application::mode() == Application::Mode::STANDALONE_DIRECT ?
        ProfileStore::builtInProfile() : ProfileStore().hostProfile(host);
    ClientWindow* client_window = nullptr;

    switch (session_type)
    {
        case proto::peer::SESSION_TYPE_DESKTOP:
            client_window = new DesktopWindow(profile.desktopConfig());
            break;

        case proto::peer::SESSION_TYPE_FILE_TRANSFER:
            client_window = new FileTransferWindow();
            break;

        case proto::peer::SESSION_TYPE_SYSTEM_INFO:
            client_window = new SystemInfoWindow();
            break;

        case proto::peer::SESSION_TYPE_CHAT:
            client_window = new ChatWindow();
            break;

        case proto::peer::SESSION_TYPE_TERMINAL:
            client_window = new TerminalWindow();
            break;

        default:
            LOG(ERROR) << "Unsupported session type:" << session_type;
            return false;
    }

    client_window->setAttribute(Qt::WA_DeleteOnClose);
    client_window->setWindowIcon(sessionIcon(session_type));
    client_window->setWindowFlag(Qt::WindowStaysOnTopHint, UserSettings().alwaysOnTop());
    client_window->resize(kClientWindowSize);
    client_window->installEventFilter(this);

    ClientTab::restoreWindowState(client_window);

    connect(client_window, &ClientWindow::sig_routerRequired, this, &StandaloneClient::onRouterRequired);
    connect(client_window, &ClientWindow::sig_connectRequested, this, &StandaloneClient::onConnectRequested);
    connect(client_window, &ClientWindow::sig_minimizeRequested, client_window, &QWidget::showMinimized);
    connect(client_window, &ClientWindow::sig_fullscreenRequested, client_window, [client_window](bool enabled)
    {
        if (enabled)
            client_window->setWindowState(client_window->windowState() | Qt::WindowFullScreen);
        else
            client_window->setWindowState(client_window->windowState() & ~Qt::WindowFullScreen);
    });
    connect(client_window, &ClientWindow::sig_showRequested, client_window, [client_window]()
    {
        client_window->showNormal();
        client_window->activateWindow();
    });
    connect(client_window, &QObject::destroyed, this, [this, client_window]()
    {
        waiting_windows_.remove(client_window);
        QMetaObject::invokeMethod(this, &StandaloneClient::onReleaseRouter, Qt::QueuedConnection);
    });

    if (!client_window->connectToHost(host, profile, display_name_))
    {
        client_window->deleteLater();
        return false;
    }

    if (!waiting_windows_.contains(client_window) || RouterController::session())
        client_window->show();

    return true;
}

//--------------------------------------------------------------------------------------------------
void StandaloneClient::closeWaitingWindows()
{
    const QSet<ClientWindow*> client_windows = waiting_windows_;
    for (ClientWindow* client_window : client_windows)
        client_window->close();
}

//--------------------------------------------------------------------------------------------------
void StandaloneClient::fetchConnectionOffers()
{
    if (waiting_windows_.isEmpty())
        return;

    const QSet<ClientWindow*> client_windows = waiting_windows_;
    for (ClientWindow* client_window : client_windows)
    {
        client_window->show();
        client_window->fetchConnectionOffer();
    }

    hide();
}
