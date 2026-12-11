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

#ifndef ROUTER_UPDATE_MIRROR_H
#define ROUTER_UPDATE_MIRROR_H

#include <QVersionNumber>

#include "base/scoped_qpointer.h"
#include "proto/router_admin.h"

class HttpFileDownloader;

// The copy of the update source the router hands out.
class UpdateMirror final : public QObject
{
    Q_OBJECT

public:
    UpdateMirror(const QString& directory, const QString& server, const QList<QByteArray>& public_keys,
                 const QString& channel, QObject* parent = nullptr);
    ~UpdateMirror() final;

    static QString directoryPath();

    // The version that |name| is the exact name of: "3.8.0abc" or "03.8.0" is not 3.8.0. Null otherwise.
    static QVersionNumber versionFromName(const QString& name);

    void download();
    void findReadyReleases();
    bool isDownloading() const;
    const proto::router::UpdateDownload& downloadState() const { return download_state_; }

    QList<QVersionNumber> releaseVersions() const;
    std::optional<QList<QVersionNumber>> channelVersions(const QString& channel) const;
    QList<QVersionNumber> readyVersions(const QString& channel) const;
    QList<QVersionNumber> offeredVersions(const QString& channel) const;
    bool isReady(const QVersionNumber& version) const;
    std::optional<QVersionNumber> targetVersion(const QString& channel, const QVersionNumber& version) const;
    QString findInstaller(const QVersionNumber& version, const QString& package, const QString& os,
                          const QString& arch, const QString& format) const;
    bool readManifest(const QVersionNumber& version, QByteArray* manifest, QByteArray* signatures) const;
    bool readInstaller(const QVersionNumber& version, const QString& name, qint64 offset, qint64 size,
                       QByteArray* data, qint64* file_size) const;
    void removeRelease(const QVersionNumber& version);

signals:
    void sig_downloadFinished(bool succeeded);

private slots:
    void onDownloadError(const QString& error);
    void onDownloadCompleted();
    void onDownloadProgress(int percentage);

private:
    enum class Stage { RULES, MANIFESTS, INSTALLERS };
    Q_ENUM(Stage)

    struct FileToDownload
    {
        QString url;
        QString file_path;
        qint64 max_size = 0;
    };

    struct ChannelRules
    {
        QString channel;
        bool is_valid = false;
        QList<QVersionNumber> versions;
        QByteArray buffer;
    };

    struct Installer
    {
        QString name;
        QString sha256;
        bool is_valid = false;
    };

    struct Release
    {
        bool isComplete() const;

        QVersionNumber version;
        bool is_manifest_valid = false;
        QByteArray manifest;
        QString channel;
        QString path;
        QList<Installer> installers;
    };

    void startDownloads(Stage stage, const QList<FileToDownload>& downloads);
    void downloadNext();
    void finishStage();

    QList<FileToDownload> rulesToDownload() const;
    QList<FileToDownload> manifestsToDownload() const;
    QList<FileToDownload> missingInstallers() const;
    void acceptDownloadedRules();
    void acceptDownloadedManifests();
    void acceptDownloadedInstallers();
    void removeUnfinishedDownloads() const;

    const ChannelRules* findRules(const QString& channel) const;
    bool shouldDownloadManifest(const Release& release) const;
    Release findRelease(const QVersionNumber& version) const;
    QByteArray readSigned(const QString& file_path, const QString& signatures_path) const;
    void addSignedDownloads(const QString& name, QList<FileToDownload>* downloads) const;

    const QString directory_;
    const QString server_;
    const QList<QByteArray> public_keys_;
    const QStringList channels_;

    QList<ChannelRules> channel_rules_;
    QList<Release> releases_;

    ScopedQPointer<HttpFileDownloader> downloader_;
    QList<FileToDownload> downloads_;
    Stage stage_ = Stage::RULES;
    bool download_failed_ = false;
    proto::router::UpdateDownload download_state_;

    Q_DISABLE_COPY_MOVE(UpdateMirror)
};

#endif // ROUTER_UPDATE_MIRROR_H
