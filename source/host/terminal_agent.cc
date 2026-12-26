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

#include "host/terminal_agent.h"

#include <QCoreApplication>

#include <algorithm>

#include "base/logging.h"
#include "base/serialization.h"
#include "base/codec/zstd_stream_compressor.h"
#include "base/ipc/ipc_channel.h"
#include "host/terminal_process.h"
#include "proto/terminal.h"

#if defined(Q_OS_WINDOWS)
#include "base/win/registry.h"
#include "base/win/scoped_object.h"
#include "host/service.h"
#include "host/terminal_access.h"
#endif

namespace {

const int kDefaultColumns = 80;
const int kDefaultRows = 24;

// The client-supplied terminal size is untrusted. Clamp it to a sane range before it reaches the
// pseudo console (cast to SHORT) or forkpty, so out-of-range values cannot produce a degenerate or
// invalid console.
const int kMinColumns = 1;
const int kMaxColumns = 2000;
const int kMinRows = 1;
const int kMaxRows = 2000;

} // namespace

//--------------------------------------------------------------------------------------------------
TerminalAgent::TerminalAgent(QObject* parent)
    : QObject(parent),
      output_compressor_(std::make_unique<ZstdStreamCompressor>())
{
    LOG(INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
TerminalAgent::~TerminalAgent()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void TerminalAgent::start(const QString& channel_id)
{
    LOG(INFO) << "Starting (channel_id:" << channel_id << ")";

    ipc_channel_ = new IpcChannel(this);

    connect(ipc_channel_, &IpcChannel::sig_connected, this, &TerminalAgent::onIpcConnected);
    connect(ipc_channel_, &IpcChannel::sig_disconnected, this, &TerminalAgent::onIpcDisconnected);
    connect(ipc_channel_, &IpcChannel::sig_errorOccurred, this, &TerminalAgent::onIpcErrorOccurred);
    connect(ipc_channel_, &IpcChannel::sig_messageReceived, this, &TerminalAgent::onIpcMessageReceived);

    ipc_channel_->connectTo(channel_id);
}

#if defined(Q_OS_WINDOWS)
//--------------------------------------------------------------------------------------------------
TerminalAccess::Token TerminalAccess::tokenState(HANDLE token)
{
    TOKEN_ELEVATION_TYPE type = {};
    TOKEN_ELEVATION elevation = {};
    DWORD length = 0;
    if (!GetTokenInformation(token, TokenElevationType, &type, sizeof(type), &length) ||
        length != sizeof(type) ||
        !GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &length) ||
        length != sizeof(elevation))
    {
        return Token::UNKNOWN;
    }
    return classifyToken(type, elevation.TokenIsElevated);
}

//--------------------------------------------------------------------------------------------------
TerminalAccess::Token TerminalAccess::currentTokenState()
{
    ScopedHandle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.recieve()))
        return Token::UNKNOWN;
    return tokenState(token);
}

//--------------------------------------------------------------------------------------------------
bool TerminalAccess::securePromptEnabled()
{
    const RegKey key(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System",
                     KEY_QUERY_VALUE | KEY_WOW64_64KEY);
    auto read = [&key](const QString& name, DWORD* value)
    {
        DWORD type = 0;
        DWORD size = sizeof(*value);
        return key.readValue(name, value, &size, &type) == ERROR_SUCCESS &&
               type == REG_DWORD && size == sizeof(*value);
    };
    DWORD enabled = 0;
    DWORD secure_desktop = 0;
    DWORD behavior = 0;
    return key.isValid() && read("EnableLUA", &enabled) &&
           read("PromptOnSecureDesktop", &secure_desktop) &&
           read("ConsentPromptBehaviorAdmin", &behavior) &&
           requiresSecurePrompt(enabled, secure_desktop, behavior);
}

//--------------------------------------------------------------------------------------------------
// static
bool TerminalAgent::isHostService(quint32 pid)
{
    ScopedScHandle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!manager.isValid())
        return false;
    ScopedScHandle service(OpenServiceW(manager, qUtf16Printable(QString::fromLatin1(Service::kName)),
                                        SERVICE_QUERY_STATUS));
    if (!service.isValid())
        return false;

    SERVICE_STATUS_PROCESS status = {};
    DWORD needed = 0;
    return pid != 0 && QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
        reinterpret_cast<BYTE*>(&status), sizeof(status), &needed) &&
        status.dwCurrentState == SERVICE_RUNNING && status.dwProcessId == pid;
}
#endif

//--------------------------------------------------------------------------------------------------
void TerminalAgent::onIpcConnected()
{
#if defined(Q_OS_WINDOWS)
    // Validate the pipe's real server before starting a shell or accepting any input.
    const auto state = TerminalAccess::currentTokenState();
    const bool elevated = state == TerminalAccess::Token::FULL;
    if (state == TerminalAccess::Token::UNKNOWN ||
        (elevated && (!isHostService(ipc_channel_->processId()) || !TerminalAccess::securePromptEnabled())))
    {
        LOG(ERROR) << "Unable to verify terminal agent access";
        QCoreApplication::quit();
        return;
    }
#endif
    terminal_process_ = TerminalProcess::create(this);
    if (!terminal_process_)
    {
        LOG(ERROR) << "Terminal sessions are not supported on this system";
        QCoreApplication::quit();
        return;
    }

#if defined(Q_OS_WINDOWS)
    // An elevated shell must not be resolved through the user's working directory or PATH.
    if (elevated)
    {
        wchar_t system_dir[MAX_PATH];
        const UINT size = GetSystemDirectoryW(system_dir, MAX_PATH);
        if (!size || size >= MAX_PATH)
        {
            QCoreApplication::quit();
            return;
        }
        terminal_process_->setCommand(QString::fromWCharArray(system_dir) +
            "\\WindowsPowerShell\\v1.0\\powershell.exe", { "-NoProfile" });
    }
#endif

    connect(terminal_process_, &TerminalProcess::sig_output, this, &TerminalAgent::onPtyOutput);
    connect(terminal_process_, &TerminalProcess::sig_finished, this, &TerminalAgent::onPtyFinished);

    ipc_channel_->setPaused(false);
}

//--------------------------------------------------------------------------------------------------
void TerminalAgent::onIpcDisconnected()
{
    LOG(INFO) << "IPC connection is terminated";
    QCoreApplication::quit();
}

//--------------------------------------------------------------------------------------------------
void TerminalAgent::onIpcErrorOccurred()
{
    LOG(INFO) << "Unable to connect to IPC server";
    QCoreApplication::quit();
}

//--------------------------------------------------------------------------------------------------
void TerminalAgent::onIpcMessageReceived(quint32 /* ipc_channel_id */, const QByteArray& buffer)
{
    if (!terminal_process_)
        return;

    proto::terminal::ClientToHost message;
    if (!parse(buffer, &message))
    {
        LOG(ERROR) << "Unable to parse message";
        return;
    }

    if (!process_started_)
    {
        const int columns = std::clamp(
            message.has_resize() ? static_cast<int>(message.resize().columns()) : kDefaultColumns,
            kMinColumns, kMaxColumns);
        const int rows = std::clamp(
            message.has_resize() ? static_cast<int>(message.resize().rows()) : kDefaultRows,
            kMinRows, kMaxRows);

        if (!terminal_process_->start(columns, rows))
        {
            LOG(ERROR) << "Unable to start terminal process";
            QCoreApplication::quit();
            return;
        }

        process_started_ = true;
    }
    else if (message.has_resize())
    {
        const int columns = std::clamp(static_cast<int>(message.resize().columns()), kMinColumns, kMaxColumns);
        const int rows = std::clamp(static_cast<int>(message.resize().rows()), kMinRows, kMaxRows);
        terminal_process_->resize(columns, rows);
    }

    if (message.has_data())
        terminal_process_->writeInput(QByteArray::fromStdString(message.data().data()));
}

//--------------------------------------------------------------------------------------------------
void TerminalAgent::onPtyOutput(const QByteArray& data)
{
    if (!ipc_channel_)
        return;

    proto::terminal::HostToClient message;
    message.mutable_data()->set_data(output_compressor_->compress(data));
    ipc_channel_->send(0, serialize(message));
}

//--------------------------------------------------------------------------------------------------
void TerminalAgent::onPtyFinished()
{
    LOG(INFO) << "Terminal process finished";
    QCoreApplication::quit();
}
