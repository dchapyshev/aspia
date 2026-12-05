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

#include "client/android/update_settings_widget.h"

#include <QUrl>
#include <QVBoxLayout>

#include "base/build_config.h"
#include "base/logging.h"
#include "base/update/update_signatures.h"
#include "client/storage/system_settings.h"
#include "client/storage/user_settings.h"
#include "common/android/button.h"
#include "common/android/combo_box.h"
#include "common/android/label.h"
#include "common/android/line_edit.h"
#include "common/android/message_dialog.h"
#include "common/android/switch.h"
#include "common/android/text_area.h"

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

//--------------------------------------------------------------------------------------------------
bool isValidUpdatePublicKey(const QByteArray& hex)
{
    const QByteArray public_key = QByteArray::fromHex(hex);
    return public_key.toHex() == hex && UpdateSignatures::isValidPublicKey(public_key);
}

} // namespace

//--------------------------------------------------------------------------------------------------
UpdateSettingsWidget::UpdateSettingsWidget(QWidget* parent)
    : ScrollArea(parent),
      check_on_startup_(new Switch(tr("Check for updates on startup"))),
      channel_(new ComboBox()),
      server_(new LineEdit()),
      public_key_(new TextArea())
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

    public_key_->setLabel(tr("Public key"));
    public_key_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);

    Label* hint = new Label(tr("If the update server is not specified, the default one is used. "
                               "If the public key is not specified, the built-in one is used."),
                            Label::Role::CAPTION);
    hint->setWordWrap(true);

    Button* check = new Button(tr("Check for updates"), Button::Role::FILLED);

    layout->addWidget(check_on_startup_);
    layout->addWidget(channel_);
    layout->addWidget(server_);
    layout->addWidget(public_key_, 1);
    layout->addWidget(hint);
    layout->addWidget(check);

    setWidget(content);

    connect(server_, &QLineEdit::textChanged, this, [this]()
    {
        public_key_->setEnabled(!server_->text().trimmed().isEmpty());
    });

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
    UserSettings user_settings;

    check_on_startup_->setChecked(user_settings.isCheckUpdatesEnabled());
    channel_->setCurrentIndex(qMax(0, channel_->findData(user_settings.updateChannel())));

    SystemSettings settings;

    server_->setText(settings.updateServer());
    public_key_->setText(QString::fromLatin1(settings.updatePublicKey().toHex()));
    public_key_->setEnabled(!settings.updateServer().isEmpty());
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

    const QByteArray public_key =
        server.isEmpty() ? QByteArray() : public_key_->text().simplified().remove(' ').toLower().toLatin1();
    if (!public_key.isEmpty() && !isValidUpdatePublicKey(public_key))
    {
        LOG(ERROR) << "Invalid update public key of" << public_key.size() << "characters";
        MessageDialog::info(this, tr("Error"), tr("An invalid public key was entered."));
        return false;
    }

    SystemSettings settings;
    settings.setUpdateServer(server);
    settings.setUpdatePublicKey(QByteArray::fromHex(public_key));

    if (!settings.sync())
    {
        LOG(ERROR) << "Unable to save the update server";
        MessageDialog::info(this, tr("Error"), tr("Failed to save the update server."));
        return false;
    }

    UserSettings user_settings;
    user_settings.setCheckUpdatesEnabled(check_on_startup_->isChecked());
    user_settings.setUpdateChannel(channel_->currentData().toString());
    return true;
}
