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

#include "common/desktop/about_dialog.h"

#include <QDesktopServices>
#include <QSysInfo>

#include "version.h"
#include "base/logging.h"
#include "common/desktop/diagnostics.h"
#include "common/desktop/ui_about_dialog.h"

#include <aom/aom_codec.h>
#include <asio/version.hpp>
#include <curl/curl.h>
#include <dav1d/dav1d.h>
#include <enet/enet.h>
#include <google/protobuf/stubs/common.h>
#include <libyuv.h>
#include <openssl/crypto.h>
#include <opus_defines.h>
#include <sqlite3.h>
#include <vpx/vpx_codec.h>
#include <zstd.h>

namespace {

const char kGplLink[] = "https://www.gnu.org/licenses/gpl.html";
const char kGplTranslationLink[] = "https://www.gnu.org/licenses/translations.html";
const char kHomeLink[] = "https://aspia.org";
const char kGitHubLink[] = "https://github.com/dchapyshev/aspia";

const char* kDevelopers[] = { "Dmitry Chapyshev (dmitry@aspia.ru)" };

const char* kTranslators[] =
{
    "Dmitry Chapyshev (Russian)",
    "Felipe Borela (Portuguese Brazilian)",
    "Giuseppe Bogetti (Italian)",
    "Gregor Doroschenko (German)",
    "Lyhyrda Myhaylo (Ukrainian)",
    "Mark Jansen (Dutch)",
    "Shun-An Lee (Chinese (Taiwan))",
    "Wang Qiang (Chinese (China))"
};

const char* kThirdParty[] =
{
    "asio &copy; 2003-2018 Christopher M. Kohlhoff; Boost Software License 1.0",
    "curl &copy; 1996-2022 Daniel Stenberg, and many contributors; CURL License",
    "dav1d &copy; 2018-2025 VideoLAN and dav1d authors; BSD 2-Clause License",
    "enet &copy; 2002-2024 Lee Salzman; MIT License",
    "libaom &copy; 2016, Alliance for Open Media; BSD 2-Clause License",
    "libvpx &copy; 2010, The WebM Project authors; BSD 3-Clause License",
    "libvterm &copy; 2008 Paul Evans; MIT License",
    "libwebm &copy; 2010, Google Inc.; BSD 3-Clause License",
    "libyuv &copy; 2011 The LibYuv Project Authors; BSD 3-Clause License",
    "miniupnpc &copy; 2005-2025 Thomas Bernard; BSD 3-Clause License",
    "nayuki-qr-code-generator &copy; 2022 Project Nayuki; MIT License",
    "openssl &copy; 1998-2018 The OpenSSL Project; Apache License 2.0",
    "opus &copy; 2001-2011 Xiph.Org, Skype Limited, Octasic, Jean-Marc Valin, Timothy B. Terriberry,"
        " CSIRO, Gregory Maxwell, Mark Borgerding, Erik de Castro Lopo; BSD License",
    "protobuf &copy; 2014 Google Inc.; BSD 3-Clause License",
    "qt &copy; 2015 The Qt Company Ltd.; GNU General Public License 3.0",
    "sqlite; Public Domain",
    "zstd &copy; 2016 Yann Collet, Facebook, Inc.; BSD License",

#if defined(Q_OS_MACOS)
    "portaudio &copy; 1999-2000 Ross Bencina and Phil Burk; MIT License",
#endif // defined(Q_OS_MACOS)

#if defined(Q_OS_LINUX) || defined(Q_OS_MACOS)
    "icu &copy; 1991-2026 Unicode, Inc.; ICU License",
#endif // defined(Q_OS_LINUX) || defined(Q_OS_MACOS)

#if defined(Q_OS_LINUX)
    "wayland &copy; 2008-2012 Kristian H&oslash;gsberg, Intel Corporation, Benjamin Franzke, Collabora, Ltd.;"
        " MIT License",
    "wayland-protocols &copy; 2017 Red Hat Inc.; MIT License",
    "wlr-protocols &copy; 2018-2019 Simon Ser, Andri Yngvason; MIT License",
#endif // defined(Q_OS_LINUX)
};

const char* kGraphicsAndFonts[] =
{
    "Icons8; Universal Multimedia License Agreement for Icons8",
    "JetBrains Mono &copy; 2020 The JetBrains Mono Project Authors; SIL Open Font License 1.1",
    "Material Symbols &copy; Google LLC; Apache License 2.0"
};

//--------------------------------------------------------------------------------------------------
QString createList(const QString& title, const char* array[], size_t array_size)
{
    if (!array_size)
        return QString();

    QString list;

    for (size_t i = 0; i < array_size; ++i)
    {
        list.append(QString("&bull; %1").arg(array[i]));
        if (i + 1 != array_size)
            list.append("<br/>");
    }

    return QString("<b>%1</b><br>%2").arg(title, list);
}

} // namespace

//--------------------------------------------------------------------------------------------------
AboutDialog::AboutDialog(const QString& application_name, QWidget* parent)
    : QDialog(parent),
      ui(new Ui::AboutDialog())
{
    LOG(INFO) << "Ctor";
    ui->setupUi(this);

    ui->label_name->setText(application_name);
    ui->label_version->setText(tr("Version: %1 (%2)")
        .arg(ASPIA_VERSION_STRING, QSysInfo::buildCpuArchitecture()));

    QString license =
        QString("%1<br>%2<br><a href='%3'>%3</a>")
        .arg(tr("Aspia is free software released under GNU General Public License 3."),
             tr("You can get a copy of license here:"),
             kGplLink);

    QString license_translation =
        QString("%1<br><a href='%2'>%2</a>")
        .arg(tr("You can also get a translation of GNU GPL license here:"), kGplTranslationLink);

    QString links =
        QString("<b>%1</b><br>%2 <a href='%3'>%3</a><br>%4 <a href='%5'>%5</a>")
        .arg(tr("Links"),
             tr("Home page:"), kHomeLink,
             tr("GitHub page:"), kGitHubLink);

    QString developers =
        createList(tr("Developers"), kDevelopers, std::size(kDevelopers));
    QString translators =
        createList(tr("Translators"), kTranslators, std::size(kTranslators));
    QString third_party =
        createList(tr("Third-party components"), kThirdParty, std::size(kThirdParty));
    QString graphics_and_fonts =
        createList(tr("Graphics and fonts"), kGraphicsAndFonts, std::size(kGraphicsAndFonts));

    QString html;

    html += "<html><body>";
    html += "<p>" + license + "</p>";
    html += "<p>" + license_translation + "</p>";
    html += "<p>" + links + "</p>";
    html += "<p>" + developers + "</p>";
    html += "<p>" + translators + "</p>";
    html += "<p>" + third_party + "</p>";
    html += "<p>" + graphics_and_fonts + "</p>";
    html += "</body><html>";

    ui->text_edit->setHtml(html);

    QTextBrowser* service = ui->text_service;

    connect(service, &QTextBrowser::anchorClicked, this, [](const QUrl& url)
    {
        QDesktopServices::openUrl(url);
    });

    QString service_html;

    service_html += "<html><body>";

    service_html += "<p><b>" + tr("Application") + "</b><br>"
        + QString("&bull; %1<br>").arg(tr("Path: %1").arg(QApplication::applicationFilePath()))
        + QString("&bull; %1<br>").arg(tr("Logging directory: %1")
            .arg(QString("<a href='file:///%1'>%1</a>").arg(loggingDirectory())))
        + QString("&bull; %1").arg(tr("Logging file: %1")
            .arg(QString("<a href='file:///%1'>%1</a>").arg(loggingFile())))
        + "</p>";

#if defined(GIT_CURRENT_BRANCH) && defined(GIT_COMMIT_HASH)
    service_html += "<p><b>" + tr("Build Information") + "</b><br>"
        + QString("&bull; %1<br>").arg(tr("Git branch: %1")
            .arg(QString("<a href='%1/tree/%2'>%2</a>").arg(kGitHubLink, GIT_CURRENT_BRANCH)))
        + QString("&bull; %1").arg(tr("Git commit: %1")
            .arg(QString("<a href='%1/commit/%2'>%2</a>").arg(kGitHubLink, GIT_COMMIT_HASH)))
        + "</p>";
#endif

    service_html += "<p><b>" + tr("Compilation") + "</b><br>"
        + QString("&bull; %1<br>").arg(tr("Compilation date: %1").arg(__DATE__))
        + QString("&bull; %1").arg(tr("Compilation time: %1").arg(__TIME__))
        + "</p>";

    QStringList problems;

    auto add_problem = [&problems](const Diagnostics::Result& result)
    {
        if (result.detected)
            problems.append(QString("&bull; <a style='color:red' href='%1'>%2</a>").arg(result.url, result.name));
    };

    add_problem(Diagnostics::checkZenbleed());

    QString problems_html = tr("No problems detected");
    if (!problems.isEmpty())
        problems_html = "<span style='color:red'>" + problems.join("<br>") + "</span>";

    service_html += "<p><b>" + tr("Detected Problems") + "</b><br>" + problems_html + "</p>";

    QStringList versions;

    auto add_version = [&versions](const char* name, const QString& version)
    {
        versions.append(QString("&bull; %1: %2").arg(name, version));
    };

    add_version("asio", QString("%1.%2.%3")
        .arg(ASIO_VERSION / 100000).arg(ASIO_VERSION / 100 % 1000).arg(ASIO_VERSION % 100));
    add_version("curl", curl_version());
    add_version("dav1d", dav1d_version());
    add_version("enet", QString("%1.%2.%3")
        .arg(ENET_VERSION_MAJOR).arg(ENET_VERSION_MINOR).arg(ENET_VERSION_PATCH));

    add_version("libaom", aom_codec_version_str());
    add_version("libvpx", vpx_codec_version_str());
    add_version("libyuv", QString::number(LIBYUV_VERSION));
    add_version("openssl", OpenSSL_version(OPENSSL_VERSION));
    add_version("opus", opus_get_version_string());

    QString protobuf_version =
        QString::fromStdString(google::protobuf::internal::VersionString(GOOGLE_PROTOBUF_VERSION));
    add_version("protobuf", protobuf_version);

    add_version("qt", qVersion());
    add_version("sqlite", SQLITE_VERSION);
    add_version("zstd", ZSTD_versionString());

    service_html += "<p><b>" + tr("Version Information") + "</b><br>"
        + versions.join("<br>") + "</p>";
    service_html += "</body></html>";

    service->setHtml(service_html);

    connect(ui->push_button_donate, &QPushButton::clicked, this, []()
    {
        LOG(INFO) << "[ACTION] Donate button clicked";
        QDesktopServices::openUrl(QUrl("https://aspia.org/donate"));
    });

    connect(ui->push_button_close, &QPushButton::clicked, this, [this]()
    {
        LOG(INFO) << "[ACTION] Close button clicked";
        close();
    });
}

//--------------------------------------------------------------------------------------------------
AboutDialog::~AboutDialog()
{
    LOG(INFO) << "Dtor";
}
