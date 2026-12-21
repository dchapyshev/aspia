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

#ifndef HOST_UI_APPLICATION_H
#define HOST_UI_APPLICATION_H

#include "common/gui_application.h"
#include "host/host_constants.h"

class Application final : public GuiApplication
{
    Q_OBJECT

public:
    Application(int& argc, char* argv[], const QString& ipc_channel_id = kHostUiChannelId);
    virtual ~Application() final;

    static Application* instance();

public slots:
    void activate(bool hidden);

signals:
    void sig_activated(bool hidden);

private:
    Q_DISABLE_COPY_MOVE(Application)
};

#endif // HOST_UI_APPLICATION_H
