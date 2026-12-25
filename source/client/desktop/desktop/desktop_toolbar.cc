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

#include "client/desktop/desktop/desktop_toolbar.h"

#include <QActionGroup>
#include <QBuffer>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QMenu>
#include <QSlider>
#include <QTimer>
#include <QToolButton>
#include <QWidgetAction>

#include "base/auto_qpointer.h"
#include "base/logging.h"
#include "base/time_types.h"
#include "base/codec/video_quality.h"
#include "client/config.h"
#include "client/desktop/desktop/select_screen_action.h"
#include "client/desktop/desktop/ui_desktop_toolbar.h"
#include "common/desktop_session_constants.h"
#include "common/gui_application.h"
#include "common/desktop/msg_box.h"
#include "proto/desktop_control.h"
#include "proto/desktop_power.h"
#include "proto/desktop_screen.h"
#include "proto/desktop_tools.h"
#include "proto/peer.h"

namespace {

const int kMaxToolCount = 64;
const int kMaxToolNameLength = 128;
const int kMaxIconSize = 256;

const char kScaleKey[] = "scale";
const char kPixelPerfectKey[] = "pixel_perfect";
const char kAutoScrollKey[] = "autoscroll";
const char kPinnedKey[] = "pinned";
const char kWaitForHostKey[] = "wait_for_host";

struct KeyCombination
{
    const char* text;
    QKeyCombination keys;
};

//--------------------------------------------------------------------------------------------------
QIcon toolIcon(const std::string& data)
{
    if (data.empty())
        return GuiApplication::svgIcon(":/img/application-window.svg");

    QByteArray bytes = QByteArray::fromRawData(data.data(), static_cast<qsizetype>(data.size()));
    QBuffer buffer(&bytes);

    QImageReader reader(&buffer);
    const QSize size = reader.size();
    if (!size.isValid() || size.width() > kMaxIconSize || size.height() > kMaxIconSize)
        return GuiApplication::svgIcon(":/img/application-window.svg");

    const QImage image = reader.read();
    if (image.isNull())
        return GuiApplication::svgIcon(":/img/application-window.svg");

    return QIcon(QPixmap::fromImage(image));
}

//--------------------------------------------------------------------------------------------------
QList<KeyCombination> keyCombinations(HostOs os)
{
    if (os == HostOs::WINDOWS)
    {
        return
        {
            { "Ctrl+Shift+Esc",  Qt::ControlModifier | Qt::ShiftModifier | Qt::Key_Escape },
            { "Alt+Tab",         Qt::AltModifier | Qt::Key_Tab                            },
            { "Alt+F4",          Qt::AltModifier | Qt::Key_F4                             },
            { "Win",             Qt::Key_Meta                                             },
            { "Win+R",           Qt::MetaModifier | Qt::Key_R                             },
            { "Win+D",           Qt::MetaModifier | Qt::Key_D                             },
            { "Win+E",           Qt::MetaModifier | Qt::Key_E                             },
            { "PrintScreen",     Qt::Key_Print                                            },
            { "Alt+PrintScreen", Qt::AltModifier | Qt::Key_Print                          }
        };
    }

    if (os == HostOs::MACOS)
    {
        return
        {
            { "Cmd+Tab",        Qt::MetaModifier | Qt::Key_Tab                      },
            { "Cmd+Space",      Qt::MetaModifier | Qt::Key_Space                    },
            { "Cmd+Q",          Qt::MetaModifier | Qt::Key_Q                        },
            { "Cmd+Option+Esc", Qt::MetaModifier | Qt::AltModifier | Qt::Key_Escape },
            { "Ctrl+Cmd+Q",     Qt::ControlModifier | Qt::MetaModifier | Qt::Key_Q  },
            { "Cmd+Shift+3",    Qt::MetaModifier | Qt::ShiftModifier | Qt::Key_3    },
            { "Cmd+Shift+4",    Qt::MetaModifier | Qt::ShiftModifier | Qt::Key_4    }
        };
    }

    if (os == HostOs::LINUX)
    {
        return
        {
            { "Alt+Tab",    Qt::AltModifier | Qt::Key_Tab                     },
            { "Super",      Qt::Key_Meta                                      },
            { "Alt+F2",     Qt::AltModifier | Qt::Key_F2                      },
            { "Alt+F4",     Qt::AltModifier | Qt::Key_F4                      },
            { "Ctrl+Alt+T", Qt::ControlModifier | Qt::AltModifier | Qt::Key_T }
        };
    }

    return {};
}

//--------------------------------------------------------------------------------------------------
bool isValidScale(qint64 scale)
{
    switch (scale)
    {
        case 100:
        case 90:
        case 80:
        case 70:
        case 60:
        case 50:
        case -1:
            return true;

        default:
            return false;
    }
}

} // namespace

//--------------------------------------------------------------------------------------------------
DesktopToolBar::DesktopToolBar(QWidget* parent)
    : QFrame(parent),
      ui(std::make_unique<Ui::DesktopToolBar>())
{
    LOG(INFO) << "Ctor";
    ui->setupUi(this);

    hide_timer_ = new QTimer(this);
    connect(hide_timer_, &QTimer::timeout, this, &DesktopToolBar::onHideTimer);

    screens_group_ = new QActionGroup(this);

    resolutions_menu_ = new QMenu(this);
    resolutions_group_ = new QActionGroup(resolutions_menu_);

    connect(resolutions_menu_, &QMenu::aboutToShow, this, &DesktopToolBar::onMenuShow);
    connect(resolutions_menu_, &QMenu::aboutToHide, this, &DesktopToolBar::onMenuHide);

    connect(resolutions_group_, &QActionGroup::triggered, this, [this](QAction* action)
    {
        onChangeResolutionAction(action);
    });

    sessions_menu_ = new QMenu(this);
    sessions_group_ = new QActionGroup(sessions_menu_);
    ui->action_switch_session->setMenu(sessions_menu_);

    QToolButton* switch_session_button = qobject_cast<QToolButton*>(
        ui->toolbar->widgetForAction(ui->action_switch_session));
    switch_session_button->setPopupMode(QToolButton::InstantPopup);

    connect(sessions_menu_, &QMenu::aboutToShow, this, &DesktopToolBar::onMenuShow);
    connect(sessions_menu_, &QMenu::aboutToHide, this, &DesktopToolBar::onMenuHide);
    connect(sessions_group_, &QActionGroup::triggered, this, &DesktopToolBar::onSwitchSessionAction);

    key_combinations_menu_ = new QMenu(this);
    ui->action_key_combinations->setMenu(key_combinations_menu_);

    QToolButton* key_combinations_button = qobject_cast<QToolButton*>(
        ui->toolbar->widgetForAction(ui->action_key_combinations));
    key_combinations_button->setPopupMode(QToolButton::InstantPopup);

    connect(key_combinations_menu_, &QMenu::aboutToShow, this, &DesktopToolBar::onMenuShow);
    connect(key_combinations_menu_, &QMenu::aboutToHide, this, &DesktopToolBar::onMenuHide);
    connect(key_combinations_menu_, &QMenu::triggered, this, &DesktopToolBar::onKeyCombinationAction);

    connect(ui->action_autosize, &QAction::triggered, this, &DesktopToolBar::onAutosizeButton);
    connect(ui->action_fullscreen, &QAction::triggered, this, &DesktopToolBar::onFullscreenButton);
    connect(ui->action_system_info, &QAction::triggered, this, [this]()
    {
        LOG(INFO) << "[ACTION] System info requested";
        emit sig_startSession(proto::peer::SESSION_TYPE_SYSTEM_INFO);
    });
    connect(ui->action_task_manager, &QAction::triggered, this, [this]()
    {
        LOG(INFO) << "[ACTION] Task manager requested";
        emit sig_startTaskManager();
    });
    connect(ui->action_statistics, &QAction::triggered, this, [this]()
    {
        LOG(INFO) << "[ACTION] Statistics requested";
        emit sig_startStatistics();
    });
    connect(ui->action_minimize, &QAction::triggered, this, [this]()
    {
        LOG(INFO) << "[ACTION] Minimize session";
        emit sig_minimizeSession();
    });
    connect(ui->action_close, &QAction::triggered, this, [this]()
    {
        LOG(INFO) << "[ACTION] Close session";
        emit sig_closeSession();
    });

    createAdditionalMenu();
    createVolumeMenu();

    connect(ui->action_cad, &QAction::triggered, this, &DesktopToolBar::onCtrlAltDel);
    connect(ui->action_send_key_combinations, &QAction::triggered, this, [this](bool checked)
    {
        LOG(INFO) << "[ACTION] Send key combinations:" << checked;
        updateKeyCombinationsVisibility();
        emit sig_sendKeyCombinationsChanged(checked);
    });

    connect(ui->action_terminal, &QAction::triggered, this, [this]()
    {
        LOG(INFO) << "[ACTION] Terminal requested";
        emit sig_startSession(proto::peer::SESSION_TYPE_TERMINAL);
    });

    connect(ui->action_file_transfer, &QAction::triggered, this, [this]()
    {
        LOG(INFO) << "[ACTION] File transfer requested";
        emit sig_startSession(proto::peer::SESSION_TYPE_FILE_TRANSFER);
    });

    connect(ui->action_text_chat, &QAction::triggered, this, [this]()
    {
        LOG(INFO) << "[ACTION] Text chat requested";
        emit sig_startSession(proto::peer::SESSION_TYPE_CHAT);
    });

    // Default state matches the .ui defaults: pin off, toolbar hidden, frame visible.
    hide_timer_->start(MilliSeconds(0));

    showFullScreenButtons(false);
    adjustSize();
}

//--------------------------------------------------------------------------------------------------
DesktopToolBar::~DesktopToolBar()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::enableScreenSelect(bool enable)
{
    LOG(INFO) << "enableScreenSelect:" << enable;
    // By default, we disable the monitor selection menu. Selection will be enabled when receiving
    // a list of monitors.
    updateSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::enablePowerControl(bool enable)
{
    LOG(INFO) << "enablePowerControl:" << enable;

    ui->action_power_control->setVisible(enable);
    ui->action_power_control->setEnabled(enable);

    if (!enable)
    {
        power_menu_.reset();
    }
    else
    {
        power_menu_.reset(new QMenu());
        power_menu_->addAction(ui->action_shutdown);
        power_menu_->addAction(ui->action_reboot);
        power_menu_->addAction(ui->action_reboot_safe_mode);
        power_menu_->addSeparator();
        power_menu_->addAction(ui->action_logoff);
        power_menu_->addAction(ui->action_lock);

        ui->action_power_control->setMenu(power_menu_.get());

        QToolButton* button = qobject_cast<QToolButton*>(
            ui->toolbar->widgetForAction(ui->action_power_control));
        button->setPopupMode(QToolButton::InstantPopup);

        // New capabilities that arrive while a question of the slot is shown recreate the menu the
        // slot is called from and crash the client, so the slot runs after the menu is done.
        connect(power_menu_.get(), &QMenu::triggered, this, &DesktopToolBar::onPowerControl,
                Qt::QueuedConnection);
        connect(power_menu_.get(), &QMenu::aboutToShow, this, &DesktopToolBar::onMenuShow);
        connect(power_menu_.get(), &QMenu::aboutToHide, this, &DesktopToolBar::onMenuHide);
    }

    updateSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::enableTextChat(bool enable)
{
    LOG(INFO) << "enableTextChat:" << enable;
    ui->action_text_chat->setVisible(enable);
    ui->action_text_chat->setEnabled(enable);
    updateSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::enableTerminal(bool enable)
{
    LOG(INFO) << "enableTerminal:" << enable;
    ui->action_terminal->setVisible(enable);
    ui->action_terminal->setEnabled(enable);
    updateSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::enableSystemInfo(bool enable)
{
    LOG(INFO) << "enableSystemInfo:" << enable;
    ui->action_system_info->setVisible(enable);
    ui->action_system_info->setEnabled(enable);
    updateSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::enableTaskManager(bool enable)
{
    LOG(INFO) << "enableTaskManager:" << enable;
    ui->action_task_manager->setVisible(enable);
    ui->action_task_manager->setEnabled(enable);
    updateSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::enableCtrlAltDelFeature(bool enable)
{
    LOG(INFO) << "enableCtrlAltDelFeature:" << enable;
    ui->action_cad->setVisible(enable);
    ui->action_cad->setEnabled(enable);
    updateSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::enableRebootInSafeMode(bool enable)
{
    LOG(INFO) << "enableRebootInSafeMode:" << enable;
    ui->action_reboot_safe_mode->setVisible(enable);
    ui->action_reboot_safe_mode->setEnabled(enable);
    updateSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::enableWaitForHost(bool enable)
{
    LOG(INFO) << "enableWaitForHost:" << enable;
    wait_for_host_enabled_ = enable;
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::enablePasteAsKeystrokesFeature(bool enable)
{
    LOG(INFO) << "enablePasteAsKeystrokesFeature:" << enable;
    ui->action_paste_clipboard_as_keystrokes->setEnabled(enable);
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::setScreenList(const proto::screen::ScreenList& screen_list)
{
    LOG(INFO) << "Setting up a new list of screens (screens:" << screen_list.screen_size()
              << "resolutions:" << screen_list.resolution_size() << ")";

    for (int i = 0; i < screen_actions_.size(); ++i)
        delete screen_actions_[i];
    screen_actions_.clear();
    resolutions_menu_->clear();

    current_screen_id_ = screen_list.current_screen();
    current_resolution_ = QSize(0, 0);
    screen_count_ = screen_list.screen_size();

    for (int i = 0; i < screen_list.screen_size(); ++i)
    {
        const proto::screen::Screen& screen = screen_list.screen(i);

        if (screen_list.current_screen() == screen.id())
        {
            current_resolution_.setWidth(screen.resolution().width());
            current_resolution_.setHeight(screen.resolution().height());
        }
    }

    // If it has only one screen or an empty list is received.
    if (screen_list.screen_size() > 1)
    {
        for (int i = 0; i < screen_list.screen_size(); ++i)
        {
            const proto::screen::Screen& screen = screen_list.screen(i);
            bool is_primary = screen.id() == screen_list.primary_screen();

            SelectScreenAction* action =
                new SelectScreenAction(i + 1, screen, is_primary, ui->toolbar);

            ui->toolbar->insertAction(ui->action_power_control, action);
            screen_actions_.append(action);
            screens_group_->addAction(action);

            if (screen_list.current_screen() == screen.id())
            {
                action->setChecked(true);

                if (screen_list.resolution_size() > 0)
                {
                    action->setMenu(resolutions_menu_);

                    QToolButton* button = qobject_cast<QToolButton*>(
                        ui->toolbar->widgetForAction(action));
                    if (button)
                        button->setPopupMode(QToolButton::InstantPopup);
                }
            }

            connect(action, &SelectScreenAction::toggled, this, [this, action](bool checked)
            {
                if (checked)
                    onChangeScreenAction(action);
            });
        }

        if (screen_list.full_desktop_supported())
        {
            SelectScreenAction* action = new SelectScreenAction(ui->toolbar);

            ui->toolbar->insertAction(ui->action_power_control, action);
            screen_actions_.append(action);
            screens_group_->addAction(action);

            if (screen_list.current_screen() == action->screen().id())
                action->setChecked(true);

            connect(action, &SelectScreenAction::toggled, this, [this, action](bool checked)
            {
                if (checked)
                    onChangeScreenAction(action);
            });
        }
    }
    else
    {
        QAction* resolution_select_action = new QAction(ui->toolbar);

        QString text = tr("Resolution selection");
        resolution_select_action->setText(text);
        resolution_select_action->setToolTip(text);
        resolution_select_action->setIcon(QIcon(":/img/computer.svg"));
        resolution_select_action->setMenu(resolutions_menu_);

        ui->toolbar->insertAction(ui->action_power_control, resolution_select_action);
        screen_actions_.append(resolution_select_action);

        QToolButton* button = qobject_cast<QToolButton*>(
            ui->toolbar->widgetForAction(resolution_select_action));
        if (button)
            button->setPopupMode(QToolButton::InstantPopup);

        if (screen_list.resolution_size() < 1)
            resolution_select_action->setVisible(false);
    }

    if (screen_list.resolution_size() > 0)
    {
        for (int i = 0; i < screen_list.resolution_size(); ++i)
        {
            QSize resolution =
                QSize(screen_list.resolution(i).width(), screen_list.resolution(i).height());

            QAction* resolution_action = new QAction(resolutions_menu_);
            resolution_action->setText(
                QString("%1x%2").arg(resolution.width()).arg(resolution.height()));
            resolution_action->setData(resolution);
            resolution_action->setCheckable(true);
            if (resolution == current_resolution_)
                resolution_action->setChecked(true);

            resolutions_group_->addAction(resolution_action);
            resolutions_menu_->addAction(resolution_action);
        }
    }

    updateSize();

    emit sig_actionsChanged();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::setSessionList(const proto::control::SessionList& session_list)
{
    LOG(INFO) << "Received:" << session_list;

    bool enable = session_list.session_size() != 0;

    ui->action_switch_session->setVisible(enable);
    ui->action_switch_session->setEnabled(enable);

    for (int i = 0; i < sessions_actions_.size(); ++i)
        delete sessions_actions_[i];
    sessions_actions_.clear();
    sessions_menu_->clear();

    if (enable)
    {
        for (int i = 0; i < session_list.session_size(); ++i)
        {
            const proto::control::Session& session = session_list.session(i);
            if (session.session_id() != session_list.console_session_id() && !session.is_active())
                continue;

            QString user_name = QString::fromStdString(session.user_name());
            bool is_console = session.session_id() == session_list.console_session_id();

            QAction* session_action = new QAction();
            session_action->setProperty("session_index", i);
            session_action->setProperty("user_name", user_name);
            session_action->setProperty("is_console", is_console);
            session_action->setText(formatSessionText(i, user_name, is_console));
            session_action->setData(session.session_id());
            session_action->setCheckable(true);

            if (session_list.current_session_id() == session.session_id())
                session_action->setChecked(true);

            sessions_group_->addAction(session_action);
            sessions_menu_->addAction(session_action);
            sessions_actions_.append(session_action);
        }
    }

    updateSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::setToolList(const proto::tools::ToolList& tool_list)
{
    LOG(INFO) << "Setting up a new list of tools (tools:" << tool_list.tool_size()
              << "scripts:" << tool_list.script_size() << ")";

    ui->action_tools->setMenu(nullptr);
    tools_menu_.reset();

    const bool enable = tool_list.tool_size() > 0 || tool_list.script_size() > 0;

    ui->action_tools->setVisible(enable);
    ui->action_tools->setEnabled(enable);

    if (enable)
    {
        tools_menu_.reset(new QMenu());

        if (tool_list.script_size() > 0)
        {
            // The scripts are kept apart from the tools: a tool opens a window of the operating
            // system for the operator to work in, a script changes something on the machine itself.
            const QIcon script_icon = GuiApplication::svgIcon(":/img/terminal.svg");

            QMenu* scripts_menu = tools_menu_->addMenu(script_icon, tr("Scripts"));
            scripts_menu->setToolTipsVisible(true);

            const int script_count = std::min(tool_list.script_size(), kMaxToolCount);

            for (int i = 0; i < script_count; ++i)
            {
                const proto::tools::Script& script = tool_list.script(i);

                QAction* action = scripts_menu->addAction(
                    QString::fromStdString(script.name()).left(kMaxToolNameLength));
                action->setData(script.id());
                action->setIcon(script_icon);
                action->setToolTip(
                    QString::fromStdString(script.description()).left(kMaxToolNameLength));
                action->setProperty("is_script", true);
                action->setProperty("confirm", script.confirm());
            }

            if (tool_list.tool_size() > 0)
                tools_menu_->addSeparator();
        }

        const int tool_count = std::min(tool_list.tool_size(), kMaxToolCount);

        for (int i = 0; i < tool_count; ++i)
        {
            const proto::tools::Tool& tool = tool_list.tool(i);

            QAction* action = tools_menu_->addAction(
                QString::fromStdString(tool.name()).left(kMaxToolNameLength));
            action->setData(tool.id());
            action->setIcon(toolIcon(tool.icon()));
        }

        ui->action_tools->setMenu(tools_menu_.get());

        QToolButton* button = qobject_cast<QToolButton*>(
            ui->toolbar->widgetForAction(ui->action_tools));
        if (button)
            button->setPopupMode(QToolButton::InstantPopup);

        // A submenu passes what was chosen in it to the menu holding it, so the scripts arrive here
        // as well.
        connect(tools_menu_.get(), &QMenu::triggered, this, [this](QAction* action)
        {
            const qint32 id = action->data().toInt();

            if (!action->property("is_script").toBool())
            {
                LOG(INFO) << "[ACTION] Tool requested:" << action->text() << "(id:" << id << ")";
                emit sig_executeTool(id);
                return;
            }

            LOG(INFO) << "[ACTION] Script requested:" << action->text() << "(id:" << id << ")";

            if (action->property("confirm").toBool())
            {
                // A new tool list that arrives while the question is shown deletes the menu this
                // handler is called from and crashes the client, so the question is asked later.
                QMetaObject::invokeMethod(this, [this, id, name = action->text()]()
                {
                    if (MsgBox::question(this, tr("Are you sure you want to run \"%1\" on the remote "
                                                  "computer?").arg(name)) != MsgBox::Yes)
                    {
                        LOG(INFO) << "[ACTION] Script rejected by user";
                        return;
                    }

                    emit sig_executeScript(id);
                }, Qt::QueuedConnection);
                return;
            }

            emit sig_executeScript(id);
        });

        connect(tools_menu_.get(), &QMenu::aboutToShow, this, &DesktopToolBar::onMenuShow);
        connect(tools_menu_.get(), &QMenu::aboutToHide, this, &DesktopToolBar::onMenuHide);
    }

    updateSize();

    emit sig_actionsChanged();
}

//--------------------------------------------------------------------------------------------------
QString DesktopToolBar::scriptName(qint32 script_id) const
{
    if (!tools_menu_)
        return QString();

    const QList<QAction*> actions = tools_menu_->findChildren<QAction*>();
    for (QAction* action : actions)
    {
        if (action->property("is_script").toBool() && action->data().toInt() == script_id)
            return action->text();
    }

    return QString();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::startRecording(bool enable)
{
    LOG(INFO) << "[ACTION] Start recording:" << enable;

    if (enable)
    {
        ui->action_start_recording->setIcon(QIcon(":/img/stop.svg"));
        ui->action_start_recording->setText(tr("Stop recording"));
    }
    else
    {
        ui->action_start_recording->setIcon(QIcon(":/img/record.svg"));
        ui->action_start_recording->setText(tr("Start recording"));
    }

    is_recording_started_ = enable;
    emit sig_recordingStateChanged(enable);
}

//--------------------------------------------------------------------------------------------------
// static
QString DesktopToolBar::qualityName(quint32 quality)
{
    switch (quality)
    {
        case kAutoQuality: return tr("Automatic (adapt to network)");
        case kLowQuality: return tr("Low");
        case kMediumQuality: return tr("Medium");
        case kHighQuality: return tr("High");
        case VideoQuality::kUltra: return tr("Ultra HD");
        case VideoQuality::kNative: return tr("Native color (4:4:4)");
        case VideoQuality::kLossless: return tr("Lossless (RGB)");
        default: return QString::number(quality);
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::setVideoQuality(quint32 quality, bool advanced)
{
    for (QAction* action : quality_group_->actions())
    {
        const quint32 preset = action->data().toUInt();
        action->setEnabled(advanced || preset <= VideoQuality::kHigh);
        action->setChecked(preset == quality);
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::setSendKeyCombinations(bool enable)
{
    ui->action_send_key_combinations->setChecked(enable);
    updateKeyCombinationsVisibility();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::setVolume(int percent)
{
    const QSignalBlocker blocker(volume_slider_);
    volume_slider_->setValue(percent);
    volume_ = volume_slider_->value();
    updateVolumeLevel();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::setHostOs(HostOs os)
{
    LOG(INFO) << "setHostOs:" << static_cast<int>(os);

    key_combinations_menu_->clear();

    for (const KeyCombination& combination : keyCombinations(os))
    {
        QAction* action = key_combinations_menu_->addAction(QString::fromLatin1(combination.text));
        action->setData(combination.keys.toCombined());
    }

    updateKeyCombinationsVisibility();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::resetFullscreenButton()
{
    LOG(INFO) << "Reset full screen button";
    ui->action_fullscreen->setChecked(false);
    showFullScreenButtons(false);
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::setTabbedMode(bool tabbed)
{
    LOG(INFO) << "setTabbedMode:" << tabbed;

    if (is_tabbed_ == tabbed)
        return;

    is_tabbed_ = tabbed;

    if (tabbed)
    {
        if (hide_timer_->isActive())
            hide_timer_->stop();

        hide();
    }
    else
    {
        // Restore the look the floating-mode constructor would have produced for the current
        // pin-state.
        bool is_pinned = ui->action_pin->isChecked();
        ui->toolbar->setVisible(is_pinned);
        ui->frame->setVisible(!is_pinned);
        show();

        if (!is_pinned)
            hide_timer_->start(MilliSeconds(0));
    }
}

//--------------------------------------------------------------------------------------------------
QList<QPair<Tab::ActionRole, QList<QAction*>>> DesktopToolBar::tabActionGroups() const
{
    ui->action_start_recording->setProperty(Tab::kMenuOnlyProperty, true);
    ui->action_statistics->setProperty(Tab::kMenuOnlyProperty, true);
    ui->action_screenshot->setProperty(Tab::kMenuOnlyProperty, true);
    ui->action_autoscroll->setProperty(Tab::kMenuOnlyProperty, true);
    ui->action_send_key_combinations->setProperty(Tab::kMenuOnlyProperty, true);
    scale_menu_->menuAction()->setProperty(Tab::kMenuOnlyProperty, true);
    quality_menu_->menuAction()->setProperty(Tab::kMenuOnlyProperty, true);

    QList<QPair<Tab::ActionRole, QList<QAction*>>> groups;

    QList<QAction*> actions = QList<QAction*>(screen_actions_.cbegin(), screen_actions_.cend());
    actions.append(ui->action_switch_session);
    actions.append(ui->action_power_control);
    actions.append(ui->action_tools);
    actions.append(ui->action_volume);
    actions.append(ui->action_key_combinations);
    actions.append(ui->action_cad);
    actions.append(ui->action_paste_clipboard_as_keystrokes);

    groups.append({ Tab::ActionRole::ACTION, actions});
    groups.append({ Tab::ActionRole::VIEW,
    {
        ui->action_fullscreen, scale_menu_->menuAction(), quality_menu_->menuAction(),
        ui->action_autoscroll, ui->action_send_key_combinations,
    }});
    groups.append({ Tab::ActionRole::ACTION,
    {
        ui->action_terminal, ui->action_file_transfer, ui->action_text_chat, ui->action_task_manager,
        ui->action_system_info
    }});
    groups.append({ Tab::ActionRole::FILE,
    {
        ui->action_start_recording, ui->action_screenshot, ui->action_statistics
    }});

    return groups;
}

//--------------------------------------------------------------------------------------------------
QVariantMap DesktopToolBar::saveState() const
{
    QVariantMap state;
    state.insert(kScaleKey, scale_);
    state.insert(kPixelPerfectKey, pixelPerfect());
    state.insert(kAutoScrollKey, ui->action_autoscroll->isChecked());
    state.insert(kPinnedKey, ui->action_pin->isChecked());
    state.insert(kWaitForHostKey, wait_for_host_);
    return state;
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::restoreState(const QVariantMap& state)
{
    if (state.isEmpty())
        return;

    const qint64 scale = state.value(kScaleKey, -1).toLongLong();
    scale_ = isValidScale(scale) ? scale : -1;
    pixel_perfect_->setChecked(state.value(kPixelPerfectKey, false).toBool());
    ui->action_autoscroll->setChecked(state.value(kAutoScrollKey, true).toBool());
    wait_for_host_ = state.value(kWaitForHostKey, true).toBool();

    const bool pinned = state.value(kPinnedKey, false).toBool();
    ui->action_pin->setChecked(pinned);
    ui->toolbar->setVisible(pinned);
    ui->frame->setVisible(!pinned);
    if (pinned)
    {
        if (hide_timer_->isActive())
            hide_timer_->stop();
    }
    else if (!hide_timer_->isActive())
    {
        hide_timer_->start(MilliSeconds(0));
    }

    if (scale_menu_)
        updateScaleMenu();
}

//--------------------------------------------------------------------------------------------------
bool DesktopToolBar::pixelPerfect() const
{
    return pixel_perfect_->isChecked();
}

//--------------------------------------------------------------------------------------------------
bool DesktopToolBar::autoScrolling() const
{
    return ui->action_autoscroll->isChecked();
}

//--------------------------------------------------------------------------------------------------
bool DesktopToolBar::isPanelHidden() const
{
    return is_tabbed_ || ui->toolbar->isHidden();
}

//--------------------------------------------------------------------------------------------------
bool DesktopToolBar::isPanelPinned() const
{
    return ui->action_pin->isChecked();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::enterEvent(QEnterEvent* /* event */)
{
    if (is_tabbed_)
        return;

    leaved_ = false;

    if (hide_timer_->isActive())
        hide_timer_->stop();

    if (allow_hide_)
    {
        if (ui->toolbar->isHidden())
        {
            ui->toolbar->show();
            ui->frame->hide();

            emit sig_showHidePanel();
        }
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::leaveEvent(QEvent* /* event */)
{
    if (is_tabbed_)
        return;

    leaved_ = true;

    if (allow_hide_)
        delayedHide();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onHideTimer()
{
    hide_timer_->stop();

    ui->toolbar->hide();
    ui->frame->show();

    emit sig_showHidePanel();
    adjustSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onFullscreenButton(bool checked)
{
    LOG(INFO) << "[ACTION] Full screen button clicked:" << checked;
    showFullScreenButtons(checked);
    emit sig_switchToFullscreen(checked);
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onAutosizeButton()
{
    LOG(INFO) << "[ACTION] Autosize button clicked";

    if (ui->action_fullscreen->isChecked())
    {
        ui->action_fullscreen->setChecked(false);
        showFullScreenButtons(false);
    }

    emit sig_switchToAutosize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onCtrlAltDel()
{
    LOG(INFO) << "[ACTION] Ctrl+Alt+Del button clicked";
    emit sig_keyCombination(Qt::ControlModifier | Qt::AltModifier | Qt::Key_Delete);
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onPowerControl(QAction* action)
{
    if (action == ui->action_shutdown)
    {
        LOG(INFO) << "[ACTION] Shutdown";
        int ret = MsgBox::question(
            this, tr("Are you sure you want to shutdown the remote computer?"));
        if (ret == MsgBox::Yes)
        {
            LOG(INFO) << "[ACTION] Shutdown accepted by user";
            emit sig_powerControl(proto::power::Control::ACTION_SHUTDOWN, false);
        }
        else
        {
            LOG(INFO) << "[ACTION] Shutdown rejected by user";
        }
    }
    else if (action == ui->action_reboot)
    {
        LOG(INFO) << "[ACTION] Reboot";
        AutoQPointer<MsgBox> message_box(new MsgBox(MsgBox::Question,
            tr("Confirmation"),
            tr("Are you sure you want to reboot the remote computer?"),
            MsgBox::Yes | MsgBox::No,
            this));

        QCheckBox* wait_checkbox = nullptr;
        if (wait_for_host_enabled_)
        {
            wait_checkbox = new QCheckBox(message_box);
            wait_checkbox->setText(tr("Wait for host"));
            wait_checkbox->setChecked(wait_for_host_);
            message_box->setCheckBox(wait_checkbox);
        }

        if (message_box->exec() == MsgBox::Yes)
        {
            if (wait_checkbox)
                wait_for_host_ = wait_checkbox->isChecked();

            const bool wait = wait_for_host_enabled_ && wait_for_host_;

            LOG(INFO) << "[ACTION] Reboot accepted by user (wait=" << wait << ")";
            emit sig_powerControl(proto::power::Control::ACTION_REBOOT, wait);
        }
        else
        {
            LOG(INFO) << "[ACTION] Reboot rejected by user";
        }
    }
    else if (action == ui->action_reboot_safe_mode)
    {
        LOG(INFO) << "[ACTION] Reboot (safe mode)";
        AutoQPointer<MsgBox> message_box(new MsgBox(MsgBox::Question,
            tr("Confirmation"),
            tr("Are you sure you want to reboot the remote computer in Safe Mode?"),
            MsgBox::Yes | MsgBox::No,
            this));

        QCheckBox* wait_checkbox = nullptr;
        if (wait_for_host_enabled_)
        {
            wait_checkbox = new QCheckBox(message_box);
            wait_checkbox->setText(tr("Wait for host"));
            wait_checkbox->setChecked(wait_for_host_);
            message_box->setCheckBox(wait_checkbox);
        }

        if (message_box->exec() == MsgBox::Yes)
        {
            if (wait_checkbox)
                wait_for_host_ = wait_checkbox->isChecked();

            const bool wait = wait_for_host_enabled_ && wait_for_host_;

            LOG(INFO) << "[ACTION] Reboot (safe mode) accepted by user (wait=" << wait << ")";
            emit sig_powerControl(proto::power::Control::ACTION_REBOOT_SAFE_MODE, wait);
        }
        else
        {
            LOG(INFO) << "[ACTION] Reboot (safe mode) rejected by user";
        }
    }
    else if (action == ui->action_logoff)
    {
        LOG(INFO) << "[ACTION] Logoff";
        int ret = MsgBox::question(
            this, tr("Are you sure you want to end the user session on the remote computer?"));
        if (ret == MsgBox::Yes)
        {
            LOG(INFO) << "[ACTION] Logoff accepted by user";
            emit sig_powerControl(proto::power::Control::ACTION_LOGOFF, false);
        }
        else
        {
            LOG(INFO) << "[ACTION] Logoff rejected by user";
        }
    }
    else if (action == ui->action_lock)
    {
        LOG(INFO) << "[ACTION] Lock";
        int ret = MsgBox::question(
            this, tr("Are you sure you want to lock the user session on the remote computer?"));
        if (ret == MsgBox::Yes)
        {
            LOG(INFO) << "[ACTION] Lock accepted by user";
            emit sig_powerControl(proto::power::Control::ACTION_LOCK, false);
        }
        else
        {
            LOG(INFO) << "[ACTION] Lock rejected by user";
        }
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onChangeResolutionAction(QAction* action)
{
    QSize resolution = action->data().toSize();

    if (resolution == current_resolution_)
    {
        LOG(INFO) << "Resolution not changed:" << resolution;
        return;
    }

    LOG(INFO) << "[ACTION] Resolution selected:" << resolution;

    proto::screen::Screen screen;
    screen.set_id(current_screen_id_);
    screen.mutable_resolution()->set_width(resolution.width());
    screen.mutable_resolution()->set_height(resolution.height());

    emit sig_screenSelected(screen);
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onChangeScreenAction(QAction* action)
{
    const proto::screen::Screen& screen = static_cast<SelectScreenAction*>(action)->screen();
    LOG(INFO) << "[ACTION] Screen selected (id=" << screen.id() << "title=" << screen.title() << ")";
    emit sig_screenSelected(screen);
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onSwitchSessionAction(QAction* action)
{
    LOG(INFO) << "[ACTION] Switch session action:" << action;
    emit sig_switchSession(action->data().toUInt());
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onKeyCombinationAction(QAction* action)
{
    LOG(INFO) << "[ACTION] Key combination:" << action->text();
    emit sig_keyCombination(QKeyCombination::fromCombined(action->data().toInt()));
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onVolumeMenuShow()
{
    // The widget is new each time the menu opens, because the native menu of macOS removes it from
    // QMenu.
    volume_menu_->clear();

    // A click on the margins of the slider must not get to the menu, because it closes the menu.
    QWidget* volume_widget = new QWidget(volume_menu_);
    volume_widget->setAttribute(Qt::WA_NoMousePropagation);

    // In the native menu of macOS, the widget has its own window. If this window becomes active,
    // the menu closes.
    volume_widget->setAttribute(Qt::WA_ShowWithoutActivating);

    volume_slider_ = new QSlider(Qt::Horizontal, volume_widget);
    volume_slider_->setRange(0, 100);
    volume_slider_->setMinimumWidth(200);
    volume_slider_->setValue(volume_);

    volume_label_ = new QLabel(volume_widget);
    volume_label_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    volume_label_->setMinimumWidth(volume_label_->fontMetrics().horizontalAdvance("100%"));

    QHBoxLayout* layout = new QHBoxLayout(volume_widget);
    layout->addWidget(volume_slider_);
    layout->addWidget(volume_label_);

    QWidgetAction* volume_action = new QWidgetAction(volume_menu_);
    volume_action->setDefaultWidget(volume_widget);
    volume_menu_->addAction(volume_action);

    updateVolumeLevel();

    connect(volume_slider_, &QSlider::valueChanged, this, &DesktopToolBar::onVolumeChanged);
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onVolumeChanged(int percent)
{
    volume_ = percent;
    updateVolumeLevel();
    emit sig_volumeChanged(percent);
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onMenuShow()
{
    allow_hide_ = false;
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::onMenuHide()
{
    allow_hide_ = true;

    QTimer::singleShot(MilliSeconds(500), this, [this]()
    {
        if (!allow_hide_)
            return;

        if (!rect().contains(mapFromGlobal(QCursor::pos())))
            leaved_ = true;

        if (leaved_)
            delayedHide();
    });
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::createAdditionalMenu()
{
    LOG(INFO) << "Create additional menu";

    // Create a menu and add actions to it.
    additional_menu_ = new QMenu(this);

    scale_group_ = new QActionGroup(additional_menu_);
    scale_group_->addAction(ui->action_scale100);
    scale_group_->addAction(ui->action_scale90);
    scale_group_->addAction(ui->action_scale80);
    scale_group_->addAction(ui->action_scale70);
    scale_group_->addAction(ui->action_scale60);
    scale_group_->addAction(ui->action_scale50);

    scale_menu_ = additional_menu_->addMenu(tr("Scale"));
    scale_menu_->addAction(ui->action_fit_window);
    pixel_perfect_ = scale_menu_->addAction(tr("1:1 pixels"));
    pixel_perfect_->setCheckable(true);
    scale_menu_->addSeparator();
    scale_menu_->addActions(scale_group_->actions());

    updateScaleMenu();

    createQualityMenu();
    additional_menu_->addAction(ui->action_autoscroll);
    additional_menu_->addSeparator();
    additional_menu_->addAction(ui->action_send_key_combinations);
    additional_menu_->addSeparator();
    additional_menu_->addAction(ui->action_screenshot);
    additional_menu_->addAction(ui->action_start_recording);
    additional_menu_->addSeparator();
    additional_menu_->addAction(ui->action_statistics);

    // Set the menu for the button on the toolbar.
    ui->action_menu->setMenu(additional_menu_);

    QToolButton* button = qobject_cast<QToolButton*>(ui->toolbar->widgetForAction(ui->action_menu));
    button->setPopupMode(QToolButton::InstantPopup);

    connect(ui->action_paste_clipboard_as_keystrokes, &QAction::triggered,
            this, &DesktopToolBar::sig_pasteAsKeystrokes);

    connect(scale_group_, &QActionGroup::triggered, this, [this](QAction* action)
    {
        if (action == ui->action_scale100)
            scale_ = 100;
        else if (action == ui->action_scale90)
            scale_ = 90;
        else if (action == ui->action_scale80)
            scale_ = 80;
        else if (action == ui->action_scale70)
            scale_ = 70;
        else if (action == ui->action_scale60)
            scale_ = 60;
        else if (action == ui->action_scale50)
            scale_ = 50;
        else
            return;

        LOG(INFO) << "[ACTION] Scale changed:" << scale_;

        emit sig_scaleChanged();
    });

    connect(pixel_perfect_, &QAction::triggered, this, [this]()
    {
        // Keep the user's fit/manual setting so turning 1:1 off restores the previous view.
        updateScaleMenu();
        emit sig_scaleChanged();
    });

    connect(ui->action_fit_window, &QAction::triggered, this, [this](bool checked)
    {
        pixel_perfect_->setChecked(false);
        if (checked)
        {
            scale_ = -1;
        }
        else
        {
            if (ui->action_scale90->isChecked())
                scale_ = 90;
            else if (ui->action_scale80->isChecked())
                scale_ = 80;
            else if (ui->action_scale70->isChecked())
                scale_ = 70;
            else if (ui->action_scale60->isChecked())
                scale_ = 60;
            else if (ui->action_scale50->isChecked())
                scale_ = 50;
            else
                scale_ = 100;
        }

        LOG(INFO) << "[ACTION] Fit window changed (checked=" << checked << "scale=" << scale_ << ")";

        updateScaleMenu();
        emit sig_scaleChanged();
    });

    connect(ui->action_screenshot, &QAction::triggered, this, [this]()
    {
        LOG(INFO) << "[ACTION] Take screenshot";
        emit sig_takeScreenshot();
    });
    connect(additional_menu_, &QMenu::aboutToShow, this, &DesktopToolBar::onMenuShow);
    connect(additional_menu_, &QMenu::aboutToHide, this, &DesktopToolBar::onMenuHide);

    connect(ui->action_start_recording, &QAction::triggered, this, [this]()
    {
        startRecording(!is_recording_started_);
    });
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::createQualityMenu()
{
    quality_menu_ = additional_menu_->addMenu(tr("Image quality"));
    quality_group_ = new QActionGroup(quality_menu_);

    for (quint32 quality : { kAutoQuality, VideoQuality::kLossless, VideoQuality::kNative,
                             VideoQuality::kUltra, kHighQuality, kMediumQuality, kLowQuality })
    {
        QAction* action = quality_menu_->addAction(qualityName(quality));
        action->setCheckable(true);
        action->setEnabled(quality <= VideoQuality::kHigh);
        action->setData(quality);
        quality_group_->addAction(action);
    }

    connect(quality_group_, &QActionGroup::triggered, this, [this](QAction* action)
    {
        emit sig_qualityChanged(action->data().toUInt());
    });
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::createVolumeMenu()
{
    volume_menu_ = new QMenu(this);
    onVolumeMenuShow();

    ui->action_volume->setMenu(volume_menu_);

    QToolButton* button = qobject_cast<QToolButton*>(ui->toolbar->widgetForAction(ui->action_volume));
    button->setPopupMode(QToolButton::InstantPopup);

    connect(volume_menu_, &QMenu::aboutToShow, this, &DesktopToolBar::onVolumeMenuShow);
    connect(volume_menu_, &QMenu::aboutToShow, this, &DesktopToolBar::onMenuShow);
    connect(volume_menu_, &QMenu::aboutToHide, this, &DesktopToolBar::onMenuHide);
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::showFullScreenButtons(bool show)
{
    LOG(INFO) << "Show full screen buttons:" << show;

    ui->action_minimize->setVisible(show);
    ui->action_minimize->setEnabled(show);

    ui->action_close->setVisible(show);
    ui->action_close->setEnabled(show);

    QList<QAction*> actions = ui->toolbar->actions();

    for (auto it = actions.crbegin(); it != actions.crend(); ++it)
    {
        QAction* action = *it;

        if (action->isSeparator())
        {
            action->setVisible(show);
            break;
        }
    }

    updateSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::updateScaleMenu()
{
    if (pixelPerfect())
    {
        ui->action_autoscroll->setEnabled(true);
        ui->action_fit_window->setChecked(false);
        scale_group_->setEnabled(false);
    }
    else if (scale_ == -1)
    {
        ui->action_autoscroll->setEnabled(false);
        ui->action_fit_window->setChecked(true);
        scale_group_->setEnabled(false);
    }
    else
    {
        ui->action_autoscroll->setEnabled(true);
        ui->action_fit_window->setChecked(false);
        scale_group_->setEnabled(true);

        if (scale_ == 90)
            ui->action_scale90->setChecked(true);
        else if (scale_ == 80)
            ui->action_scale80->setChecked(true);
        else if (scale_ == 70)
            ui->action_scale70->setChecked(true);
        else if (scale_ == 60)
            ui->action_scale60->setChecked(true);
        else if (scale_ == 50)
            ui->action_scale50->setChecked(true);
        else
        {
            ui->action_scale100->setChecked(true);
            scale_ = 100;
        }
    }
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::updateSize()
{
    ui->toolbar->adjustSize();
    adjustSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::updateKeyCombinationsVisibility()
{
    const bool visible =
        !key_combinations_menu_->isEmpty() && !ui->action_send_key_combinations->isChecked();

    ui->action_key_combinations->setVisible(visible);
    ui->action_key_combinations->setEnabled(visible);
    updateSize();
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::updateVolumeLevel()
{
    int level = 3;

    if (volume_ == 0)
        level = 0;
    else if (volume_ <= 33)
        level = 1;
    else if (volume_ <= 66)
        level = 2;

    ui->action_volume->setIcon(QIcon(QString(":/img/speaker-%1.svg").arg(level)));
    volume_label_->setText(QString("%1%").arg(volume_));
}

//--------------------------------------------------------------------------------------------------
void DesktopToolBar::delayedHide()
{
    if (!ui->action_pin->isChecked() && !hide_timer_->isActive())
        hide_timer_->start(Seconds(1));
}

//--------------------------------------------------------------------------------------------------
QString DesktopToolBar::formatSessionText(int index, const QString& user_name, bool is_console) const
{
    QString text = user_name.isEmpty() ?
        tr("Session %1").arg(index + 1) : tr("Session %1 (%2)").arg(index + 1).arg(user_name);

    if (is_console)
        text.append("*");

    return text;
}
