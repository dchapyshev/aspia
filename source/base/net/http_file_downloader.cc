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

#include "base/net/http_file_downloader.h"

#include "base/logging.h"
#include "base/net/curl_util.h"

namespace {

// A package is large and the link can be slow, so a deadline for the whole transfer would cut off
// downloads that are merely slow. What is dropped is a transfer that has stopped moving.
const long kConnectTimeout = 30; // Seconds.
const long kMinSpeed = 1024; // Bytes per second.
const long kMinSpeedTime = 60; // Seconds.

} // namespace

//--------------------------------------------------------------------------------------------------
HttpFileDownloader::HttpFileDownloader(const QString& url, const QString& file_path, QObject* parent)
    : QThread(parent),
      url_(url),
      file_path_(file_path)
{
    LOG(INFO) << "Ctor";
}

//--------------------------------------------------------------------------------------------------
HttpFileDownloader::~HttpFileDownloader()
{
    LOG(INFO) << "Dtor";
    interrupted_.store(true, std::memory_order_relaxed);
    wait();
}

//--------------------------------------------------------------------------------------------------
void HttpFileDownloader::setProxy(const ProxySettings& proxy)
{
    proxy_ = proxy;
}

//--------------------------------------------------------------------------------------------------
void HttpFileDownloader::setMaxFileSize(qint64 max_size)
{
    CHECK(max_size >= 0);
    max_file_size_ = max_size;
}

//--------------------------------------------------------------------------------------------------
static int debugFunc(
    CURL* /* handle */, curl_infotype type, char* data, size_t size, void* /* clientp */)
{
    switch (type)
    {
        case CURLINFO_TEXT:
        {
            std::string_view message(data, size);

            if (message.ends_with("\n"))
                message = message.substr(0, message.size() - 1);
            if (message.ends_with("\r"))
                message = message.substr(0, message.size() - 1);

            LOG(INFO) << message;
        }
        break;

        default:
            break;
    }

    return 0;
}

//--------------------------------------------------------------------------------------------------
void HttpFileDownloader::run()
{
    if (proxy_.enabled)
    {
        LOG(INFO) << "Starting http file downloader:" << url_ << "through" << proxy_.type << "proxy"
                  << proxy_.address << ":" << proxy_.port;
    }
    else
    {
        LOG(INFO) << "Starting http file downloader:" << url_;
    }

    ScopedCURL curl;
    if (!curl.setProxy(proxy_))
    {
        emit sig_downloadError(QString::fromLatin1(curl_easy_strerror(CURLE_COULDNT_RESOLVE_PROXY)));
        return;
    }

    file_.setFileName(file_path_);
    if (!file_.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        LOG(ERROR) << "Unable to open file:" << file_.errorString();
        emit sig_downloadError(file_.errorString());
        return;
    }

    QByteArray url = url_.toUtf8();

    curl_easy_setopt(curl.get(), CURLOPT_URL, url.data());
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0);
    curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 15);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, kConnectTimeout);
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_LIMIT, kMinSpeed);
    curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_TIME, kMinSpeedTime);
    curl_easy_setopt(curl.get(), CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(max_file_size_));
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1);
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS_STR, "http,https");

    long verify_peer = 1;
    if (qEnvironmentVariableIsSet("ASPIA_NO_VERIFY_TLS_PEER"))
    {
        LOG(INFO) << "ASPIA_NO_VERIFY_TLS_PEER defined";
        verify_peer = 0;
    }

    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, verify_peer);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeDataCallback);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, this);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, progressCallback);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, this);
    curl_easy_setopt(curl.get(), CURLOPT_VERBOSE, 1);
    curl_easy_setopt(curl.get(), CURLOPT_DEBUGFUNCTION, debugFunc);

    ScopedCURLM multi_curl;
    curl_multi_add_handle(multi_curl.get(), curl.get());

    CURLMcode error_code = CURLM_OK;
    int still_running = 1;

    do
    {
        error_code = curl_multi_perform(multi_curl.get(), &still_running);
        if (!error_code)
        {
            // Wait for activity, timeout or "nothing". The timeout bounds how long a cancel takes.
            error_code = curl_multi_poll(multi_curl.get(), nullptr, 0, 100, nullptr);
        }

        if (error_code)
        {
            LOG(ERROR) << "curl_multi_poll failed:" << curl_multi_strerror(error_code)
                       << "(" << error_code << ")";
            break;
        }

        if (interrupted_.load(std::memory_order_relaxed))
        {
            LOG(INFO) << "Downloading canceled";
            break;
        }
    }
    while (still_running);

    // How the transfer itself ended is a message in the queue of the multi handle, and there is
    // only one transfer in it. Removing the easy handle takes the message away, so it is read first.
    CURLcode result = CURLE_OK;
    int messages_left = 0;
    CURLMsg* message = curl_multi_info_read(multi_curl.get(), &messages_left);

    if (message && message->msg == CURLMSG_DONE)
        result = message->data.result;

    long response_code = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &response_code);

    curl_multi_remove_handle(multi_curl.get(), curl.get());

    // The last written block is flushed by close, so what it could not do is known only after it.
    file_.close();

    qint64 size = file_.size();
    QFileDevice::FileError file_error = file_.error();

    if (!interrupted_.load(std::memory_order_relaxed))
    {
        if (error_code != CURLM_OK)
        {
            emit sig_downloadError(QString::fromLatin1(curl_multi_strerror(error_code)));
        }
        else if (result != CURLE_OK)
        {
            emit sig_downloadError(QString::fromLatin1(curl_easy_strerror(result)));
        }
        else if (response_code != 200)
        {
            emit sig_downloadError(QString("HTTP %1").arg(response_code));
        }
        else if (file_error != QFileDevice::NoError)
        {
            emit sig_downloadError(file_.errorString());
        }
        else
        {
            LOG(INFO) << "Download is finished:" << size << "bytes";
            emit sig_downloadCompleted();
        }
    }

    LOG(INFO) << "run END";
}

//--------------------------------------------------------------------------------------------------
// static
size_t HttpFileDownloader::writeDataCallback(
    void* ptr, size_t size, size_t nmemb, HttpFileDownloader* self)
{
    size_t result = 0;

    if (self)
    {
        if (self->interrupted_.load(std::memory_order_relaxed))
        {
            LOG(INFO) << "Interrupted by user";
            return 0;
        }

        result = size * nmemb;

        if (self->file_.write(reinterpret_cast<char*>(ptr), static_cast<qint64>(result)) !=
            static_cast<qint64>(result))
        {
            LOG(ERROR) << "Unable to write file:" << self->file_.errorString();
            return 0;
        }
    }

    return result;
}

//--------------------------------------------------------------------------------------------------
// static
int HttpFileDownloader::progressCallback(
    HttpFileDownloader* self, curl_off_t dltotal, curl_off_t dlnow, curl_off_t /* ultotal */,
    curl_off_t /* ulnow */)
{
    if (self && !self->interrupted_.load(std::memory_order_relaxed))
    {
        int percentage = 0;
        if (dltotal > 0)
            percentage = static_cast<int>((dlnow * 100) / dltotal);

        emit self->sig_downloadProgress(percentage);
    }

    return 0;
}
