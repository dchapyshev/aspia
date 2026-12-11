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

#include "host/workers/update_worker.h"

#include <ctime>

#include "base/build_config.h"
#include "base/logging.h"
#include "base/version_constants.h"
#include "base/net/http_file_downloader.h"
#include "base/update/update_checker.h"
#include "base/update/update_client.h"
#include "base/update/update_info.h"
#include "base/update/update_installer.h"
#include "host/database.h"
#include "host/host_storage.h"
#include "host/system_settings.h"

namespace {

const qint64 kSecondsPerDay = 24 * 60 * 60;
const qint64 kRetryInterval = 60 * 60; // Seconds.

const char kResultNoUpdate[] = "no_update";
const char kResultCheckFailed[] = "check_failed";
const char kResultUnsupportedPackage[] = "unsupported_package";
const char kResultDownloadFailed[] = "download_failed";
const char kResultDamagedPackage[] = "damaged_package";
const char kResultInstallFailed[] = "install_failed";
const char kResultInstallStarted[] = "install_started";
const char kResultInstallSucceeded[] = "install_succeeded";

//--------------------------------------------------------------------------------------------------
void retryCheckLater()
{
    HostStorage().setUpdateRetryTime(std::time(nullptr) + kRetryInterval);
}

} // namespace

//--------------------------------------------------------------------------------------------------
UpdateWorker::UpdateWorker()
    : Worker(Thread::AsioDispatcher, Seconds(30))
{
    LOG(INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
UpdateWorker::~UpdateWorker()
{
    LOG(INFO) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onCheckUpdates()
{
    if (update_checker_ || update_downloader_ || update_installer_ || update_client_)
    {
        LOG(INFO) << "Update already in progress";
        return;
    }

    HostStorage storage;
    storage.setLastUpdateCheck(std::time(nullptr));
    storage.setUpdateRetryTime(0);
    storage.setUpdateCheckResult(QString());
    storage.setUpdateInstallVersion(QString());

    QVersionNumber router_version;
    if (Database::instance().isRouterEnabled())
    {
        router_version = storage.routerVersion();
        if (router_version <= kCurrentVersion)
        {
            LOG(INFO) << "Router version" << router_version << "is not newer than host version"
                      << kCurrentVersion << ". The update is not checked";
            setCheckResult(kResultNoUpdate);
            return;
        }
    }

    SystemSettings settings;

    update_checker_ = new UpdateChecker(settings.updateChannel(), kHostUpdatePackage, this);
    update_checker_->setServer(settings.updateServer());
    update_checker_->setProxy(Database::instance().proxySettings());
    update_checker_->setMaximumVersion(router_version);

    connect(update_checker_, &UpdateChecker::sig_checkFinished,
            this, &UpdateWorker::onUpdateCheckFinished);
    connect(update_checker_, &UpdateChecker::sig_checkFailed,
            this, &UpdateWorker::onUpdateCheckFailed);

    LOG(INFO) << "Start checking for updates";
    update_checker_->start();
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onUpdateFromRouter(const QString& address, quint16 port, const QByteArray& public_key,
    const QVersionNumber& version, const QString& update_guid)
{
    if (update_client_)
    {
        LOG(INFO) << "Update already in progress";
        return;
    }

    if (update_checker_)
    {
        update_checker_->disconnect(this);
        update_checker_.reset();
    }

    if (update_downloader_)
    {
        update_downloader_->disconnect(this);
        update_downloader_.reset();
    }

    update_installer_.reset();

    HostStorage storage;
    storage.setLastUpdateCheck(std::time(nullptr));
    storage.setUpdateRetryTime(0);
    storage.setUpdateCheckResult(QString());
    storage.setUpdateInstallVersion(QString());

    update_client_ = new UpdateClient(kHostUpdatePackage, this);
    update_client_->setProxy(Database::instance().proxySettings());

    connect(update_client_, &UpdateClient::sig_checkFinished,
            this, &UpdateWorker::onUpdateClientCheckFinished);
    connect(update_client_, &UpdateClient::sig_checkFailed,
            this, &UpdateWorker::onUpdateClientCheckFailed);
    connect(update_client_, &UpdateClient::sig_downloadCompleted,
            this, &UpdateWorker::onUpdateClientDownloadCompleted);
    connect(update_client_, &UpdateClient::sig_downloadFailed,
            this, &UpdateWorker::onUpdateClientDownloadFailed);

    LOG(INFO) << "Start updating to version" << version << "from the router";
    update_client_->start(address, port, public_key, version, update_guid);
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onStart()
{
    HostStorage storage;
    if (storage.updateCheckResult() != kResultInstallStarted)
        return;

    const QString version = storage.updateInstallVersion();
    storage.setUpdateInstallVersion(QString());

    if (QVersionNumber::fromString(version) == kCurrentVersion)
    {
        LOG(INFO) << "Update to version" << version << "is installed";
        setCheckResult(kResultInstallSucceeded);
    }
    else
    {
        LOG(ERROR) << "Update to version" << version << "is not installed";
        setCheckResult(kResultInstallFailed);
    }
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onStop()
{
    LOG(INFO) << "Update worker stopped";

    if (update_checker_)
    {
        update_checker_->disconnect(this);
        update_checker_.reset();
    }

    if (update_downloader_)
    {
        update_downloader_->disconnect(this);
        update_downloader_.reset();
    }

    if (update_client_)
    {
        update_client_->disconnect(this);
        update_client_.reset();
    }

    // The installer goes last: it removes the package, and that is not done while the package is open.
    update_installer_.reset();
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onTimer(TimePoint /* now */)
{
    checkForUpdates();
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onUpdateCheckFinished(const UpdateInfo& update_info)
{
    if (!update_checker_)
        return;

    do
    {
        if (!update_info.isValid())
        {
            LOG(INFO) << "No updates available";
            setCheckResult(kResultNoUpdate);
            break;
        }

        LOG(INFO) << "New version available:" << update_info.version().toString();

        QString file_path = createPackageFile(update_info);
        if (file_path.isEmpty())
            break;

        update_downloader_ = new HttpFileDownloader(update_info.url(), file_path, this);
        update_downloader_->setProxy(Database::instance().proxySettings());

        connect(update_downloader_, &HttpFileDownloader::sig_downloadError,
                this, &UpdateWorker::onFileDownloaderError);
        connect(update_downloader_, &HttpFileDownloader::sig_downloadCompleted,
                this, &UpdateWorker::onFileDownloaderCompleted);
        connect(update_downloader_, &HttpFileDownloader::sig_downloadProgress,
                this, &UpdateWorker::onFileDownloaderProgress);

        update_downloader_->start();
    }
    while (false);

    update_checker_->disconnect(this);
    update_checker_.reset();
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onUpdateCheckFailed()
{
    if (!update_checker_)
        return;

    LOG(ERROR) << "Error while retrieving update information";

    update_checker_->disconnect(this);
    update_checker_.reset();

    retryCheckLater();
    setCheckResult(kResultCheckFailed);
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onFileDownloaderError(const QString& error)
{
    if (!update_downloader_)
        return;

    LOG(ERROR) << "Unable to download update:" << error;

    update_downloader_->disconnect(this);
    update_downloader_.reset();
    update_installer_.reset();

    retryCheckLater();
    setCheckResult(kResultDownloadFailed);
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onFileDownloaderCompleted()
{
    if (!update_downloader_)
        return;

    installPackage();

    update_downloader_->disconnect(this);
    update_downloader_.reset();
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onFileDownloaderProgress(int percentage)
{
    LOG(INFO) << "Update downloading progress:" << percentage << "%";
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onUpdateClientCheckFinished(const UpdateInfo& update_info)
{
    CHECK(update_client_);

    LOG(INFO) << "Router offers version" << update_info.version();

    QString file_path = createPackageFile(update_info);
    if (file_path.isEmpty())
    {
        update_client_->disconnect(this);
        update_client_.reset();
        return;
    }

    update_client_->download(file_path);
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onUpdateClientCheckFailed()
{
    CHECK(update_client_);

    LOG(ERROR) << "Unable to take the update from the router";

    update_client_->disconnect(this);
    update_client_.reset();

    setCheckResult(kResultCheckFailed);
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onUpdateClientDownloadCompleted()
{
    CHECK(update_client_);

    installPackage();

    update_client_->disconnect(this);
    update_client_.reset();
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::onUpdateClientDownloadFailed()
{
    CHECK(update_client_);

    LOG(ERROR) << "Unable to download the update from the router";

    update_client_->disconnect(this);
    update_client_.reset();
    update_installer_.reset();

    setCheckResult(kResultDownloadFailed);
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::checkForUpdates()
{
    // The router updates the hosts connected to it.
    if (Database::instance().isRouterEnabled())
        return;

    SystemSettings settings;
    if (!settings.isAutoUpdateEnabled())
        return;

    HostStorage storage;

    qint64 current_timepoint = std::time(nullptr);

    qint64 retry_timepoint = storage.updateRetryTime();
    if (retry_timepoint != 0 && current_timepoint >= retry_timepoint)
    {
        onCheckUpdates();
        return;
    }

    qint64 last_timepoint = storage.lastUpdateCheck();
    qint64 time_diff = current_timepoint - last_timepoint;
    if (time_diff < 0)
    {
        onCheckUpdates();
        return;
    }

    qint64 days = time_diff / kSecondsPerDay;
    if (days < 1)
        return;

    if (days < settings.updateCheckFrequency())
        return;

    onCheckUpdates();
}

//--------------------------------------------------------------------------------------------------
QString UpdateWorker::createPackageFile(const UpdateInfo& update_info)
{
    if (!UpdateInstaller::isSupported(update_info.format()))
    {
        LOG(ERROR) << "Package of format" << update_info.format() << "cannot be installed here";
        setCheckResult(kResultUnsupportedPackage);
        return QString();
    }

    update_installer_ = new UpdateInstaller(UpdateInstaller::Mode::SERVICE, this);

    QString file_path = update_installer_->createPackageFile(update_info);
    if (file_path.isEmpty())
    {
        update_installer_.reset();
        setCheckResult(kResultInstallFailed);
        return QString();
    }

    HostStorage().setUpdateInstallVersion(update_info.version().toString());
    return file_path;
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::installPackage()
{
    CHECK(update_installer_);

    setCheckResult(kResultInstallStarted);

    // Nothing waits for the installer here. The package restarts the service that started it.
    UpdateInstaller::Result result = update_installer_->install();

    if (result == UpdateInstaller::Result::DAMAGED)
    {
        LOG(ERROR) << "Update package does not match the manifest";
        setCheckResult(kResultDamagedPackage);
    }
    else if (result == UpdateInstaller::Result::FAILED)
    {
        LOG(ERROR) << "Unable to start the installation of the update";
        setCheckResult(kResultInstallFailed);
    }

    update_installer_.reset();
}

//--------------------------------------------------------------------------------------------------
void UpdateWorker::setCheckResult(const char* result)
{
    HostStorage().setUpdateCheckResult(result);
    emit sig_updateCheckFinished();
}
