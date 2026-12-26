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

#ifndef HOST_TERMINAL_AGENT_H
#define HOST_TERMINAL_AGENT_H

#include <QObject>
#include <QString>

#include <memory>

class IpcChannel;
class TerminalProcess;
class ZstdStreamCompressor;

class TerminalAgent final : public QObject
{
    Q_OBJECT

public:
    explicit TerminalAgent(QObject* parent = nullptr);
    ~TerminalAgent() final;

    void start(const QString& channel_id);

#if defined(Q_OS_WINDOWS)
    static bool isHostService(quint32 pid);
#endif

private slots:
    void onIpcConnected();
    void onIpcDisconnected();
    void onIpcErrorOccurred();
    void onIpcMessageReceived(quint32 channel_id, const QByteArray& buffer);

    void onPtyOutput(const QByteArray& data);
    void onPtyFinished();

private:
    IpcChannel* ipc_channel_ = nullptr;
    TerminalProcess* terminal_process_ = nullptr;
    bool process_started_ = false;

    // Streaming zstd compressor for the host -> client output (the PTY byte stream is highly
    // compressible). Client input is left uncompressed.
    std::unique_ptr<ZstdStreamCompressor> output_compressor_;

    Q_DISABLE_COPY_MOVE(TerminalAgent)
};

#endif // HOST_TERMINAL_AGENT_H
