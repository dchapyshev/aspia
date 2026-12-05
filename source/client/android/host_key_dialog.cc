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


#include "client/android/host_key_dialog.h"

#include "base/logging.h"
#include "client/storage/host_key_store.h"
#include "common/android/message_dialog.h"

//--------------------------------------------------------------------------------------------------
// static
bool HostKeyDialog::replace(QWidget* parent, const HostConfig& host)
{
    const QString name = host.name().isEmpty() ? host.address() : host.name();
    const QString text = tr("Host %1 presented a different key. If it was not reinstalled, someone "
                            "may be intercepting the connection.").arg(name);

    if (!MessageDialog::confirm(parent, tr("Host key changed"), text, tr("Replace")))
    {
        LOG(INFO) << "[ACTION] Replacing the host key rejected";
        return false;
    }

    LOG(INFO) << "[ACTION] Replacing the host key";

    if (!HostKeyStore().remove(host))
    {
        MessageDialog::info(parent, tr("Error"), tr("Failed to replace the key of the host."));
        return false;
    }

    return true;
}
