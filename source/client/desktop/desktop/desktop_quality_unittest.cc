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

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QMenu>
#include <QTemporaryDir>
#include <QtMath>

#include <optional>

#include <gtest/gtest.h>

#include "base/codec/video_quality.h"
#include "base/crypto/data_cryptor.h"
#include "base/crypto/random.h"
#include "base/desktop/frame_aligned.h"
#include "client/config.h"
#include "client/desktop/desktop/desktop_toolbar.h"
#include "client/desktop/desktop/desktop_widget.h"
#include "client/desktop/profiles_tab.h"
#include "client/router/router_controller.h"
#include "client/router/router_test_fixture.h"
#include "client/storage/profile_store.h"
#include "common/desktop_session_constants.h"
#include "proto/desktop_channel.h"
#include "proto/desktop_video.h"

class DesktopQualityTest : public testing::Test
{
protected:
    void SetUp() override
    {
        createWindow(kMediumQuality, false);
    }

    void createWindow(quint32 quality, bool legacy_native)
    {
        delete window_;
        menu_ = nullptr;
        pixels_ = nullptr;
        proto::control::Config config = defaultDesktopConfig();
        config.set_quality(quality);
        config.set_disable_preferred_size(legacy_native);
        config.set_audio_volume(45);
        config.mutable_preferred_size()->set_width(640);
        config.mutable_preferred_size()->set_height(360);

        window_ = new DesktopWindow(config, &parent_);
        window_->resize(800, 450);
        desktop_ = window_->findChild<DesktopWidget*>();
        ASSERT_NE(desktop_, nullptr);

        for (const auto& [role, actions] : window_->tabActionGroups())
        {
            if (role != Tab::ActionRole::VIEW)
                continue;

            for (QAction* action : actions)
            {
                if (action->menu() && action->text() == DesktopToolBar::tr("Image quality"))
                    menu_ = action->menu();
                if (action->menu() && action->text() == DesktopToolBar::tr("Scale"))
                {
                    for (QAction* scale : action->menu()->actions())
                    {
                        if (scale->text() == DesktopToolBar::tr("1:1 pixels"))
                            pixels_ = scale;
                    }
                }
            }
        }

        ASSERT_NE(menu_, nullptr);
        ASSERT_NE(pixels_, nullptr);
        ASSERT_TRUE(pixels_->isCheckable());
        QAction* advanced = window_->findChild<QAction*>("action_menu");
        ASSERT_NE(advanced, nullptr);
        ASSERT_NE(advanced->menu(), nullptr);
        ASSERT_TRUE(advanced->menu()->actions().contains(menu_->menuAction()));

        QObject::connect(window_, &ClientWindow::sig_sendMessage, window_,
                         [this](quint8 channel, const QByteArray& buffer)
        {
            if (channel == proto::desktop::CHANNEL_ID_CONTROL)
            {
                proto::control::ClientToHost message;
                ASSERT_TRUE(parse(buffer, &message));
                if (message.has_config())
                    configs_.append(message.config());
            }
            else if (channel == proto::desktop::CHANNEL_ID_VIDEO)
            {
                proto::video::ClientToHost message;
                ASSERT_TRUE(parse(buffer, &message));
                if (message.has_preferred_size())
                    sizes_.append(QSize(message.preferred_size().width(), message.preferred_size().height()));
            }
            else if (channel == proto::desktop::CHANNEL_ID_INPUT)
            {
                proto::input::ClientToHost message;
                ASSERT_TRUE(parse(buffer, &message));
                if (message.has_mouse())
                    mouse_.append(QPoint(message.mouse().x(), message.mouse().y()));
            }
        });
    }

    void capabilities(std::optional<bool> advanced)
    {
        proto::control::HostToClient message;
        auto* flags = message.mutable_capabilities();
        if (advanced.has_value())
        {
            auto* flag = flags->add_flag();
            flag->set_name(kFlagAdvancedVideoQuality);
            flag->set_value(*advanced);
        }
        const QByteArray buffer = serialize(message);
        ASSERT_TRUE(QMetaObject::invokeMethod(window_, "onControlMessage", Qt::DirectConnection,
                                              Q_ARG(QByteArray, buffer)));
    }

    void showFrame(const QSize& size, const SharedFrame& frame = SharedFrame())
    {
        ASSERT_TRUE(QMetaObject::invokeMethod(window_, "onFrameChanged", Qt::DirectConnection,
                                              Q_ARG(QSize, size), Q_ARG(SharedFrame, frame)));
    }

    QAction* preset(quint32 quality) const
    {
        for (QAction* action : menu_->actions())
        {
            if (action->data().isValid() && action->data().toUInt() == quality)
                return action;
        }
        return nullptr;
    }

    RouterController controller_;
    QList<proto::control::Config> configs_;
    QList<QSize> sizes_;
    QList<QPoint> mouse_;
    QWidget parent_;
    DesktopWindow* window_ = nullptr;
    DesktopWidget* desktop_ = nullptr;
    QMenu* menu_ = nullptr;
    QAction* pixels_ = nullptr;
};

//--------------------------------------------------------------------------------------------------
TEST(DesktopProfileQualityTest, PreservesExplicitLegacySizeUntilPresetSelection)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    DataCryptor::instance().setKey(SecureByteArray(Random::byteArray(32)));
    DatabaseTestPeer::setFilePath(dir.filePath("quality.db3"));
    ASSERT_TRUE(Database::instance().isValid());
    RouterController controller;
    ProfileStore store;
    auto profile = store.defaultProfile();
    auto config = profile.desktopConfig();
    config.set_quality(kMediumQuality);
    config.set_disable_preferred_size(true);
    profile.setDesktopConfig(config);
    ASSERT_TRUE(store.modify(profile));

    ProfilesTab tab;
    auto* combo = tab.findChild<QComboBox*>("combo_quality");
    auto* clipboard = tab.findChild<QCheckBox*>("checkbox_clipboard");
    ASSERT_NE(combo, nullptr);
    ASSERT_NE(clipboard, nullptr);
    EXPECT_EQ(combo->currentData().toUInt(), kMediumQuality);
    clipboard->toggle();
    EXPECT_TRUE(store.defaultProfile().desktopConfig().disable_preferred_size());
    for (quint32 quality : { kMediumQuality, kHighQuality, VideoQuality::kUltra,
                             VideoQuality::kNative, VideoQuality::kLossless, kAutoQuality })
    {
        const int index = combo->findData(quality);
        ASSERT_GE(index, 0);
        combo->setCurrentIndex(index);
        combo->activated(index);
        const auto saved = store.defaultProfile().desktopConfig();
        EXPECT_EQ(saved.quality(), quality);
        EXPECT_EQ(saved.disable_preferred_size(), VideoQuality::usesNativeSize(quality));
    }
}

//--------------------------------------------------------------------------------------------------
TEST_F(DesktopQualityTest, SwitchesBetweenFixedAndAdaptiveQualityWithoutReconnecting)
{
    ASSERT_NE(preset(kMediumQuality), nullptr);
    EXPECT_TRUE(preset(kMediumQuality)->isChecked());
    preset(kMediumQuality)->trigger();
    EXPECT_TRUE(configs_.isEmpty());

    for (quint32 quality : { kHighQuality, kLowQuality, kAutoQuality, kMediumQuality })
    {
        QAction* action = preset(quality);
        ASSERT_NE(action, nullptr);
        action->trigger();
        EXPECT_TRUE(action->isChecked());
        ASSERT_EQ(configs_.size(), 1);
        EXPECT_EQ(configs_.first().quality(), quality);
        EXPECT_EQ(configs_.first().audio_volume(), 45u);
        EXPECT_EQ(configs_.first().disable_preferred_size(), quality == kHighQuality);
        configs_.clear();
    }
}

//--------------------------------------------------------------------------------------------------
TEST_F(DesktopQualityTest, HighDiscardsStartupSizeAndMediumRestoresCurrentViewport)
{
    showFrame(QSize(1920, 1080));
    preset(kHighQuality)->trigger();
    ASSERT_EQ(configs_.size(), 1);
    EXPECT_TRUE(configs_.last().disable_preferred_size());
    EXPECT_FALSE(configs_.last().has_preferred_size());
    EXPECT_EQ(configs_.last().quality(), kHighQuality);
    ASSERT_TRUE(QMetaObject::invokeMethod(window_, "onResizeTimer", Qt::DirectConnection));
    EXPECT_TRUE(sizes_.isEmpty());

    preset(kMediumQuality)->trigger();
    ASSERT_EQ(configs_.size(), 2);
    EXPECT_FALSE(configs_.last().disable_preferred_size());
    ASSERT_EQ(sizes_.size(), 1);
    EXPECT_EQ(sizes_.first(), window_->size() * desktop_->devicePixelRatioF());
}

//--------------------------------------------------------------------------------------------------
TEST_F(DesktopQualityTest, AdvancedPresetsRequireExplicitHostSupportOnEachHandshake)
{
    const quint32 advanced[] = { VideoQuality::kUltra, VideoQuality::kNative, VideoQuality::kLossless };
    for (quint32 quality : advanced)
    {
        ASSERT_NE(preset(quality), nullptr);
        EXPECT_FALSE(preset(quality)->isEnabled());
    }

    capabilities(true);
    for (quint32 quality : advanced)
    {
        ASSERT_TRUE(preset(quality)->isEnabled());
        configs_.clear();
        preset(quality)->trigger();
        ASSERT_EQ(configs_.size(), 1);
        EXPECT_EQ(configs_.first().quality(), quality);
        EXPECT_TRUE(configs_.first().disable_preferred_size());
        EXPECT_FALSE(configs_.first().has_preferred_size());
    }

    capabilities(std::nullopt);
    EXPECT_EQ(configs_.last().quality(), kHighQuality);
    EXPECT_TRUE(preset(kHighQuality)->isChecked());
    for (quint32 quality : advanced)
        EXPECT_FALSE(preset(quality)->isEnabled());

    capabilities(true);
    EXPECT_EQ(configs_.last().quality(), VideoQuality::kLossless);
    capabilities(false);
    EXPECT_EQ(configs_.last().quality(), kHighQuality);
    EXPECT_FALSE(preset(VideoQuality::kLossless)->isEnabled());
}

//--------------------------------------------------------------------------------------------------
TEST_F(DesktopQualityTest, PreservesLegacyNativeResolutionUntilManualSelection)
{
    createWindow(kMediumQuality, true);
    capabilities(std::nullopt);
    ASSERT_EQ(configs_.size(), 1);
    EXPECT_TRUE(configs_.last().disable_preferred_size());
    EXPECT_FALSE(configs_.last().has_preferred_size());

    pixels_->trigger();
    pixels_->trigger();
    EXPECT_EQ(configs_.size(), 1);
    preset(kMediumQuality)->trigger();
    ASSERT_EQ(configs_.size(), 2);
    EXPECT_FALSE(configs_.last().disable_preferred_size());
    capabilities(true);
    EXPECT_FALSE(configs_.last().disable_preferred_size());
}

//--------------------------------------------------------------------------------------------------
TEST_F(DesktopQualityTest, PixelPerfectOverridesFitAndManualScaleAndSurvivesStateRestore)
{
    QAction* fit = window_->findChild<QAction*>("action_fit_window");
    QAction* half = window_->findChild<QAction*>("action_scale50");
    ASSERT_NE(fit, nullptr);
    ASSERT_NE(half, nullptr);
    const QSize screen(1920, 1080);
    showFrame(screen, SharedFrame(FrameAligned::create(screen, 32)));
    EXPECT_EQ(desktop_->size(), window_->size());
    pixels_->trigger();
    ASSERT_EQ(configs_.size(), 1);
    EXPECT_TRUE(configs_.last().disable_preferred_size());
    EXPECT_FALSE(fit->isChecked());
    EXPECT_FALSE(half->isEnabled());
    const auto state = window_->saveState();
    preset(kLowQuality)->trigger();
    EXPECT_TRUE(configs_.last().disable_preferred_size());
    ASSERT_TRUE(QMetaObject::invokeMethod(window_, "onResizeTimer", Qt::DirectConnection));
    EXPECT_TRUE(sizes_.isEmpty());
    pixels_->trigger();
    EXPECT_TRUE(fit->isChecked());
    EXPECT_FALSE(configs_.last().disable_preferred_size());
    EXPECT_EQ(desktop_->size(), window_->size());

    fit->trigger();
    half->trigger();
    EXPECT_EQ(desktop_->size(), screen / 2);
    pixels_->trigger();
    pixels_->trigger();
    EXPECT_TRUE(half->isChecked());
    EXPECT_EQ(desktop_->size(), screen / 2);
    window_->restoreState(state);
    EXPECT_TRUE(pixels_->isChecked());
    EXPECT_TRUE(desktop_->pixelPerfect());
    EXPECT_TRUE(configs_.last().disable_preferred_size());
    fit->trigger();
    EXPECT_FALSE(pixels_->isChecked());
    EXPECT_EQ(desktop_->size(), window_->size());
}

//--------------------------------------------------------------------------------------------------
TEST_F(DesktopQualityTest, PixelPerfectPaintAndPointerUsePhysicalPixels)
{
    // Odd dimensions force padding at both 125% and 150% desktop scaling.
    const QSize size(37, 23);
    SharedFrame frame(FrameAligned::create(size, 32));
    ASSERT_TRUE(frame.isValid());
    {
        auto access = frame.write();
        for (int y = 0; y < size.height(); ++y)
        {
            auto* row = reinterpret_cast<QRgb*>(access.get().frameDataAtPos(0, y));
            for (int x = 0; x < size.width(); ++x)
                row[x] = qRgb(x, y, (x + y) % 2 ? 255 : 0);
        }
    }

    pixels_->trigger();
    showFrame(size, frame);
    const qreal dpr = desktop_->devicePixelRatioF();
    EXPECT_EQ(desktop_->size(), QSize(qCeil(size.width() / dpr), qCeil(size.height() / dpr)));
    QImage rendered(desktop_->size() * dpr, QImage::Format_RGB32);
    rendered.setDevicePixelRatio(dpr);
    rendered.fill(Qt::black);
    desktop_->render(&rendered);
    const QImage expected = desktop_->frameImage();
    for (int y = 0; y < size.height(); ++y)
    {
        for (int x = 0; x < size.width(); ++x)
            ASSERT_EQ(rendered.pixel(x, y), expected.pixel(x, y)) << x << ", " << y;
    }

    desktop_->doMouseEvent(QEvent::MouseButtonPress, Qt::LeftButton, QPointF(11, 17) / dpr);
    desktop_->doMouseEvent(QEvent::MouseButtonRelease, Qt::NoButton, QPointF(12, 18) / dpr);
    ASSERT_EQ(mouse_.size(), 2);
    EXPECT_EQ(mouse_.first(), QPoint(11, 17));
    EXPECT_EQ(mouse_.last(), QPoint(12, 18));
    EXPECT_EQ(desktop_->framePosition(QPointF(-1, -1)), QPoint(0, 0));
    EXPECT_EQ(desktop_->framePosition(QPointF(100, 100)), QPoint(36, 22));

    const QSize next(191, 97);
    showFrame(next, SharedFrame(FrameAligned::create(next, 32)));
    QEvent change(QEvent::DevicePixelRatioChange);
    QApplication::sendEvent(desktop_, &change);
    EXPECT_EQ(desktop_->size(), QSize(qCeil(next.width() / dpr), qCeil(next.height() / dpr)));
    EXPECT_TRUE(sizes_.isEmpty());
}
