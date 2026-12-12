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

#include "router/update_mirror.h"

#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>

#include "base/build_config.h"
#include "base/logging.h"
#include "base/time_types.h"
#include "base/version_constants.h"
#include "base/crypto/generic_hash.h"
#include "base/files/base_paths.h"
#include "base/net/http_file_downloader.h"
#include "base/update/update_channel.h"
#include "base/update/update_info.h"
#include "base/update/update_server.h"
#include "base/update/update_signatures.h"

namespace {

const qint64 kHashBlockSize = 1024 * 1024;
const qint64 kMaxJsonFileSize = 1024 * 1024;
const qint64 kMaxInstallerSize = 256 * 1024 * 1024;
const int kSchemaFormat = 1;
const int kSha256Length = 64;
const char kJsonSuffix[] = ".json";
const char kSignaturesSuffix[] = ".signatures";
const char kPartialSuffix[] = ".part";
const char kManifestDirectory[] = "versions";
const char kInstallerDirectory[] = "files";

const QLatin1StringView kPackages[] = { kHostUpdatePackage };

struct PackageFile
{
    QString name;
    QString sha256;
};

//--------------------------------------------------------------------------------------------------
QString rulesFileName(const QString& channel)
{
    return channel + kJsonSuffix;
}

//--------------------------------------------------------------------------------------------------
QString manifestFileName(const QString& version)
{
    return QString(kManifestDirectory) + '/' + version + kJsonSuffix;
}

//--------------------------------------------------------------------------------------------------
QString installerFileName(const QString& version, const QString& name)
{
    return QString(kInstallerDirectory) + '/' + version + '/' + name;
}

//--------------------------------------------------------------------------------------------------
bool isLowerHex(const QString& text)
{
    for (QChar character : text)
    {
        if (!((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f')))
            return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool isValidFileName(const QString& name)
{
    return !name.isEmpty() && name != "." && name != ".." && !name.contains('/') && !name.contains('\\');
}

//--------------------------------------------------------------------------------------------------
QJsonObject rootObject(const QByteArray& buffer)
{
    QJsonParseError error;
    QJsonDocument document = QJsonDocument::fromJson(buffer, &error);
    if (!document.isObject())
    {
        LOG(ERROR) << "Unable to parse JSON:" << error.errorString();
        return QJsonObject();
    }

    QJsonObject root = document.object();
    int format = root.value("format").toInt();
    if (format != kSchemaFormat)
    {
        LOG(ERROR) << "Unsupported schema format:" << format;
        return QJsonObject();
    }

    return root;
}

//--------------------------------------------------------------------------------------------------
std::optional<QList<QVersionNumber>> targetVersions(const QByteArray& buffer)
{
    QJsonObject root = rootObject(buffer);
    if (root.isEmpty())
        return std::nullopt;

    const QJsonObject labels = root.value("targets").toObject();
    QList<QVersionNumber> versions;

    const QJsonArray rules = root.value("updates").toArray();
    for (const QJsonValue& item : rules)
    {
        QString target = item.toObject().value("target").toString();

        if (target.startsWith('@'))
        {
            QString label = target.mid(1);

            target = labels.value(label).toString();
            if (target.isEmpty())
            {
                LOG(ERROR) << "Unknown label:" << label;
                return std::nullopt;
            }
        }

        QVersionNumber version = QVersionNumber::fromString(target);
        if (version.isNull())
        {
            LOG(ERROR) << "Invalid target version:" << target;
            return std::nullopt;
        }

        if (!versions.contains(version))
            versions.emplaceBack(version);
    }

    std::sort(versions.begin(), versions.end());
    return versions;
}

//--------------------------------------------------------------------------------------------------
QString releasePath(const QByteArray& buffer)
{
    QString path = rootObject(buffer).value("path").toString();
    while (path.endsWith('/'))
        path.chop(1);

    return path;
}

//--------------------------------------------------------------------------------------------------
QString releaseChannel(const QByteArray& buffer)
{
    const QString channel = rootObject(buffer).value("channel").toString();
    return UpdateChannel::isValid(channel) ? channel : QString();
}

//--------------------------------------------------------------------------------------------------
std::optional<QList<PackageFile>> packageFiles(const QByteArray& buffer, const QVersionNumber& version)
{
    QJsonObject root = rootObject(buffer);
    if (root.isEmpty())
        return std::nullopt;

    const QString manifest_version = root.value("version").toString();
    if (QVersionNumber::fromString(manifest_version) != version)
    {
        LOG(ERROR) << "Manifest of version" << manifest_version << "instead of" << version;
        return std::nullopt;
    }

    // Hosts refuse a manifest without a path, and the installers are downloaded by it.
    if (releasePath(buffer).isEmpty())
    {
        LOG(ERROR) << "Manifest of version" << version << "names no path";
        return std::nullopt;
    }

    QList<PackageFile> files;
    const QJsonObject manifest_packages = root.value("packages").toObject();

    for (QLatin1StringView package : kPackages)
    {
        const QJsonObject systems = manifest_packages.value(package).toObject();
        for (const QJsonValue& system : systems)
        {
            const QJsonObject architectures = system.toObject();
            for (const QJsonValue& architecture : architectures)
            {
                const QJsonArray entries = architecture.toArray();
                for (const QJsonValue& entry : entries)
                {
                    PackageFile file;
                    file.name = entry.toObject().value("file").toString();
                    file.sha256 = entry.toObject().value("sha256").toString().toLower();

                    if (!isValidFileName(file.name))
                    {
                        LOG(ERROR) << "Invalid file name:" << file.name;
                        return std::nullopt;
                    }

                    if (file.sha256.size() != kSha256Length || !isLowerHex(file.sha256))
                    {
                        LOG(ERROR) << "Invalid sha256 of file" << file.name;
                        return std::nullopt;
                    }

                    auto same_name = std::find_if(
                        files.cbegin(), files.cend(), [&file](const PackageFile& other)
                    {
                        return other.name == file.name;
                    });

                    if (same_name == files.cend())
                    {
                        files.emplaceBack(file);
                    }
                    else if (same_name->sha256 != file.sha256)
                    {
                        LOG(ERROR) << "Different sha256 of file" << file.name;
                        return std::nullopt;
                    }
                }
            }
        }
    }

    return files;
}

//--------------------------------------------------------------------------------------------------
bool readFile(const QString& file_path, qint64 max_size, QByteArray* data)
{
    CHECK(data);

    QFile file(file_path);
    if (!file.open(QIODevice::ReadOnly))
    {
        LOG(ERROR) << "Unable to open file" << file_path << file.errorString();
        return false;
    }

    const qint64 file_size = file.size();
    if (file_size == 0)
    {
        LOG(ERROR) << "File" << file_path << "is empty";
        return false;
    }

    if (file_size > max_size)
    {
        LOG(ERROR) << "File" << file_path << "is too large:" << file_size;
        return false;
    }

    *data = file.read(max_size + 1);
    if (data->size() > max_size)
    {
        LOG(ERROR) << "File" << file_path << "grew too large while being read";
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool isValidInstaller(const QString& file_path, const QString& sha256)
{
    QFile file(file_path);
    if (!file.exists())
    {
        LOG(WARNING) << "No file" << file_path;
        return false;
    }

    if (!file.open(QIODevice::ReadOnly))
    {
        LOG(ERROR) << "Unable to open file" << file_path << file.errorString();
        return false;
    }

    if (file.size() > kMaxInstallerSize)
    {
        LOG(ERROR) << "File" << file_path << "is too large:" << file.size();
        return false;
    }

    GenericHash hash(GenericHash::SHA256);

    while (!file.atEnd())
    {
        QByteArray block = file.read(kHashBlockSize);
        if (block.isEmpty())
        {
            LOG(ERROR) << "Unable to read file" << file_path << file.errorString();
            return false;
        }

        hash.addData(block);
    }

    QString actual = QString::fromLatin1(hash.result().toHex());
    if (actual != sha256)
    {
        LOG(ERROR) << "Hash of file" << file_path << "is" << actual << "and not" << sha256;
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
void removeFile(const QString& file_path)
{
    if (!QFile::exists(file_path))
        return;

    if (!QFile::remove(file_path))
    {
        LOG(ERROR) << "Unable to remove file" << file_path;
        return;
    }

    LOG(INFO) << "Removed file" << file_path;
}

//--------------------------------------------------------------------------------------------------
bool replaceFile(const QString& file_path, const QString& partial_path)
{
    std::error_code error_code;
    std::filesystem::rename(std::filesystem::path(partial_path.toStdU16String()),
                            std::filesystem::path(file_path.toStdU16String()), error_code);
    if (error_code)
    {
        LOG(ERROR) << "Unable to replace file" << file_path << ":" << error_code.message();
        return false;
    }

    LOG(INFO) << "Replaced file" << file_path;
    return true;
}

//--------------------------------------------------------------------------------------------------
bool replaceSigned(const QString& file_path)
{
    const QString signatures_path = file_path + kSignaturesSuffix;

    return replaceFile(file_path, file_path + kPartialSuffix) &&
           replaceFile(signatures_path, signatures_path + kPartialSuffix);
}

//--------------------------------------------------------------------------------------------------
void removeSignedDownload(const QString& file_path)
{
    removeFile(file_path + kPartialSuffix);
    removeFile(file_path + kSignaturesSuffix + kPartialSuffix);
}

} // namespace

//--------------------------------------------------------------------------------------------------
UpdateMirror::UpdateMirror(
    const QString& directory, const QString& server, const QList<QByteArray>& public_keys,
    const QString& channel, QObject* parent)
    : QObject(parent),
      directory_(directory),
      server_(server),
      public_keys_(public_keys),
      channels_(UpdateChannel::sameAndMoreStable(channel))
{
    LOG(TRACE) << "Ctor";
    LOG(INFO) << "Update mirror takes channels" << channels_;
}

//--------------------------------------------------------------------------------------------------
UpdateMirror::~UpdateMirror()
{
    LOG(TRACE) << "Dtor";
}

//--------------------------------------------------------------------------------------------------
// static
QString UpdateMirror::directoryPath()
{
    return BasePaths::appDataDir() + "/updates";
}

//--------------------------------------------------------------------------------------------------
// static
QVersionNumber UpdateMirror::versionFromName(const QString& name)
{
    const QVersionNumber version = QVersionNumber::fromString(name);
    if (version.isNull() || version.toString() != name)
        return QVersionNumber();

    return version;
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::download()
{
    if (isDownloading())
    {
        LOG(INFO) << "Update mirror is already being downloaded";
        return;
    }

    removeUnfinishedDownloads();

    if (releases_.isEmpty())
        findReadyReleases();

    download_failed_ = false;

    LOG(INFO) << "Downloading updates from" << server_;
    startDownloads(Stage::RULES, rulesToDownload());
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::findReadyReleases()
{
    if (isDownloading())
    {
        LOG(INFO) << "Update mirror is being downloaded, ready releases are found when it ends";
        return;
    }

    QList<ChannelRules> channel_rules;
    QList<QVersionNumber> versions;

    for (const QString& channel : channels_)
    {
        const QString file_path = directory_ + '/' + rulesFileName(channel);
        if (!QFile::exists(file_path))
        {
            LOG(WARNING) << "No rules of channel" << channel;
            channel_rules.emplaceBack(channel, false, QList<QVersionNumber>(), QByteArray());
            continue;
        }

        std::optional<QList<QVersionNumber>> targets;

        QByteArray buffer = readSigned(file_path, file_path + kSignaturesSuffix);
        if (!buffer.isEmpty())
            targets = targetVersions(buffer);

        if (!targets.has_value())
        {
            LOG(ERROR) << "Rules of channel" << channel << "are not valid";
            channel_rules.emplaceBack(channel, false, QList<QVersionNumber>(), QByteArray());
            continue;
        }

        // A host is not updated past its router, so a version newer than the router is of no use.
        targets->removeIf([](const QVersionNumber& version) { return version > kCurrentVersion; });

        LOG(INFO) << "Rules of channel" << channel << "lead to versions" << *targets;

        for (const QVersionNumber& version : std::as_const(*targets))
        {
            if (!versions.contains(version))
                versions.emplaceBack(version);
        }

        channel_rules.emplaceBack(channel, true, std::move(*targets), buffer);
    }

    const QFileInfoList manifests = QDir(directory_ + '/' + kManifestDirectory).entryInfoList(
        { QString("*") + kJsonSuffix }, QDir::Files | QDir::NoSymLinks);

    for (const QFileInfo& manifest : manifests)
    {
        const QVersionNumber version = versionFromName(manifest.completeBaseName());
        if (!version.isNull() && !versions.contains(version))
            versions.emplaceBack(version);
    }

    const QFileInfoList installer_directories = QDir(directory_ + '/' + kInstallerDirectory).entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);

    for (const QFileInfo& installer_directory : installer_directories)
    {
        const QVersionNumber version = versionFromName(installer_directory.fileName());
        if (!version.isNull() && !versions.contains(version))
            versions.emplaceBack(version);
    }

    std::sort(versions.begin(), versions.end());

    QList<Release> releases;
    for (const QVersionNumber& version : std::as_const(versions))
        releases.emplaceBack(findRelease(version));

    channel_rules_ = std::move(channel_rules);
    releases_ = std::move(releases);

    LOG(INFO) << "Update mirror holds releases" << versions;
}

//--------------------------------------------------------------------------------------------------
bool UpdateMirror::isDownloading() const
{
    return downloader_ != nullptr;
}

//--------------------------------------------------------------------------------------------------
QList<QVersionNumber> UpdateMirror::releaseVersions() const
{
    QList<QVersionNumber> versions;
    for (const Release& release : releases_)
        versions.emplaceBack(release.version);

    return versions;
}

//--------------------------------------------------------------------------------------------------
std::optional<QList<QVersionNumber>> UpdateMirror::channelVersions(const QString& channel) const
{
    for (const ChannelRules& rules : channel_rules_)
    {
        if (rules.channel != channel)
            continue;

        if (!rules.is_valid)
            return std::nullopt;

        return rules.versions;
    }

    return QList<QVersionNumber>();
}

//--------------------------------------------------------------------------------------------------
QList<QVersionNumber> UpdateMirror::readyVersions(const QString& channel) const
{
    QList<QVersionNumber> versions;

    const ChannelRules* rules = findRules(channel);
    if (!rules)
        return versions;

    for (const QVersionNumber& version : rules->versions)
    {
        if (!isReady(version))
            break;

        versions.emplaceBack(version);
    }

    return versions;
}

//--------------------------------------------------------------------------------------------------
QList<QVersionNumber> UpdateMirror::offeredVersions(const QString& channel) const
{
    QList<QVersionNumber> versions;

    const ChannelRules* rules = findRules(channel);
    if (!rules || !rules->is_valid)
        return versions;

    QVersionNumber missing_version;
    for (const QVersionNumber& version : rules->versions)
    {
        if (!isReady(version))
        {
            missing_version = version;
            break;
        }
    }

    for (const Release& release : releases_)
    {
        if (!release.isComplete() || !UpdateChannel::isSameOrMoreStable(release.channel, channel))
            continue;

        // A host is not updated past its router.
        if (release.version > kCurrentVersion)
            continue;

        if (!missing_version.isNull() && release.version > missing_version)
            continue;

        versions.emplaceBack(release.version);
    }

    return versions;
}

//--------------------------------------------------------------------------------------------------
bool UpdateMirror::isReady(const QVersionNumber& version) const
{
    auto release = std::find_if(releases_.cbegin(), releases_.cend(), [&version](const Release& other)
    {
        return other.version == version;
    });

    return release != releases_.cend() && release->isComplete();
}

//--------------------------------------------------------------------------------------------------
std::optional<QVersionNumber> UpdateMirror::targetVersion(
    const QString& channel, const QVersionNumber& version) const
{
    const ChannelRules* rules = findRules(channel);
    if (!rules)
        return QVersionNumber();

    if (!rules->is_valid)
        return std::nullopt;

    return UpdateInfo::targetVersion(rules->buffer, version);
}

//--------------------------------------------------------------------------------------------------
QString UpdateMirror::findInstaller(
    const QVersionNumber& version, const QString& package, const QString& os, const QString& arch,
    const QString& format) const
{
    auto release = std::find_if(releases_.cbegin(), releases_.cend(), [&version](const Release& other)
    {
        return other.version == version;
    });

    if (release == releases_.cend() || !release->is_manifest_valid)
    {
        LOG(WARNING) << "No valid manifest of version" << version;
        return QString();
    }

    std::optional<UpdateInfo> update_info =
        UpdateInfo::fromManifest(release->manifest, QString(), package, os, arch, format);
    if (!update_info.has_value() || !update_info->isValid())
    {
        LOG(WARNING) << "Release" << version << "has no installer for" << package << os << arch << format;
        return QString();
    }

    const QString name = update_info->url().section('/', -1);

    auto installer = std::find_if(release->installers.cbegin(), release->installers.cend(),
                                  [&name](const Installer& other) { return other.name == name; });
    if (installer == release->installers.cend() || !installer->is_valid)
    {
        LOG(WARNING) << "Installer" << name << "of version" << version << "is not in the mirror";
        return QString();
    }

    return name;
}

//--------------------------------------------------------------------------------------------------
bool UpdateMirror::readManifest(
    const QVersionNumber& version, QByteArray* manifest, QByteArray* signatures) const
{
    CHECK(manifest);
    CHECK(signatures);

    if (!isReady(version))
    {
        LOG(ERROR) << "Release" << version << "is not ready, its manifest is not read";
        return false;
    }

    const QString file_path = directory_ + '/' + manifestFileName(version.toString());

    if (!readFile(file_path, kMaxJsonFileSize, manifest))
        return false;

    if (!readFile(file_path + kSignaturesSuffix, kMaxJsonFileSize, signatures))
        return false;

    return true;
}

//--------------------------------------------------------------------------------------------------
bool UpdateMirror::readInstaller(
    const QVersionNumber& version, const QString& name, qint64 offset, qint64 size,
    QByteArray* data, qint64* file_size) const
{
    CHECK(data);
    CHECK(file_size);
    CHECK(offset >= 0);
    CHECK(size > 0);

    auto release = std::find_if(releases_.cbegin(), releases_.cend(), [&version](const Release& other)
    {
        return other.version == version;
    });

    if (release == releases_.cend() || !release->isComplete())
    {
        LOG(ERROR) << "Release" << version << "is not ready, installer" << name << "is not read";
        return false;
    }

    auto installer = std::find_if(release->installers.cbegin(), release->installers.cend(),
                                  [&name](const Installer& other) { return other.name == name; });
    if (installer == release->installers.cend())
    {
        LOG(ERROR) << "Release" << version << "has no installer" << name;
        return false;
    }

    QFile file(directory_ + '/' + installerFileName(version.toString(), name));
    if (!file.open(QIODevice::ReadOnly))
    {
        LOG(ERROR) << "Unable to open file" << file.fileName() << file.errorString();
        return false;
    }

    *file_size = file.size();
    if (offset > *file_size)
    {
        LOG(ERROR) << "Offset" << offset << "is past the end of file" << file.fileName();
        return false;
    }

    if (!file.seek(offset))
    {
        LOG(ERROR) << "Unable to seek in file" << file.fileName() << file.errorString();
        return false;
    }

    *data = file.read(size);
    if (data->isEmpty() && offset < *file_size)
    {
        LOG(ERROR) << "Unable to read file" << file.fileName() << file.errorString();
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::removeRelease(const QVersionNumber& version)
{
    if (isDownloading())
    {
        LOG(ERROR) << "Update mirror is being downloaded, release" << version << "is not removed";
        return;
    }

    const QString manifest_path = directory_ + '/' + manifestFileName(version.toString());
    removeFile(manifest_path);
    removeFile(manifest_path + kSignaturesSuffix);

    const QString installer_directory = directory_ + '/' + kInstallerDirectory + '/' + version.toString();
    if (QFileInfo::exists(installer_directory) && !QDir(installer_directory).removeRecursively())
        LOG(ERROR) << "Unable to remove directory" << installer_directory;

    releases_.removeIf([&version](const Release& release) { return release.version == version; });

    LOG(INFO) << "Removed release" << version;
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::onDownloadError(const QString& error)
{
    LOG(ERROR) << "Unable to download file:" << error;
    CHECK(downloader_);

    downloader_->disconnect(this);
    downloader_.reset();

    downloadNext();
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::onDownloadCompleted()
{
    CHECK(downloader_);

    downloader_->disconnect(this);
    downloader_.reset();

    if (stage_ == Stage::INSTALLERS)
        acceptDownloadedInstallers();

    downloadNext();
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::onDownloadProgress(int percentage)
{
    download_state_.set_progress(percentage);
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::startDownloads(Stage stage, const QList<FileToDownload>& downloads)
{
    LOG(INFO) << "Downloading" << downloads.size() << "file(s) of stage" << stage;

    stage_ = stage;
    downloads_ = downloads;

    download_state_.set_state(stage == Stage::INSTALLERS ?
        proto::router::UpdateDownload::STATE_DOWNLOADING : proto::router::UpdateDownload::STATE_CHECKING);
    download_state_.set_file_count(static_cast<qint32>(downloads.size()));

    downloadNext();
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::downloadNext()
{
    while (!downloads_.isEmpty())
    {
        const FileToDownload download = downloads_.takeFirst();

        const QFileInfo file_info(download.file_path);
        download_state_.set_file_name(file_info.completeBaseName().toStdString());
        download_state_.set_file_number(download_state_.file_count() - static_cast<qint32>(downloads_.size()));
        download_state_.set_progress(0);

        const QString directory = file_info.absolutePath();
        if (!QDir().mkpath(directory))
        {
            LOG(ERROR) << "Unable to create directory" << directory << "for" << download.url;
            continue;
        }

        downloader_ = new HttpFileDownloader(download.url, download.file_path, this);
        downloader_->setMaxFileSize(download.max_size);

        connect(downloader_, &HttpFileDownloader::sig_downloadError, this, &UpdateMirror::onDownloadError);
        connect(downloader_, &HttpFileDownloader::sig_downloadCompleted, this, &UpdateMirror::onDownloadCompleted);
        connect(downloader_, &HttpFileDownloader::sig_downloadProgress, this, &UpdateMirror::onDownloadProgress);

        downloader_->start();
        return;
    }

    finishStage();
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::finishStage()
{
    switch (stage_)
    {
        case Stage::RULES:
            acceptDownloadedRules();
            findReadyReleases();
            startDownloads(Stage::MANIFESTS, manifestsToDownload());
            break;

        case Stage::MANIFESTS:
            acceptDownloadedManifests();
            startDownloads(Stage::INSTALLERS, missingInstallers());
            break;

        case Stage::INSTALLERS:
            acceptDownloadedInstallers();

            for (const ChannelRules& rules : std::as_const(channel_rules_))
            {
                if (!std::all_of(rules.versions.cbegin(), rules.versions.cend(),
                                 [this](const QVersionNumber& version) { return isReady(version); }))
                {
                    download_failed_ = true;
                }
            }

            if (download_failed_)
                LOG(WARNING) << "Update mirror is downloaded in part";
            else
                LOG(INFO) << "Update mirror is downloaded";

            download_state_.set_state(download_failed_ ?
                proto::router::UpdateDownload::STATE_FAILED : proto::router::UpdateDownload::STATE_FINISHED);
            download_state_.set_finish_time(secondsSinceEpoch());

            emit sig_downloadFinished(!download_failed_);
            break;
    }
}

//--------------------------------------------------------------------------------------------------
QList<UpdateMirror::FileToDownload> UpdateMirror::rulesToDownload() const
{
    QList<FileToDownload> downloads;

    for (const QString& channel : channels_)
        addSignedDownloads(rulesFileName(channel), &downloads);

    return downloads;
}

//--------------------------------------------------------------------------------------------------
QList<UpdateMirror::FileToDownload> UpdateMirror::manifestsToDownload() const
{
    QList<FileToDownload> downloads;

    for (const Release& release : releases_)
    {
        if (shouldDownloadManifest(release))
            addSignedDownloads(manifestFileName(release.version.toString()), &downloads);
    }

    return downloads;
}

//--------------------------------------------------------------------------------------------------
QList<UpdateMirror::FileToDownload> UpdateMirror::missingInstallers() const
{
    QList<FileToDownload> downloads;

    for (const Release& release : releases_)
    {
        if (!release.is_manifest_valid)
            continue;

        for (const Installer& installer : release.installers)
        {
            if (installer.is_valid)
                continue;

            downloads.emplaceBack(
                UpdateServer::filesPath(server_, release.path, release.version) + '/' + installer.name,
                directory_ + '/' + installerFileName(release.version.toString(), installer.name) + kPartialSuffix,
                kMaxInstallerSize);
        }
    }

    return downloads;
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::acceptDownloadedRules()
{
    for (const QString& channel : channels_)
    {
        const QString file_path = directory_ + '/' + rulesFileName(channel);

        std::optional<QList<QVersionNumber>> targets;

        QByteArray buffer =
            readSigned(file_path + kPartialSuffix, file_path + kSignaturesSuffix + kPartialSuffix);
        if (!buffer.isEmpty())
            targets = targetVersions(buffer);

        if (!targets.has_value())
        {
            LOG(ERROR) << "Downloaded rules of channel" << channel << "are not valid";
            download_failed_ = true;
        }
        else if (!replaceSigned(file_path))
        {
            download_failed_ = true;
        }

        removeSignedDownload(file_path);
    }
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::acceptDownloadedManifests()
{
    for (Release& release : releases_)
    {
        if (!shouldDownloadManifest(release))
            continue;

        const QString file_path = directory_ + '/' + manifestFileName(release.version.toString());

        std::optional<QList<PackageFile>> files;

        QByteArray manifest =
            readSigned(file_path + kPartialSuffix, file_path + kSignaturesSuffix + kPartialSuffix);
        if (!manifest.isEmpty())
            files = packageFiles(manifest, release.version);

        if (!files.has_value())
        {
            LOG(ERROR) << "Downloaded manifest of version" << release.version << "is not valid";
        }
        else if (!release.is_manifest_valid || manifest != release.manifest)
        {
            replaceSigned(file_path);
            release = findRelease(release.version);
        }

        removeSignedDownload(file_path);
    }
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::acceptDownloadedInstallers()
{
    for (Release& release : releases_)
    {
        if (!release.is_manifest_valid)
            continue;

        for (Installer& installer : release.installers)
        {
            if (installer.is_valid)
                continue;

            const QString file_path = directory_ + '/' + installerFileName(release.version.toString(), installer.name);
            const QString partial_path = file_path + kPartialSuffix;

            if (!QFile::exists(partial_path))
                continue;

            if (isValidInstaller(partial_path, installer.sha256) && replaceFile(file_path, partial_path))
            {
                installer.is_valid = true;
            }
            else
            {
                LOG(ERROR) << "Downloaded installer" << installer.name << "of version" << release.version
                           << "is not valid";
            }

            removeFile(partial_path);
        }
    }
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::removeUnfinishedDownloads() const
{
    QStringList directories = { directory_, directory_ + '/' + kManifestDirectory };

    const QFileInfoList releases = QDir(directory_ + '/' + kInstallerDirectory).entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);

    for (const QFileInfo& release : releases)
        directories.emplaceBack(release.filePath());

    for (const QString& directory : std::as_const(directories))
    {
        const QFileInfoList files = QDir(directory).entryInfoList(
            { QString("*") + kPartialSuffix }, QDir::Files | QDir::NoSymLinks);

        for (const QFileInfo& file : files)
            removeFile(file.filePath());
    }
}

//--------------------------------------------------------------------------------------------------
const UpdateMirror::ChannelRules* UpdateMirror::findRules(const QString& channel) const
{
    const QStringList channels = UpdateChannel::sameAndMoreStable(channel);
    const ChannelRules* found = nullptr;

    for (const QString& name : channels)
    {
        for (const ChannelRules& rules : channel_rules_)
        {
            if (rules.channel != name)
                continue;

            // Rules that are not valid hold back their channel and every less stable one.
            if (!rules.is_valid)
                return &rules;

            found = &rules;
        }
    }

    return found;
}

//--------------------------------------------------------------------------------------------------
bool UpdateMirror::shouldDownloadManifest(const Release& release) const
{
    if (!release.is_manifest_valid)
        return true;

    return std::any_of(channel_rules_.cbegin(), channel_rules_.cend(), [&release](const ChannelRules& rules)
    {
        return rules.versions.contains(release.version);
    });
}

//--------------------------------------------------------------------------------------------------
UpdateMirror::Release UpdateMirror::findRelease(const QVersionNumber& version) const
{
    Release release;
    release.version = version;

    const QString file_path = directory_ + '/' + manifestFileName(version.toString());
    if (!QFile::exists(file_path))
    {
        LOG(WARNING) << "No manifest of version" << version;
        return release;
    }

    std::optional<QList<PackageFile>> files;

    QByteArray manifest = readSigned(file_path, file_path + kSignaturesSuffix);
    if (!manifest.isEmpty())
        files = packageFiles(manifest, version);

    if (!files.has_value())
    {
        LOG(ERROR) << "Manifest of version" << version << "is not valid";
        return release;
    }

    if (files->isEmpty())
        LOG(WARNING) << "Manifest of version" << version << "lists no installers";

    release.is_manifest_valid = true;
    release.manifest = manifest;
    release.channel = releaseChannel(manifest);
    release.path = releasePath(manifest);

    if (release.channel.isEmpty())
        LOG(WARNING) << "Manifest of version" << version << "names no channel";

    for (const PackageFile& file : std::as_const(*files))
    {
        const QString installer_path = directory_ + '/' + installerFileName(version.toString(), file.name);
        release.installers.emplaceBack(file.name, file.sha256, isValidInstaller(installer_path, file.sha256));
    }

    return release;
}

//--------------------------------------------------------------------------------------------------
QByteArray UpdateMirror::readSigned(const QString& file_path, const QString& signatures_path) const
{
    QByteArray data;
    if (!readFile(file_path, kMaxJsonFileSize, &data))
        return QByteArray();

    QByteArray signatures_buffer;
    if (!readFile(signatures_path, kMaxJsonFileSize, &signatures_buffer))
        return QByteArray();

    std::optional<UpdateSignatures> signatures = UpdateSignatures::fromJson(signatures_buffer);
    if (!signatures)
    {
        LOG(ERROR) << "Unable to read signatures of file" << file_path;
        return QByteArray();
    }

    if (!signatures->verify(public_keys_, data))
    {
        LOG(ERROR) << "File is not signed with a key we know:" << file_path;
        return QByteArray();
    }

    return data;
}

//--------------------------------------------------------------------------------------------------
void UpdateMirror::addSignedDownloads(const QString& name, QList<FileToDownload>* downloads) const
{
    CHECK(downloads);

    const QString url = server_ + '/' + name;
    const QString file_path = directory_ + '/' + name;

    downloads->emplaceBack(url, file_path + kPartialSuffix, kMaxJsonFileSize);
    downloads->emplaceBack(url + kSignaturesSuffix, file_path + kSignaturesSuffix + kPartialSuffix, kMaxJsonFileSize);
}

//--------------------------------------------------------------------------------------------------
bool UpdateMirror::Release::isComplete() const
{
    if (!is_manifest_valid || installers.isEmpty())
        return false;

    for (const Installer& installer : installers)
    {
        if (!installer.is_valid)
            return false;
    }

    return true;
}
