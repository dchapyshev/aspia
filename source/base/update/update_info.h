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

#ifndef BASE_UPDATE_UPDATE_INFO_H
#define BASE_UPDATE_UPDATE_INFO_H

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QVersionNumber>

#include <optional>

class UpdateInfo
{
public:
    UpdateInfo() = default;
    UpdateInfo(const UpdateInfo& other) = default;
    UpdateInfo& operator=(const UpdateInfo& other) = default;
    ~UpdateInfo() = default;

    // The version the rules of a channel offer to |current|. A null version means the rules name
    // nothing for it, and no value at all that they could not be read.
    static std::optional<QVersionNumber> targetVersion(const QByteArray& buffer,
                                                       const QVersionNumber& current);

    // The file of |package| built for this OS and architecture, taken from the manifest of one
    // version that came from |server|. |format| is the package format to prefer; with an empty one,
    // or when the manifest has no file of that format, the first file listed is taken. The file of
    // the official server, or of an empty |server|, lies at the path the manifest names; any other
    // server is a mirror of it and keeps the file in its files/<version> directory. An invalid
    // answer means the release has no build for this platform, and no value at all that the
    // manifest is broken.
    static std::optional<UpdateInfo> fromManifest(const QByteArray& buffer, const QString& server,
                                                  const QString& package, const QString& os,
                                                  const QString& arch, const QString& format);

    bool isValid() const { return valid_; }
    const QVersionNumber& version() const { return version_; }
    const QString& description() const { return description_; }
    const QString& url() const { return url_; }
    const QString& sha256() const { return sha256_; }

    // Package format of the file: what the system is asked to install (msi, deb, rpm, pkg, apk).
    const QString& format() const { return format_; }

private:
    bool valid_ = false;
    QVersionNumber version_;
    QString description_;
    QString url_;
    QString sha256_;
    QString format_;
};

Q_DECLARE_METATYPE(UpdateInfo)

#endif // BASE_UPDATE_UPDATE_INFO_H
