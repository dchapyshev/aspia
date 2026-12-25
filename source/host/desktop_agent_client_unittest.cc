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

#include "host/desktop_agent_client.h"

#include <gtest/gtest.h>

#include "base/codec/video_quality.h"
#include "base/numeric_utils.h"
#include "base/serialization.h"
#include "common/desktop_session_constants.h"
#include "proto/desktop_channel.h"

//--------------------------------------------------------------------------------------------------
TEST(DesktopAgentClientTest, AdvancedVideoRequiresVp9AndExplicitNegotiation)
{
    DesktopAgentClient client;
    const quint32 control = makeUint32(proto::desktop::IPC_CHANNEL_ID_SESSION,
                                       proto::desktop::CHANNEL_ID_CONTROL);
    const quint32 video = makeUint32(proto::desktop::IPC_CHANNEL_ID_SESSION,
                                     proto::desktop::CHANNEL_ID_VIDEO);
    int frames = 0;
    bool supported = false;
    QObject::connect(&client, &DesktopAgentClient::sig_sendMessage, &client,
                     [&](quint32 channel, const QByteArray& buffer)
    {
        if (channel == video)
            ++frames;
        if (channel == control)
        {
            proto::control::HostToClient message;
            ASSERT_TRUE(parse(buffer, &message));
            for (const auto& flag : message.capabilities().flag())
            {
                if (flag.name() == kFlagAdvancedVideoQuality)
                    supported = flag.value();
            }
        }
    });
    auto capabilities = [&](bool vp9, bool advanced)
    {
        proto::control::ClientToHost message;
        auto* flag = message.mutable_capabilities()->add_flag();
        flag->set_name(kFlagVideoVP9);
        flag->set_value(vp9);
        flag = message.mutable_capabilities()->add_flag();
        flag->set_name(kFlagAdvancedVideoQuality);
        flag->set_value(advanced);
        client.onMessageReceived(control, serialize(message));
    };
    proto::control::ClientToHost config;
    config.mutable_config()->set_quality(VideoQuality::kLossless);
    config.mutable_config()->mutable_preferred_size()->set_width(640);
    config.mutable_config()->mutable_preferred_size()->set_height(360);

    capabilities(true, false);
    client.onMessageReceived(control, serialize(config));
    ASSERT_TRUE(client.config().has_value());
    EXPECT_EQ(client.config()->quality(), VideoQuality::kHigh);
    EXPECT_EQ(client.preferredSize(), QSize(640, 360));
    client.onVideoData("legacy");
    client.onVideoData("new", true);
    EXPECT_EQ(frames, 1);
    EXPECT_FALSE(supported);

    capabilities(false, true);
    client.onMessageReceived(control, serialize(config));
    EXPECT_EQ(client.config()->quality(), VideoQuality::kHigh);
    EXPECT_FALSE(supported);

    capabilities(true, true);
    client.onMessageReceived(control, serialize(config));
    EXPECT_TRUE(supported);
    EXPECT_EQ(client.config()->quality(), VideoQuality::kLossless);
    EXPECT_TRUE(client.config()->disable_preferred_size());
    EXPECT_TRUE(client.preferredSize().isEmpty());
    client.onVideoData("new", true);
    EXPECT_EQ(frames, 2);

    capabilities(true, false);
    EXPECT_FALSE(supported);
    EXPECT_EQ(client.config()->quality(), VideoQuality::kHigh);
    client.onVideoData("in flight", true);
    EXPECT_EQ(frames, 2);
}
