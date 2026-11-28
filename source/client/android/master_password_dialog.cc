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

#include "client/android/master_password_dialog.h"

#include <QVBoxLayout>

#include "base/crypto/secure_string.h"
#include "client/storage/master_password.h"
#include "common/android/button.h"
#include "common/android/controls.h"
#include "common/android/label.h"
#include "common/android/line_edit.h"

//--------------------------------------------------------------------------------------------------
MasterPasswordDialog::MasterPasswordDialog(QWidget* parent)
    : Dialog(parent),
      edit_password_(new LineEdit(this)),
      label_error_(new Label(QString(), Label::Role::CAPTION, this))
{
    setBlurBehind(true);
    setTitle(tr("Unlock"));
    setText(tr("Enter the master password."));

    edit_password_->setLabel(tr("Password"));
    edit_password_->setEchoMode(QLineEdit::Password);

    // A fixed hex keeps the error color readable on both light and dark cards and survives the
    // palette reset that the caption role applies on theme changes.
    label_error_->setStyleSheet(QString("color: %1;").arg(Controls::errorColor().name()));
    label_error_->setWordWrap(true);
    label_error_->setVisible(false);

    QVBoxLayout* content = contentLayout();
    content->addWidget(label_error_);
    content->addWidget(edit_password_);

    Button* cancel = addButton(tr("Cancel"), Button::Role::TEXT);
    Button* accept = addButton(tr("OK"), Button::Role::FILLED);

    connect(cancel, &Button::clicked, this, &MasterPasswordDialog::reject);
    connect(accept, &Button::clicked, this, &MasterPasswordDialog::onAccept);

    edit_password_->setFocus();
}

//--------------------------------------------------------------------------------------------------
MasterPasswordDialog::~MasterPasswordDialog() = default;

//--------------------------------------------------------------------------------------------------
void MasterPasswordDialog::onAccept()
{
    switch (MasterPassword::unlock(SecureString(edit_password_->text())))
    {
        case MasterPassword::Result::SUCCESS:
            break;

        case MasterPassword::Result::INVALID_PASSWORD:
            showError(tr("Invalid master password."));
            edit_password_->setFocus();
            edit_password_->selectAll();
            return;

        default:
            showError(tr("Unable to unlock the database."));
            return;
    }

    accept();
}

//--------------------------------------------------------------------------------------------------
void MasterPasswordDialog::showError(const QString& message)
{
    label_error_->setText(message);
    label_error_->setVisible(true);
}
