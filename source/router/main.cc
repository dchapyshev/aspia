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

#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QSysInfo>
#include <QStandardPaths>

#include "version.h"
#include "base/build_config.h"
#include "base/logging.h"
#include "base/service_controller.h"
#include "base/crypto/mlkem_key_pair.h"
#include "base/crypto/password_generator.h"
#include "base/crypto/random.h"
#include "base/crypto/secure_byte_array.h"
#include "base/crypto/secure_string.h"
#include "base/files/base_paths.h"
#include "base/files/file_util.h"
#include "base/peer/router_user.h"
#include "base/threading/asio_event_dispatcher.h"
#include "base/update/console_updater.h"
#include "proto/router_constants.h"
#include "router/migration_utils.h"
#include "router/service.h"
#include "router/settings.h"
#include "router/storage/user_store.h"
#include "router/workers/client_worker.h"
#include "router/workers/email_worker.h"
#include "router/workers/host_worker.h"
#include "router/workers/relay_worker.h"
#include "router/workers/stun_worker.h"
#include "router/workers/update_worker.h"

namespace {

//--------------------------------------------------------------------------------------------------
int startService(QTextStream& out)
{
    std::unique_ptr<ServiceController> controller = ServiceController::open(Service::kName);
    if (!controller)
    {
        out << "Failed to access the service. Not enough rights or service not installed." << Qt::endl;
        return 1;
    }

    if (!controller->start())
    {
        out << "Failed to start the service." << Qt::endl;
        return 1;
    }

    out << "The service started successfully." << Qt::endl;
    return 0;
}

//--------------------------------------------------------------------------------------------------
int stopService(QTextStream& out)
{
    std::unique_ptr<ServiceController> controller = ServiceController::open(Service::kName);
    if (!controller)
    {
        out << "Failed to access the service. Not enough rights or service not installed." << Qt::endl;
        return 1;
    }

    if (!controller->stop())
    {
        out << "Failed to stop the service." << Qt::endl;
        return 1;
    }

    out << "The service has stopped successfully." << Qt::endl;
    return 0;
}

//--------------------------------------------------------------------------------------------------
int installService(QTextStream& out)
{
    // The service is never installed without a configuration. On a clean system there is none yet,
    // so this is a no-op (the package install must not fail); the user creates the configuration
    // first and runs --install afterwards. On an upgrade the existing configuration is present, so
    // the service is reinstalled and its parameters refreshed. A configuration that needs a
    // migration counts as present too: the service migrates it when it starts.
    Settings settings;
    if (settings.hasError())
    {
        out << "Configuration exists but cannot be read (corrupt or access denied). "
               "Fix it before installing the service." << Qt::endl;
        return 1;
    }

    if (settings.isEmpty() && !isMigrationNeeded())
    {
        out << "Configuration does not exist; the service was not installed. Create it with "
               "--create-config, then run --install." << Qt::endl;
        return 0;
    }

    std::unique_ptr<ServiceController> controller = ServiceController::install(
        Service::kName, Service::kDisplayName, QCoreApplication::applicationFilePath());
    if (!controller)
    {
        out << "Failed to install the service." << Qt::endl;
        return 1;
    }

    controller->setDescription(Service::kDescription);

#if defined(Q_OS_WINDOWS)
    // Start only after the network stack is up.
    controller->setDependencies({ "RpcSs", "Tcpip", "NDIS", "AFD" });
#endif

    // Run the service under its low-privilege account with access only to the directories it needs
    // (config files, database, logs).
    QStringList paths = { BasePaths::appConfigDir(), BasePaths::appDataDir() };
#if defined(Q_OS_LINUX)
    paths.append(loggingDirectory());
#endif

    const QString account = ServiceController::lowPrivilegeAccount(Service::kName);
    if (!account.isEmpty() && !controller->setAccount(account, QString(), paths))
    {
        out << "Warning: failed to reduce service privileges. The service runs under the default "
               "system account." << Qt::endl;
    }

    out << "The service has been successfully installed." << Qt::endl;
    return 0;
}

//--------------------------------------------------------------------------------------------------
int removeService(QTextStream& out)
{
    if (ServiceController::isRunning(Service::kName))
        stopService(out);

    if (!ServiceController::remove(Service::kName))
    {
        out << "Failed to remove the service." << Qt::endl;
        return 1;
    }

    out << "The service was successfully deleted." << Qt::endl;
    return 0;
}

//--------------------------------------------------------------------------------------------------
bool generateMlkemKeys(SecureByteArray* seed, QByteArray* public_key)
{
    MlkemKeyPair key_pair = MlkemKeyPair::create();
    if (!key_pair.isValid())
    {
        std::cout << "Failed to generate ML-KEM keys" << std::endl;
        return false;
    }

    *seed = key_pair.seed();
    *public_key = key_pair.publicKey();

    if (seed->isEmpty() || public_key->isEmpty())
    {
        std::cout << "Empty ML-KEM keys generated";
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
int generateAndPrintKeys(QTextStream& out)
{
    SecureByteArray seed;
    QByteArray public_key;

    if (!generateMlkemKeys(&seed, &public_key))
        return 1;

    out << "Seed: " << seed.toByteArray().toHex() << Qt::endl;
    out << "Public key: " << public_key.toHex() << Qt::endl;
    return 0;
}

//--------------------------------------------------------------------------------------------------
int createConfig(QTextStream& out)
{
    out << "Creation of initial configuration started." << Qt::endl;

    Settings settings;
    QString settings_file_path = settings.filePath();

    out << "Settings file path: " << settings_file_path << Qt::endl;

    if (!settings.isEmpty())
    {
        out << "Settings file already exists. Continuation is impossible." << Qt::endl;
        return 1;
    }

    if (settings.hasError())
    {
        out << "Existing configuration cannot be read (corrupt or access denied). Not modifying it."
            << Qt::endl;
        return 1;
    }

    out << "Settings file does not exist yet." << Qt::endl;

    QString public_key_dir = QFileInfo(settings_file_path).absolutePath();

    out << "Public key directory path: " << public_key_dir << Qt::endl;

    if (!QFileInfo::exists(public_key_dir))
    {
        out << "Public key directory does not exist. Attempt to create..." << Qt::endl;

        if (!QDir().mkpath(public_key_dir))
        {
            out << "Failed to create directory for public key" << Qt::endl;
            return 1;
        }
        else
        {
            out << "Public key directory created successfully." << Qt::endl;
        }
    }
    else
    {
        out << "Public key directory already exists." << Qt::endl;
    }

    QString host_mlkem_public_key_file = public_key_dir + "/host_mlkem.pub";
    QString relay_mlkem_public_key_file = public_key_dir + "/relay_mlkem.pub";

    out << "Host ML-KEM public key file: " << host_mlkem_public_key_file << Qt::endl;
    out << "Relay ML-KEM public key file: " << relay_mlkem_public_key_file << Qt::endl;

    if (QFileInfo::exists(host_mlkem_public_key_file))
    {
        out << "Host ML-KEM public key file already exists. Continuation is impossible." << Qt::endl;
        return 1;
    }

    if (QFileInfo::exists(relay_mlkem_public_key_file))
    {
        out << "Relay ML-KEM public key file already exists. Continuation is impossible." << Qt::endl;
        return 1;
    }

    if (QFileInfo::exists(Database::filePath()))
    {
        out << "Database already exists. Continuation is impossible." << Qt::endl;
        return 1;
    }

    Database& db = Database::instance();
    if (!db.isValid())
    {
        out << "Failed to create new database." << Qt::endl;
        return 1;
    }

    out << "Creating a user..." << Qt::endl;

    const char kUserName[] = "admin";
    const SecureString password = PasswordGenerator().result();

    RouterUser user = RouterUser::create(kUserName, password);
    if (!user.isValid())
    {
        out << "Failed to create user." << Qt::endl;
        return 1;
    }

    out << "User has been created. Adding a user to the database..." << Qt::endl;

    user.sessions = proto::router::SESSION_TYPE_ADMIN | proto::router::SESSION_TYPE_MANAGER |
                    proto::router::SESSION_TYPE_OPERATOR;
    user.flags = User::ENABLED;

    if (UserStore(db).add(user) != proto::router::kErrorOk)
    {
        out << "Failed to add user to database." << Qt::endl;
        return 1;
    }

    out << "User was successfully added to the database." << Qt::endl;
    out << "Generating encryption keys..." << Qt::endl;

    SecureByteArray host_mlkem_seed;
    QByteArray host_mlkem_public_key;
    if (!generateMlkemKeys(&host_mlkem_seed, &host_mlkem_public_key))
        return 1;

    SecureByteArray relay_mlkem_seed;
    QByteArray relay_mlkem_public_key;
    if (!generateMlkemKeys(&relay_mlkem_seed, &relay_mlkem_public_key))
        return 1;

    SecureByteArray client_mlkem_seed;
    QByteArray client_mlkem_public_key;
    if (!generateMlkemKeys(&client_mlkem_seed, &client_mlkem_public_key))
        return 1;

    out << "Private and public keys have been successfully generated." << Qt::endl;
    out << "Writing public keys to files..." << Qt::endl;

    if (!writeFile(host_mlkem_public_key_file, host_mlkem_public_key.toHex()))
    {
        out << "Failed to write public key to file: " << host_mlkem_public_key_file << Qt::endl;
        return 1;
    }

    if (!writeFile(relay_mlkem_public_key_file, relay_mlkem_public_key.toHex()))
    {
        out << "Failed to write public key to file: " << relay_mlkem_public_key_file << Qt::endl;
        return 1;
    }

    out << "Generate seed key..." << Qt::endl;
    QByteArray seed_key = Random::byteArray(64);
    if (seed_key.isEmpty())
    {
        out << "Unable to generate seed key" << Qt::endl;
        return 1;
    }

    out << "Seed key successfully generated" << Qt::endl;

    // Save the configuration file.
    settings.reset();
    settings.setHostMlkemSeed(host_mlkem_seed);
    settings.setRelayMlkemSeed(relay_mlkem_seed);
    settings.setClientMlkemSeed(client_mlkem_seed);
    settings.setSeedKey(seed_key);

    if (!settings.sync())
    {
        out << "Failed to write the configuration (check permissions on the config directory)."
            << Qt::endl;
        return 1;
    }

    out << "Configuration successfully created." << Qt::endl;
    out << "Host ML-KEM public key file: " << host_mlkem_public_key_file << Qt::endl;
    out << "Relay ML-KEM public key file: " << relay_mlkem_public_key_file << Qt::endl;
    out << Qt::endl;
    out << "==================== LOGIN CREDENTIALS ====================" << Qt::endl;
    out << "User name: " << kUserName << Qt::endl;
    out << "Password: " << password.toString() << Qt::endl;
    out << "Save the password. It is not shown again." << Qt::endl;
    out << "===========================================================" << Qt::endl;

    return 0;
}

//--------------------------------------------------------------------------------------------------
int resetOtp(QTextStream& out, const QString& user_name)
{
    if (user_name.isEmpty())
    {
        out << "User name is not specified." << Qt::endl;
        return 1;
    }

    // Database::instance() creates the file if it is missing, and an empty database is not what
    // the caller of this command asked for.
    if (!QFileInfo::exists(Database::filePath()))
    {
        out << "Database does not exist." << Qt::endl;
        return 1;
    }

    Database& db = Database::instance();
    if (!db.isValid())
    {
        out << "Failed to open the database." << Qt::endl;
        return 1;
    }

    UserStore store(db);

    RouterUser user;
    const std::string_view error_code = store.find(user_name, &user);
    if (error_code == proto::router::kErrorNotFound)
    {
        out << "User not found: " << user_name << Qt::endl;
        return 1;
    }
    else if (error_code != proto::router::kErrorOk)
    {
        out << "Failed to read the user." << Qt::endl;
        return 1;
    }

    if (store.resetOtp(user.entry_id) != proto::router::kErrorOk)
    {
        out << "Failed to reset two-factor authentication." << Qt::endl;
        return 1;
    }

    out << "Two-factor authentication for user " << user_name << " has been reset." << Qt::endl;
    out << "The next login of the user starts a new enrollment." << Qt::endl;
    out << "Restart the router service for the reset to take full effect." << Qt::endl;
    return 0;
}

//--------------------------------------------------------------------------------------------------
int runUpdate(QTextStream& out, bool install, const QString& channel)
{
    const Settings settings;
    if (settings.hasError())
    {
        out << "Configuration exists but cannot be read (corrupt or access denied). "
               "Fix it before updating." << Qt::endl;
        return 1;
    }

    ConsoleUpdater updater(settings.updateAddress(), kRouterUpdatePackage, out);

    const QString update_channel = channel.isEmpty() ? settings.updateChannel() : channel;
    return install ? updater.install(update_channel) : updater.check(update_channel);
}

} // namespace

//--------------------------------------------------------------------------------------------------
int main(int argc, char* argv[])
{
    LoggingSettings logging_settings;
#if defined(Q_OS_WINDOWS)
    // The service runs under a low-privilege account that can only write to its own directories, so
    // place the logs next to the application data instead of the system temp directory.
    logging_settings.log_dir = BasePaths::appDataDir() + "/logs";
#endif

    ScopedLogging scoped_logging(logging_settings);

    CoreApplication::setEventDispatcher(new AsioEventDispatcher());
    CoreApplication::setApplicationVersion(ASPIA_VERSION_STRING);

    CoreApplication application(argc, argv);

    QCommandLineOption install_option("install", "Install service.");
    QCommandLineOption remove_option("remove", "Remove service.");
    QCommandLineOption start_option("start", "Start service.");
    QCommandLineOption stop_option("stop", "Stop service.");
    QCommandLineOption keygen_option("keygen", "Generates an ML-KEM seed and its public key.");
    QCommandLineOption create_config_option("create-config", "Creates a configuration.");
    QCommandLineOption reset_otp_option("reset-otp",
        "Resets two-factor authentication for the specified user.", "user");
    QCommandLineOption check_update_option("check-update", "Checks for updates.");
    QCommandLineOption install_update_option("install-update", "Installs the available update.");
    QCommandLineOption channel_option("update-channel",
        "Channel the update is taken from instead of the configured one: stable, beta or alpha.", "channel");

    QCommandLineParser parser;
    parser.addOption(install_option);
    parser.addOption(remove_option);
    parser.addOption(start_option);
    parser.addOption(stop_option);
    parser.addOption(keygen_option);
    parser.addOption(create_config_option);
    parser.addOption(reset_otp_option);
    parser.addOption(check_update_option);
    parser.addOption(install_update_option);
    parser.addOption(channel_option);
    parser.addHelpOption();
    parser.addVersionOption();

    parser.process(application);

    if (parser.isSet(check_update_option) && parser.isSet(install_update_option))
    {
        QCommandLineParser::showMessageAndExit(QCommandLineParser::MessageType::Error,
            "Options --check-update and --install-update cannot be used together.\n", 1);
    }

    LOG(INFO) << "Version:" << ASPIA_VERSION_STRING << "(arch:" << QSysInfo::buildCpuArchitecture() << ")";
    LOG(INFO) << "Command line:" << CoreApplication::arguments();

    QTextStream out(stdout, QIODevice::WriteOnly);

    if (parser.isSet(keygen_option))
        return generateAndPrintKeys(out);
    else if (parser.isSet(create_config_option))
        return createConfig(out);
    else if (parser.isSet(reset_otp_option))
        return resetOtp(out, parser.value(reset_otp_option));
    else if (parser.isSet(install_option))
        return installService(out);
    else if (parser.isSet(remove_option))
        return removeService(out);
    else if (parser.isSet(start_option))
        return startService(out);
    else if (parser.isSet(stop_option))
        return stopService(out);
    else if (parser.isSet(check_update_option) || parser.isSet(install_update_option))
        return runUpdate(out, parser.isSet(install_update_option), parser.value(channel_option));

    // The workers read the configuration and touch the database as soon as they start, so any
    // pending migration must complete before them.
    if (isMigrationNeeded() && !doMigration())
    {
        LOG(ERROR) << "Configuration migration failed, the router is not started";
        return 1;
    }

    Settings::load();

    application.addWorker(std::make_unique<ClientWorker>());
    application.addWorker(std::make_unique<EmailWorker>());
    application.addWorker(std::make_unique<HostWorker>());
    application.addWorker(std::make_unique<RelayWorker>());
    application.addWorker(std::make_unique<StunWorker>());
    application.addWorker(std::make_unique<UpdateWorker>());

    return Service().exec(application);
}
