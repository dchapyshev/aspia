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

#include "host/android/router_settings_widget.h"

#include <QVBoxLayout>

#include "base/logging.h"
#include "common/android/label.h"
#include "common/android/line_edit.h"
#include "common/android/message_dialog.h"
#include "common/android/switch.h"
#include "common/android/text_area.h"
#include "host/database.h"
#include "host/router_manager.h"

namespace {

constexpr int kContentMargin = 16;
constexpr int kRowSpacing = 8;

} // namespace

//--------------------------------------------------------------------------------------------------
RouterSettingsWidget::RouterSettingsWidget(QWidget* parent)
    : ScrollArea(parent),
      enable_(new Switch(tr("Enable the use of a router"))),
      address_(new LineEdit()),
      public_key_(new TextArea())
{
    QWidget* content = new QWidget(this);

    QVBoxLayout* layout = new QVBoxLayout(content);
    layout->setContentsMargins(kContentMargin, kContentMargin, kContentMargin, kContentMargin);
    layout->setSpacing(kRowSpacing);

    address_->setLabel(tr("Address"));

    public_key_->setLabel(tr("Public Key"));
    public_key_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);

    Label* hint = new Label(tr("A router is required to connect to a computer if there is no direct "
                               "connection (bypass NAT). Aspia does not provide a public router, but "
                               "you can install your own. You can download the router on the "
                               "<a href=\"https://aspia.org\">official website</a>."),
                            Label::Role::CAPTION);
    hint->setWordWrap(true);
    hint->setTextFormat(Qt::RichText);
    hint->setOpenExternalLinks(true);

    layout->addWidget(enable_);
    layout->addWidget(address_);
    layout->addWidget(public_key_, 1);
    layout->addWidget(hint);

    setWidget(content);

    connect(enable_, &QCheckBox::toggled, this, [this](bool checked)
    {
        address_->setEnabled(checked);
        public_key_->setEnabled(checked);
    });
}

//--------------------------------------------------------------------------------------------------
RouterSettingsWidget::~RouterSettingsWidget() = default;

//--------------------------------------------------------------------------------------------------
void RouterSettingsWidget::load()
{
    Database& db = Database::instance();
    const bool enabled = db.isRouterEnabled();

    enable_->setChecked(enabled);
    address_->setText(db.routerAddress().toString());
    address_->setEnabled(enabled);
    public_key_->setText(QString::fromUtf8(db.routerPublicKey().toHex()));
    public_key_->setEnabled(enabled);
}

//--------------------------------------------------------------------------------------------------
void RouterSettingsWidget::save()
{
    Database& db = Database::instance();

    if (!enable_->isChecked())
    {
        db.setRouterEnabled(false);
        emit sig_saved();
        return;
    }

    const Address address =
        Address::fromString(address_->text().trimmed(), kDefaultRouterHostTcpPort);
    if (!address.isValid())
    {
        LOG(ERROR) << "Invalid router address:" << address_->text().trimmed();
        MessageDialog::info(this, tr("Error"), tr("Incorrect router address entered."));
        return;
    }

    const QByteArray public_key = QByteArray::fromHex(public_key_->text().trimmed().toUtf8());
    if (!RouterManager::isValidPublicKey(public_key))
    {
        LOG(ERROR) << "Invalid router public key of" << public_key.size() << "bytes";
        MessageDialog::info(this, tr("Error"), tr("Incorrect router public key entered."));
        return;
    }

    db.setRouterEnabled(true);
    db.setRouterAddress(address);
    db.setRouterPublicKey(public_key);
    emit sig_saved();
}
