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

#include "host/android/update_settings_widget.h"

#include <QUrl>
#include <QVBoxLayout>

#include "base/build_config.h"
#include "base/logging.h"
#include "common/android/button.h"
#include "common/android/combo_box.h"
#include "common/android/label.h"
#include "common/android/line_edit.h"
#include "common/android/message_dialog.h"
#include "host/system_settings.h"

namespace {

constexpr int kContentMargin = 16;
constexpr int kRowSpacing = 8;

//--------------------------------------------------------------------------------------------------
bool isValidUpdateServer(const QString& server)
{
    if (server.isEmpty())
        return true;

    QUrl url(server, QUrl::StrictMode);
    return url.isValid() && !url.host().isEmpty() &&
           (url.scheme() == "https" || url.scheme() == "http");
}

} // namespace

//--------------------------------------------------------------------------------------------------
UpdateSettingsWidget::UpdateSettingsWidget(QWidget* parent)
    : ScrollArea(parent),
      channel_(new ComboBox()),
      server_(new LineEdit())
{
    QWidget* content = new QWidget(this);

    QVBoxLayout* layout = new QVBoxLayout(content);
    layout->setContentsMargins(kContentMargin, kContentMargin, kContentMargin, kContentMargin);
    layout->setSpacing(kRowSpacing);

    channel_->setLabel(tr("Update channel"));
    channel_->addItem(tr("Stable"), kStableUpdateChannel);
    channel_->addItem(tr("Beta"), kBetaUpdateChannel);
    channel_->addItem(tr("Alpha"), kAlphaUpdateChannel);

    server_->setLabel(tr("Update server"));

    Label* hint = new Label(tr("If the update server is not specified, the official one is used. "
                               "Any other server must be a mirror of the official updates."),
                            Label::Role::CAPTION);
    hint->setWordWrap(true);

    Button* check = new Button(tr("Check for updates"), Button::Role::FILLED);

    layout->addWidget(channel_);
    layout->addWidget(server_);
    layout->addWidget(hint);
    layout->addWidget(check);
    layout->addStretch(1);

    setWidget(content);

    connect(check, &Button::clicked, this, [this]()
    {
        if (writeSettings())
            emit sig_checkRequested();
    });
}

//--------------------------------------------------------------------------------------------------
UpdateSettingsWidget::~UpdateSettingsWidget() = default;

//--------------------------------------------------------------------------------------------------
void UpdateSettingsWidget::load()
{
    SystemSettings settings;

    channel_->setCurrentIndex(qMax(0, channel_->findData(settings.updateChannel())));
    server_->setText(settings.updateServer());
}

//--------------------------------------------------------------------------------------------------
void UpdateSettingsWidget::save()
{
    if (writeSettings())
        emit sig_saved();
}

//--------------------------------------------------------------------------------------------------
bool UpdateSettingsWidget::writeSettings()
{
    const QString server = server_->text().trimmed();
    if (!isValidUpdateServer(server))
    {
        LOG(ERROR) << "Invalid update server:" << server;
        MessageDialog::info(this, tr("Error"), tr("An invalid update server address was entered."));
        return false;
    }

    const QString channel = channel_->currentData().toString();

    SystemSettings settings;
    const bool channel_changed = settings.updateChannel() != channel;

    settings.setUpdateChannel(channel);
    settings.setUpdateServer(server);
    settings.sync();

    if (channel_changed)
        emit sig_channelChanged();

    return true;
}
