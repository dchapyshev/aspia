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

#ifndef CLIENT_APPLICATION_H
#define CLIENT_APPLICATION_H

#include "common/gui_application.h"

class Application final : public GuiApplication
{
    Q_OBJECT

public:
    enum class Mode { STATIONARY, STANDALONE_ROUTER, STANDALONE_DIRECT };
    Q_ENUM(Mode)

    Application(int& argc, char* argv[]);
    virtual ~Application() final;

    static Application* instance();
    static Mode mode();

#if defined(Q_OS_ANDROID)
    static void restart();
#endif // defined(Q_OS_ANDROID)

    bool isMigrationFailed() const { return migration_failed_; }
    void loadSettings(Mode mode);

public slots:
    void activateWindow();

signals:
    void sig_windowActivated();

private:
    bool migration_failed_ = false;

    Q_DISABLE_COPY_MOVE(Application)
};

#endif // CLIENT_APPLICATION_H
