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

#include "client/android/chat_window.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QGuiApplication>
#include <QInputMethod>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QResizeEvent>
#include <QSaveFile>
#include <QStackedWidget>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>

#include "base/crypto/generic_hash.h"
#include "base/files/base_paths.h"
#include "base/logging.h"
#include "base/net/tcp_channel.h"
#include "base/peer/host_id.h"
#include "base/serialization.h"
#include "base/sys_info.h"
#include "base/threading/worker.h"
#include "client/session_keeper.h"
#include "client/session_state.h"
#include "client/android/chat_view.h"
#include "client/android/host_key_dialog.h"
#include "client/android/session_status_widget.h"
#include "client/router/router_controller.h"
#include "client/storage/local_host_store.h"
#include "client/storage/profile_store.h"
#include "client/storage/router_host_store.h"
#include "client/storage/router_store.h"
#include "client/storage/settings_store.h"
#include "client/workers/network_worker.h"
#include "common/android/app_bar.h"
#include "common/android/icon_button.h"
#include "common/android/message_dialog.h"
#include "proto/chat.h"
#include "proto/peer.h"
#include "proto/router_client.h"
#include "proto/router_constants.h"

namespace {

const int kMaxStoredMessages = 30;
const char kHistoryDirName[] = "chat";

// How often our own typing status is re-sent while the user keeps typing.
const Seconds kTypingThrottle{ 3 };

// How long an incoming "is typing" line stays before it is cleared.
const Seconds kTypingClear{ 5 };

//--------------------------------------------------------------------------------------------------
QString chatHistoryId(const SessionState& session_state)
{
    const HostConfig& host = session_state.host();

    GenericHash hash(GenericHash::SHA256);

    if (host.entryId() > 0)
    {
        LocalHostConfig entry;
        LocalHostStore().find(host.entryId(), &entry);
        if (entry.guid().isEmpty())
        {
            LOG(WARNING) << "Host entry not found:" << host.entryId();
            return QString();
        }

        hash.addData(entry.guid().toUtf8());
    }
    else if (isHostId(host.address()))
    {
        if (isTempHostId(stringToHostId(host.address())))
            return QString();

        RouterConfig router;
        RouterStore().find(&router);
        if (router.guid().isEmpty())
        {
            LOG(WARNING) << "Router entry not found";
            return QString();
        }

        hash.addData(router.guid().toUtf8());
        hash.addData(host.address().toUtf8());
    }
    else
    {
        return QString();
    }

    return QString::fromLatin1(hash.result().toHex()).first(32);
}

//--------------------------------------------------------------------------------------------------
QString historyFilePath(const QString& history_id)
{
    const QString base_path = BasePaths::appUserDataDir();
    if (base_path.isEmpty() || history_id.isEmpty())
        return QString();

    QDir dir(base_path);
    if (!dir.mkpath(kHistoryDirName))
        return QString();

    return QDir(dir.filePath(kHistoryDirName)).filePath(history_id + ".json");
}

//--------------------------------------------------------------------------------------------------
// The status line shown for a chat status update, or empty for codes that have no message (typing).
QString statusToString(const proto::chat::Status& status)
{
    const QString user = QString::fromStdString(status.source());

    switch (status.code())
    {
        case proto::chat::Status::CODE_STARTED:
            return QCoreApplication::translate("ChatWindow", "User %1 has joined the chat").arg(user);

        case proto::chat::Status::CODE_STOPPED:
            return QCoreApplication::translate("ChatWindow", "User %1 has left the chat").arg(user);

        case proto::chat::Status::CODE_USER_CONNECTED:
            return QCoreApplication::translate("ChatWindow", "User %1 is logged in").arg(user);

        case proto::chat::Status::CODE_USER_DISCONNECTED:
            return QCoreApplication::translate("ChatWindow", "User %1 is not logged in").arg(user);

        case proto::chat::Status::CODE_NO_USERS:
            return QCoreApplication::translate("ChatWindow", "There are no connected users");

        default:
            return QString();
    }
}

} // namespace

//--------------------------------------------------------------------------------------------------
ChatWindow::ChatWindow(const HostConfig& host, bool credentials_saved, QWidget* parent)
    : QWidget(parent),
      host_(host),
      credentials_saved_(credentials_saved),
      display_name_(SettingsStore().displayName()),
      app_bar_(new AppBar(this)),
      stack_(new QStackedWidget(this)),
      status_widget_(new SessionStatusWidget(this)),
      view_(new ChatView(this)),
      typing_throttle_(new QTimer(this)),
      typing_clear_timer_(new QTimer(this))
{
    // Fall back to the device name when no display name is configured, so our messages and typing
    // status carry an identifiable source on the other end.
    if (display_name_.isEmpty())
        display_name_ = SysInfo::computerName();

    typing_throttle_->setSingleShot(true);
    typing_clear_timer_->setSingleShot(true);
    connect(typing_clear_timer_, &QTimer::timeout, this, &ChatWindow::clearTypingStatus);
    app_bar_->setTitle(tr("Chat"));
    app_bar_->setBackVisible(true);
    connect(app_bar_, &AppBar::sig_backClicked, this, &ChatWindow::sig_closed);

    // The actions belong to the chat page and are put on the app bar only while it is shown.
    button_save_ = new IconButton(":/img/material/save.svg", this);
    button_clear_ = new IconButton(":/img/material/delete.svg", this);
    button_save_->hide();
    button_clear_->hide();
    connect(button_save_, &IconButton::clicked, this, &ChatWindow::onSaveChat);
    connect(button_clear_, &IconButton::clicked, this, &ChatWindow::onClearChat);

    connect(status_widget_, &SessionStatusWidget::sig_reconnectRequested,
            this, &ChatWindow::onReconnect);
    connect(status_widget_, &SessionStatusWidget::sig_cancelRequested,
            this, &ChatWindow::sig_closed);

    connect(view_, &ChatView::sig_sendText, this, &ChatWindow::onSendText);
    connect(view_, &ChatView::sig_typing, this, &ChatWindow::onTyping);

    // The chat is shown only while the session is connected.
    stack_->addWidget(status_widget_);
    stack_->addWidget(view_);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(app_bar_);
    layout->addWidget(stack_, 1);

    connect(QGuiApplication::inputMethod(), &QInputMethod::keyboardRectangleChanged,
            this, &ChatWindow::updateKeyboardInset);

    start();

    history_id_ = chatHistoryId(*session_state_);
    loadHistory();
}

//--------------------------------------------------------------------------------------------------
ChatWindow::~ChatWindow() = default;

//--------------------------------------------------------------------------------------------------
void ChatWindow::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    updateKeyboardInset();
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::onNetworkStatusChanged(NetworkWorker::Status status, const QVariant& data)
{
    if (status == NetworkWorker::Status::HOST_DISCONNECTED && session_keeper_)
        session_keeper_->release();

    onStatusChanged(status, data);

    // HOST_CONNECTED means the handshake passed and the (still paused) channel is ready.
    if (status == NetworkWorker::Status::HOST_CONNECTED)
        onNetworkConnected();
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::onNetworkConnected()
{
    if (session_keeper_)
        session_keeper_->acquire();

    // Now the session can receive incoming messages.
    emit sig_sessionReady();
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::onChannelMessage(const QByteArray& buffer)
{
    proto::chat::Chat chat;
    if (!parse(buffer, &chat))
    {
        LOG(ERROR) << "Unable to parse text chat message";
        return;
    }

    onChatMessage(chat);
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::onStatusChanged(NetworkWorker::Status status, const QVariant& data)
{
    switch (status)
    {
        case NetworkWorker::Status::HOST_CONNECTING:
            setStatusText(tr("Connecting to host %1...").arg(session_state_->hostAddress()));
            break;

        case NetworkWorker::Status::HOST_CONNECTED:
            view_->setStatusText(QString());
            view_->setInputEnabled(true);
            stack_->setCurrentWidget(view_);
            app_bar_->setActions({ button_save_, button_clear_ });
            break;

        case NetworkWorker::Status::HOST_DISCONNECTED:
        {
            const TcpChannel::ErrorCode error_code = data.value<TcpChannel::ErrorCode>();
            if (error_code == TcpChannel::ErrorCode::ACCESS_DENIED)
            {
                forgetHostCredentials();
                setStatusText(TcpChannel::errorToString(error_code));
            }
            else if (error_code == TcpChannel::ErrorCode::KEY_CHANGED)
            {
                setStatusText(TcpChannel::errorToString(error_code));

                if (HostKeyDialog::replace(this, host_))
                {
                    worker_manager_.reset();
                    start();
                }
            }
            else
            {
                setErrorText(tr("The connection to the host has been lost."),
                             NetworkWorker::canReconnectAfter(error_code));
            }

            view_->setInputEnabled(false);
        }
        break;

        case NetworkWorker::Status::RELAY_ERROR:
            setErrorText(data.toString(), true);
            break;

        case NetworkWorker::Status::VERSION_MISMATCH:
            setStatusText(tr("The host version is newer than the client. Please update the application."));
            break;

        default:
            break;
    }
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::onChatMessage(const proto::chat::Chat& chat)
{
    if (chat.has_chat_message())
    {
        const proto::chat::Message& message = chat.chat_message();
        const QString source = QString::fromStdString(message.source());
        const QString text = QString::fromStdString(message.text());

        view_->addMessage(source, text, false, message.timestamp());
        appendHistory({ message.timestamp(), source, text, false, false });
    }
    else if (chat.has_chat_status())
    {
        const proto::chat::Status& chat_status = chat.chat_status();

        // Typing is transient: shown on the status line and auto-cleared, never stored.
        if (chat_status.code() == proto::chat::Status::CODE_TYPING)
        {
            const QString user = QString::fromStdString(chat_status.source());
            view_->setStatusText(tr("%1 is typing...").arg(user));
            typing_clear_timer_->start(kTypingClear);
            return;
        }

        const QString text = statusToString(chat_status);
        if (!text.isEmpty())
        {
            view_->addStatus(text);
            appendHistory({ 0, QString(), text, false, true });
        }
    }
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::onReconnect()
{
    LOG(INFO) << "Reconnecting to host";
    worker_manager_.reset();
    start();
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::updateKeyboardInset()
{
    const QInputMethod* input_method = QGuiApplication::inputMethod();

    int inset = 0;
    if (input_method->isVisible())
    {
        // How far the window extends past the top of the keyboard (0 when Android already resized
        // the window to sit above it). The window rect is in logical pixels while the keyboard
        // rectangle is in physical pixels, so scale the latter down.
        const QRect window_rect(mapToGlobal(QPoint(0, 0)), size());
        const int keyboard_top = qRound(input_method->keyboardRectangle().top() / devicePixelRatioF());
        inset = qMax(0, window_rect.bottom() - keyboard_top);
    }

    layout()->setContentsMargins(0, 0, 0, inset);
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::onSaveChat()
{
    if (history_messages_.isEmpty())
        return;

    const QString default_name =
        (host_.name().isEmpty() ? host_.address() : host_.name()) + u".txt";
    const QString file_path = QFileDialog::getSaveFileName(
        this, tr("Save Chat"), default_name, tr("Text files (*.txt)"));
    if (file_path.isEmpty())
        return;

    QFile file(file_path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        MessageDialog::info(this, tr("Chat"), tr("Could not open the file for writing."));
        return;
    }

    QTextStream stream(&file);
    for (const HistoryMessage& message : std::as_const(history_messages_))
    {
        if (message.status)
        {
            stream << message.text << Qt::endl;
        }
        else
        {
            const QString time =
                QDateTime::fromSecsSinceEpoch(message.timestamp).toString("yyyy-MM-dd HH:mm");
            stream << "[" << time << "] " << message.source << ": " << message.text << Qt::endl;
        }
    }
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::onClearChat()
{
    if (!MessageDialog::confirm(this, tr("Clear Chat"), tr("Clear the chat history?"), tr("Clear")))
        return;

    view_->clear();
    history_messages_.clear();
    saveHistory();
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::onTyping()
{
    // Throttle: at most one typing status per interval while the user keeps editing.
    if (typing_throttle_->isActive())
        return;

    proto::chat::Chat chat;
    proto::chat::Status* status = chat.mutable_chat_status();
    status->set_timestamp(QDateTime::currentSecsSinceEpoch());
    status->set_source(display_name_.toStdString());
    status->set_code(proto::chat::Status::CODE_TYPING);

    sendChatMessage(chat);

    typing_throttle_->start(kTypingThrottle);
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::clearTypingStatus()
{
    view_->setStatusText(QString());
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::forgetHostCredentials()
{
    if (!credentials_saved_)
        return;

    credentials_saved_ = false;

    LOG(INFO) << "Access denied. Removing the credentials saved for this host";

    if (host_.entryId() > 0)
    {
        LocalHostStore store;

        LocalHostConfig local_host;
        const Database::FindResult found = store.find(host_.entryId(), &local_host);
        if (found != Database::FindResult::FOUND)
        {
            LOG(ERROR) << "Unable to read local host" << host_.entryId() << ":" << found;
            return;
        }

        local_host.setCredentialId(0);
        local_host.setUsername(QString());
        local_host.setPassword(SecureString());

        if (!store.modify(local_host))
        {
            LOG(ERROR) << "Unable to remove credentials of local host" << host_.entryId();
            return;
        }

        RouterController::startSyncRecordExchange();
        return;
    }

    RouterHostConfig router_host;
    router_host.setHostId(stringToHostId(host_.address()));

    if (!RouterHostStore().modify(router_host))
    {
        LOG(ERROR) << "Unable to remove credentials of host" << router_host.hostId();
        return;
    }

    RouterController::startSyncRecordExchange();
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::start()
{
    // When connecting with a one-time password the authorization dialog leaves the user name
    // empty, and the host registers that password under the special user "#<host_id>".
    if (host_.username().isEmpty())
        host_.setUsername(u"#" + host_.address());

    session_state_ = std::make_shared<SessionState>(
        host_, ProfileStore().hostProfile(host_), proto::peer::SESSION_TYPE_CHAT, SettingsStore().displayName());

    setStatusText(tr("Connecting..."));

    if (session_state_->isConnectionByHostId())
        fetchConnectionOffer();
    else
        startNewSession();
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::fetchConnectionOffer()
{
    // The working session exists only while the record is online.
    if (RouterSession* session = RouterController::session())
    {
        requestConnectionOffer(session);
        return;
    }

    RouterController& controller = RouterController::instance();
    const RouterStatus router_status = RouterController::status();
    if (router_status == RouterStatus::OFFLINE || router_status == RouterStatus::UNREADABLE)
    {
        setErrorText(router_status == RouterStatus::UNREADABLE ?
            tr("The data of the router is damaged. Edit the router and enter it again.") :
            tr("The specified router is unavailable."), router_status == RouterStatus::OFFLINE);
        return;
    }

    // The record is logging in again (the router connection is also dropped while the app is in
    // the background); the offer is requested once it is let in.
    setStatusText(tr("Connecting to router..."));

    // Drop any previous pending wait, then subscribe again.
    disconnect(&controller, nullptr, this, nullptr);
    connect(&controller, &RouterController::sig_statusChanged, this,
        [this](RouterStatus status)
    {
        if (status != RouterStatus::ONLINE)
            return;

        disconnect(&RouterController::instance(), nullptr, this, nullptr);

        if (RouterSession* session = RouterController::session())
            requestConnectionOffer(session);
    });
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::requestConnectionOffer(RouterSession* session)
{
    session_state_->setRouterVersion(session->version());
    setStatusText(tr("Requesting connection to the host..."));

    session->requestConnection(session_state_->hostId(), session_state_->sessionType(), { this,
        [this](const proto::router::ConnectionOffer& offer)
    {
        if (offer.error_code() == proto::router::kErrorOk)
        {
            session_state_->setConnectionOffer(offer);
            startNewSession();
            return;
        }

        setErrorText(tr("Error requesting connection via router."), true);
    } });
}


//--------------------------------------------------------------------------------------------------
void ChatWindow::startNewSession()
{
    if (!session_keeper_)
        session_keeper_ = SessionKeeper::create(this);

    worker_manager_.reset();
    worker_manager_ = std::make_unique<WorkerManager>();

    std::unique_ptr<NetworkWorker> network_worker =
        std::make_unique<NetworkWorker>(session_state_->profile().udpMethods());
    network_worker_ = network_worker.get();
    worker_manager_->add(std::move(network_worker));

    connect(this, &ChatWindow::sig_startConnection, network_worker_, &NetworkWorker::onStartConnection,
            Qt::QueuedConnection);
    connect(this, &ChatWindow::sig_sessionReady, network_worker_, &NetworkWorker::onSessionReady,
            Qt::QueuedConnection);
    connect(this, &ChatWindow::sig_sendMessage, network_worker_, &NetworkWorker::onSendMessage,
            Qt::QueuedConnection);
    connect(network_worker_, &NetworkWorker::sig_statusChanged, this, &ChatWindow::onNetworkStatusChanged,
            Qt::QueuedConnection);

    // The text chat runs over a single session channel.
    connect(network_worker_, &NetworkWorker::sig_channel_0, this, &ChatWindow::onChannelMessage,
            Qt::QueuedConnection);

    worker_manager_->start();

    emit sig_startConnection(session_state_);
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::sendChatMessage(const proto::chat::Chat& chat)
{
    emit sig_sendMessage(proto::peer::CHANNEL_ID_0, serialize(chat));
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::onSendText(const QString& text)
{
    const qint64 timestamp = QDateTime::currentSecsSinceEpoch();

    proto::chat::Chat chat;
    proto::chat::Message* message = chat.mutable_chat_message();
    message->set_timestamp(timestamp);
    message->set_source(display_name_.toStdString());
    message->set_text(text.toStdString());

    // Show our own message at once; the host relays it to the other participants, not back to us.
    view_->addMessage(display_name_, text, true, timestamp);
    appendHistory({ timestamp, display_name_, text, true, false });

    sendChatMessage(chat);
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::setStatusText(const QString& text)
{
    status_widget_->setText(text);
    stack_->setCurrentWidget(status_widget_);
    app_bar_->setActions({});
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::setErrorText(const QString& text, bool can_reconnect)
{
    setStatusText(text);
    status_widget_->setReconnectVisible(can_reconnect);
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::loadHistory()
{
    const QString file_path = historyFilePath(history_id_);
    if (file_path.isEmpty())
        return;

    QFile file(file_path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return;

    const QByteArray buffer = file.readAll();
    if (buffer.isEmpty())
        return;

    const QJsonDocument document = QJsonDocument::fromJson(buffer);
    if (!document.isArray())
    {
        LOG(ERROR) << "Invalid chat history format";
        return;
    }

    const QJsonArray items = document.array();
    for (const QJsonValue& value : items)
    {
        if (!value.isObject())
            continue;

        const QJsonObject item = value.toObject();

        HistoryMessage message;
        message.timestamp = static_cast<qint64>(item.value("timestamp").toDouble());
        message.source = item.value("source").toString();
        message.text = item.value("text").toString();
        message.outgoing = item.value("outgoing").toBool();
        message.status = item.value("status").toBool();

        if (message.text.isEmpty())
            continue;

        history_messages_.append(message);

        if (message.status)
            view_->addStatus(message.text);
        else
            view_->addMessage(message.source, message.text, message.outgoing, message.timestamp);
    }

    while (history_messages_.size() > kMaxStoredMessages)
        history_messages_.removeFirst();
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::saveHistory() const
{
    const QString file_path = historyFilePath(history_id_);
    if (file_path.isEmpty())
        return;

    if (history_messages_.isEmpty())
    {
        QFile::remove(file_path);
        return;
    }

    QJsonArray items;
    for (const HistoryMessage& message : std::as_const(history_messages_))
    {
        QJsonObject item;
        item["timestamp"] = message.timestamp;
        item["source"] = message.source;
        item["text"] = message.text;
        item["outgoing"] = message.outgoing;
        item["status"] = message.status;
        items.append(item);
    }

    QSaveFile file(file_path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        LOG(ERROR) << "Unable to open chat history file for writing:" << file_path;
        return;
    }

    file.write(QJsonDocument(items).toJson(QJsonDocument::Compact));
    file.commit();
}

//--------------------------------------------------------------------------------------------------
void ChatWindow::appendHistory(const HistoryMessage& message)
{
    history_messages_.append(message);

    while (history_messages_.size() > kMaxStoredMessages)
        history_messages_.removeFirst();

    saveHistory();
}
