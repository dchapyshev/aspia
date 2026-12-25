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

#include "client/desktop/desktop/desktop_window.h"

#include <QMenu>
#include <QSlider>
#include <QWidgetAction>

#include <gtest/gtest.h>

#include "base/serialization.h"
#include "client/config.h"
#include "client/router/router_controller.h"
#include "proto/desktop_channel.h"

//--------------------------------------------------------------------------------------------------
TEST(DesktopAudioTest, SeparatesReceivingAudioFromLocalPlayback)
{
    RouterController controller;
    QList<quint32> sent_volumes;
    QList<int> playback;
    QWidget parent;
    proto::control::Config config = defaultDesktopConfig();
    config.set_audio_volume(0);
    DesktopWindow window(config, &parent);

    QAction* volume = window.findChild<QAction*>("action_volume");
    ASSERT_NE(volume, nullptr);
    ASSERT_NE(volume->menu(), nullptr);
    QMenu* menu = volume->menu();
    ASSERT_FALSE(menu->actions().isEmpty());
    QAction* receive_audio = menu->actions().first();
    ASSERT_TRUE(receive_audio->isCheckable());
    EXPECT_FALSE(receive_audio->isChecked());

    QObject::connect(&window, &ClientWindow::sig_sendMessage, &window,
                     [&](quint8 channel, const QByteArray& buffer)
    {
        if (channel != proto::desktop::CHANNEL_ID_CONTROL)
            return;

        proto::control::ClientToHost message;
        ASSERT_TRUE(parse(buffer, &message));
        if (message.has_config())
            sent_volumes.append(message.config().audio_volume());
    });

    QObject::connect(&window, &DesktopWindow::sig_audioVolumeChanged, &window,
                     [&](int percent) { playback.append(percent); });

    receive_audio->trigger();
    EXPECT_EQ(sent_volumes, QList<quint32>({ 100 }));
    EXPECT_EQ(playback, QList<int>({ 100 }));

    // Each menu opening rebuilds the slider. The receive action and preference must survive.
    ASSERT_TRUE(QMetaObject::invokeMethod(menu, "aboutToShow", Qt::DirectConnection));
    ASSERT_EQ(menu->actions().first(), receive_audio);
    ASSERT_TRUE(receive_audio->isChecked());
    auto* slider_action = qobject_cast<QWidgetAction*>(menu->actions().last());
    ASSERT_NE(slider_action, nullptr);
    ASSERT_NE(slider_action->defaultWidget(), nullptr);
    QSlider* slider = slider_action->defaultWidget()->findChild<QSlider*>();
    ASSERT_NE(slider, nullptr);
    slider->setValue(0);
    EXPECT_TRUE(receive_audio->isChecked());
    EXPECT_EQ(sent_volumes.size(), 1);
    EXPECT_EQ(playback.last(), 0);

    slider->setValue(35);
    receive_audio->trigger();
    EXPECT_FALSE(slider->isEnabled());
    EXPECT_EQ(sent_volumes, QList<quint32>({ 100, 0 }));
    EXPECT_EQ(playback.last(), 0);

    receive_audio->trigger();
    EXPECT_TRUE(slider->isEnabled());
    EXPECT_EQ(sent_volumes, QList<quint32>({ 100, 0, 35 }));
    EXPECT_EQ(playback.last(), 35);

    slider->setValue(0);
    receive_audio->trigger();
    receive_audio->trigger();
    EXPECT_EQ(playback.last(), 35);
    EXPECT_EQ(sent_volumes, QList<quint32>({ 100, 0, 35, 0, 35 }));
}
