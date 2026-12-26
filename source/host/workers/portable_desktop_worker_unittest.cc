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

#include "host/workers/portable_desktop_worker.h"

#include <gtest/gtest.h>

#include "base/numeric_utils.h"
#include "base/serialization.h"
#include "common/desktop_session_constants.h"
#include "proto/desktop_channel.h"

//--------------------------------------------------------------------------------------------------
TEST(PortableDesktopWorkerTest, AudioRequiresAnOptedInAndCompatibleClient)
{
    QList<bool> capture;
    QList<quint32> recipients;

    WorkerManager manager;
    manager.add(std::make_unique<PortableDesktopWorker>());
    manager.start();
    auto* worker = manager.find<PortableDesktopWorker>();
    ASSERT_NE(worker, nullptr);

    const quint32 control = makeUint32(proto::desktop::IPC_CHANNEL_ID_SESSION,
                                       proto::desktop::CHANNEL_ID_CONTROL);
    const quint32 audio = makeUint32(proto::desktop::IPC_CHANNEL_ID_SESSION,
                                     proto::desktop::CHANNEL_ID_AUDIO);
    QObject::connect(worker, &PortableDesktopWorker::sig_audioEnabled, worker,
                     [&](bool enabled) { capture.append(enabled); });
    QObject::connect(worker, &PortableDesktopWorker::sig_clientMessage, worker,
                     [&](quint32 id, quint32 channel, const QByteArray&)
    {
        if (channel == audio)
            recipients.append(id);
    });

    auto run = [&]()
    {
        auto configure = [&](quint32 id, bool supports_opus, quint32 volume)
        {
            worker->onClientStarted(id);
            proto::control::ClientToHost capabilities;
            auto* flag = capabilities.mutable_capabilities()->add_flag();
            flag->set_name(kFlagAudioOpus);
            flag->set_value(supports_opus);
            worker->onClientMessage(id, control, serialize(capabilities));

            proto::control::ClientToHost config;
            config.mutable_config()->set_audio_volume(volume);
            worker->onClientMessage(id, control, serialize(config));
        };

        configure(1, false, 100);
        configure(2, true, 0);
        configure(3, true, 60);
        worker->onAudioData("packet");
        worker->onClientFinished(1);
        worker->onClientFinished(2);
        worker->onClientFinished(3);
    };
    ASSERT_TRUE(QMetaObject::invokeMethod(worker, run, Qt::BlockingQueuedConnection));

    EXPECT_EQ(recipients, QList<quint32>({ 3 }));
    EXPECT_EQ(capture, QList<bool>({ false, false, true, true, true, false }));
}
