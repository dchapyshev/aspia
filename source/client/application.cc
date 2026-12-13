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

#include "client/application.h"

#include <QIcon>
#include <QLocale>
#include <QUuid>

#include "version.h"
#include "base/build_config.h"
#include "base/logging.h"
#include "client/storage/database.h"
#include "client/storage/database_migration.h"
#include "client/storage/instance_settings.h"
#include "client/storage/user_settings.h"
#include "client/workers/router_worker.h"
#include "client/workers/sync_worker.h"

#if !defined(Q_OS_ANDROID)
#include "client/mcp/mcp_worker.h"
#include "client/workers/update_worker.h"
#endif // !defined(Q_OS_ANDROID)

namespace {

const char kActivateWindow[] = "activate_window";
const char kDirectInstanceId[] = "direct";

Application::Mode g_mode = Application::Mode::STATIONARY;

} // namespace

//--------------------------------------------------------------------------------------------------
Application::Application(int& argc, char* argv[])
    : GuiApplication(argc, argv)
{
    LOG(INFO) << "Ctor";

    setOrganizationName("Aspia");
    setApplicationName("Client");
    setApplicationVersion(ASPIA_VERSION_STRING);
#if !defined(Q_OS_MACOS)
    setWindowIcon(QIcon(":/img/aspia.ico"));
#endif // !defined(Q_OS_MACOS)

    connect(this, &Application::sig_messageReceived, this, [this](const QByteArray& message)
    {
        if (message.startsWith(kActivateWindow))
        {
            emit sig_windowActivated();
        }
        else
        {
            LOG(ERROR) << "Unhandled message";
        }
    });

    UserSettings settings;

    QString locale = resolveLocale(QLocale::system().bcp47Name());

#if !defined(Q_OS_ANDROID)
    locale = resolveLocale(settings.locale());
    if (locale != settings.locale())
    {
        LOG(INFO) << "Locale changed to:" << locale;
        settings.setLocale(locale);
    }
#endif // !defined(Q_OS_ANDROID)

    setLocale(locale);
    setTheme(settings.theme());

    const DatabaseMigration::Result migration = DatabaseMigration::migrate(
        DatabaseMigration::oldFilePath(), Database::directoryPath());
    if (migration == DatabaseMigration::Result::FAILED)
    {
        LOG(ERROR) << "Unable to migrate the old address book";
        migration_failed_ = true;
        return;
    }

#if defined(Q_OS_ANDROID)
    const QList<Database::Info> list = Database::list();

    QString id = settings.lastDatabase();
    auto is_last = [&id](const Database::Info& info) { return info.id == id; };
    if (std::none_of(list.cbegin(), list.cend(), is_last))
        id = list.isEmpty() ? QString() : list.first().id;

    if (id.isEmpty())
    {
        id = QUuid::createUuid().toString(QUuid::WithoutBraces);

        if (!Database::create(id))
            LOG(ERROR) << "Unable to create the database";
    }

    LOG(INFO) << "Selected database:" << id;
    Database::select(id);
    loadSettings(Mode::STATIONARY);
#endif // defined(Q_OS_ANDROID)
}

//--------------------------------------------------------------------------------------------------
Application::~Application()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
// static
Application* Application::instance()
{
    return static_cast<Application*>(QApplication::instance());
}

//--------------------------------------------------------------------------------------------------
// static
Application::Mode Application::mode()
{
    return g_mode;
}

#if defined(Q_OS_ANDROID)
//--------------------------------------------------------------------------------------------------
// static
void Application::restart()
{
    LOG(INFO) << "Restarting the application";

    QNativeInterface::QAndroidApplication::runOnAndroidMainThread([]() -> QVariant
    {
        QJniObject context = QNativeInterface::QAndroidApplication::context();
        if (!context.isValid())
        {
            LOG(ERROR) << "No activity, the application is not restarted";
            return QVariant();
        }

        QJniObject::callStaticMethod<void>("org/aspia/client/ClientActivity", "restart",
            "(Landroid/app/Activity;)V", context.object());
        return QVariant();
    });
}
#endif // defined(Q_OS_ANDROID)

//--------------------------------------------------------------------------------------------------
void Application::loadSettings(Mode mode)
{
    g_mode = mode;

    if (mode == Mode::STANDALONE_DIRECT)
    {
        InstanceSettings::select(kDirectInstanceId);
        return;
    }

    InstanceSettings::select(Database::instance().guid());

    addWorker(std::make_unique<RouterWorker>());
    if (mode == Mode::STANDALONE_ROUTER)
        return;

    addWorker(std::make_unique<SyncWorker>());

#if !defined(Q_OS_ANDROID)
    addWorker(std::make_unique<UpdateWorker>());

    if (UserSettings().isMcpEnabled())
        addWorker(std::make_unique<McpWorker>());
#endif // !defined(Q_OS_ANDROID)
}

//--------------------------------------------------------------------------------------------------
void Application::activateWindow()
{
    sendMessage(kActivateWindow);
}
