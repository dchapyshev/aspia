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

#include "router/settings.h"

#include "base/build_config.h"
#include "base/logging.h"
#include "base/crypto/secure_byte_array.h"
#include "base/crypto/secure_string.h"
#include "base/files/base_paths.h"
#include "base/net/net_utils.h"
#include "base/update/update_channel.h"
#include "proto/router_constants.h"

namespace {

using namespace Qt::StringLiterals;

// The literals hold their bytes statically, so naming a section costs no allocation.
const QByteArray kClientSection = "client"_ba;
const QByteArray kHostSection = "host"_ba;
const QByteArray kRelaySection = "relay"_ba;
const QByteArray kRouterSection = "router"_ba;
const QByteArray kSmtpSection = "smtp"_ba;
const QByteArray kStunSection = "stun"_ba;
const QByteArray kUpdateSection = "update"_ba;
const QByteArray kUpdateMirrorSection = "update_mirror"_ba;

const QByteArray kListenInterfaceKey = "listen_interface"_ba;
const QByteArray kMlkemSeedKey = "mlkem_seed"_ba;
const QByteArray kWhiteListKey = "white_list"_ba;

// A semicolon starts a comment in an ini file.
constexpr auto kWhiteListSeparator = ',';

constexpr int kDefaultAccessLogDays = 45;
constexpr int kDefaultDeviceTokenDays = 14;
constexpr int kDefaultCheckIntervalHours = 24;
constexpr int kDefaultMaxConcurrentUpdates = 3;

constexpr quint16 kDefaultSmtpPort = 587;
constexpr Settings::SmtpSecurity kDefaultSmtpSecurity = Settings::SmtpSecurity::STARTTLS;

std::unique_ptr<const Settings> g_instance;

//--------------------------------------------------------------------------------------------------
const char* smtpSecurityName(Settings::SmtpSecurity security)
{
    switch (security)
    {
        case Settings::SmtpSecurity::NONE: return "none";
        case Settings::SmtpSecurity::STARTTLS: return "starttls";
        case Settings::SmtpSecurity::TLS: return "tls";
    }

    return "starttls";
}

//--------------------------------------------------------------------------------------------------
bool isValidWhiteListEntry(const QString& entry)
{
    if (NetUtils::isValidIpAddress(entry))
        return true;
    return NetUtils::isValidSubnet(entry);
}

//--------------------------------------------------------------------------------------------------
QString configFilePath()
{
    // The override lets tests and unusual deployments point the router at their own file.
    QString file_path = qEnvironmentVariable("ASPIA_ROUTER_CONFIG_FILE");
    if (!file_path.isEmpty())
        return file_path;

    return BasePaths::appConfigDir() + "/router.conf";
}

} // namespace
//--------------------------------------------------------------------------------------------------
Settings::Settings()
    // The file carries private keys, so no one but its owner may read it. Qt maps the permissions
    // to file modes only on posix; on windows the file is guarded by the ACL of its directory.
    : ini_(configFilePath(), QFileDevice::ReadOwner | QFileDevice::WriteOwner)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
Settings::~Settings() = default;

//--------------------------------------------------------------------------------------------------
// static
void Settings::load()
{
    g_instance = std::make_unique<const Settings>();
}

//--------------------------------------------------------------------------------------------------
// static
const Settings& Settings::instance()
{
    CHECK(g_instance) << "The configuration is not loaded";
    return *g_instance;
}

//--------------------------------------------------------------------------------------------------
QString Settings::filePath()
{
    return ini_.filePath();
}

//--------------------------------------------------------------------------------------------------
bool Settings::isEmpty() const
{
    return ini_.isEmpty();
}

//--------------------------------------------------------------------------------------------------
bool Settings::hasError() const
{
    return ini_.hasErrors();
}

//--------------------------------------------------------------------------------------------------
void Settings::reset()
{
    setHostPort(kDefaultRouterHostTcpPort);
    setClientPort(kDefaultRouterClientTcpPort);
    setRelayPort(kDefaultRouterRelayTcpPort);
    setUpdateMirrorPort(kDefaultRouterUpdateTcpPort);
    setClientListenInterface(QString());
    setHostListenInterface(QString());
    setRelayListenInterface(QString());
    setStunListenInterface(QString());
    setUpdateMirrorListenInterface(QString());
    setHostPrivateKey(SecureByteArray());
    setClientMlkemSeed(SecureByteArray());
    setHostMlkemSeed(SecureByteArray());
    setRelayMlkemSeed(SecureByteArray());
    setClientWhiteList(WhiteList());
    setHostWhiteList(WhiteList());
    setRelayWhiteList(WhiteList());
    setEnableStun(true);
    setStunPort(kDefaultStunPort);
    setAccessLogDays(kDefaultAccessLogDays);
    setDeviceTokenDays(kDefaultDeviceTokenDays);
    setSmtpServer(QString());
    setSmtpPort(kDefaultSmtpPort);
    setSmtpSecurity(kDefaultSmtpSecurity);
    setSmtpUser(QString());
    setSmtpPassword(SecureString());
    setSmtpFrom(QString());
    setUpdateAddress(QString());
    setUpdateChannel(kStableUpdateChannel);
    setUpdateMirrorOffline(false);
    setUpdateMirrorCheckIntervalHours(kDefaultCheckIntervalHours);
    setUpdateMirrorLeastStableChannel(kStableUpdateChannel);
    setUpdateMirrorMaxConcurrentUpdates(kDefaultMaxConcurrentUpdates);
}

//--------------------------------------------------------------------------------------------------
bool Settings::sync()
{
    return ini_.sync();
}

//--------------------------------------------------------------------------------------------------
void Settings::setHostPort(quint16 port)
{
    ini_.setUInt16Value(kHostSection, "port", port);
}

//--------------------------------------------------------------------------------------------------
quint16 Settings::hostPort() const
{
    return ini_.uint16Value(kHostSection, "port", kDefaultRouterHostTcpPort);
}

//--------------------------------------------------------------------------------------------------
void Settings::setClientPort(quint16 port)
{
    ini_.setUInt16Value(kClientSection, "port", port);
}

//--------------------------------------------------------------------------------------------------
quint16 Settings::clientPort() const
{
    return ini_.uint16Value(kClientSection, "port", kDefaultRouterClientTcpPort);
}

//--------------------------------------------------------------------------------------------------
void Settings::setRelayPort(quint16 port)
{
    ini_.setUInt16Value(kRelaySection, "port", port);
}

//--------------------------------------------------------------------------------------------------
quint16 Settings::relayPort() const
{
    return ini_.uint16Value(kRelaySection, "port", kDefaultRouterRelayTcpPort);
}

//--------------------------------------------------------------------------------------------------
void Settings::setUpdateMirrorPort(quint16 port)
{
    ini_.setUInt16Value(kUpdateMirrorSection, "port", port);
}

//--------------------------------------------------------------------------------------------------
quint16 Settings::updateMirrorPort() const
{
    return ini_.uint16Value(kUpdateMirrorSection, "port", kDefaultRouterUpdateTcpPort);
}

//--------------------------------------------------------------------------------------------------
void Settings::setClientListenInterface(const QString& iface)
{
    setListenInterface(kClientSection, iface);
}

//--------------------------------------------------------------------------------------------------
QString Settings::clientListenInterface() const
{
    return listenInterface(kClientSection);
}

//--------------------------------------------------------------------------------------------------
void Settings::setHostListenInterface(const QString& iface)
{
    setListenInterface(kHostSection, iface);
}

//--------------------------------------------------------------------------------------------------
QString Settings::hostListenInterface() const
{
    return listenInterface(kHostSection);
}

//--------------------------------------------------------------------------------------------------
void Settings::setRelayListenInterface(const QString& iface)
{
    setListenInterface(kRelaySection, iface);
}

//--------------------------------------------------------------------------------------------------
QString Settings::relayListenInterface() const
{
    return listenInterface(kRelaySection);
}

//--------------------------------------------------------------------------------------------------
void Settings::setStunListenInterface(const QString& iface)
{
    setListenInterface(kStunSection, iface);
}

//--------------------------------------------------------------------------------------------------
QString Settings::stunListenInterface() const
{
    return listenInterface(kStunSection);
}

//--------------------------------------------------------------------------------------------------
void Settings::setUpdateMirrorListenInterface(const QString& iface)
{
    setListenInterface(kUpdateMirrorSection, iface);
}

//--------------------------------------------------------------------------------------------------
QString Settings::updateMirrorListenInterface() const
{
    return listenInterface(kUpdateMirrorSection);
}

//--------------------------------------------------------------------------------------------------
void Settings::setHostPrivateKey(const SecureByteArray& private_key)
{
    ini_.setBinaryValue(kHostSection, "private_key", private_key.toByteArray());
}

//--------------------------------------------------------------------------------------------------
std::optional<SecureByteArray> Settings::hostPrivateKey() const
{
    if (ini_.stringValue(kHostSection, "private_key").isEmpty())
        return std::nullopt;

    return SecureByteArray(ini_.binaryValue(kHostSection, "private_key"));
}

//--------------------------------------------------------------------------------------------------
void Settings::setClientMlkemSeed(const SecureByteArray& seed)
{
    ini_.setBinaryValue(kClientSection, kMlkemSeedKey, seed.toByteArray());
}

//--------------------------------------------------------------------------------------------------
std::optional<SecureByteArray> Settings::clientMlkemSeed() const
{
    if (ini_.stringValue(kClientSection, kMlkemSeedKey).isEmpty())
        return std::nullopt;

    return SecureByteArray(ini_.binaryValue(kClientSection, kMlkemSeedKey));
}

//--------------------------------------------------------------------------------------------------
void Settings::setHostMlkemSeed(const SecureByteArray& seed)
{
    ini_.setBinaryValue(kHostSection, kMlkemSeedKey, seed.toByteArray());
}

//--------------------------------------------------------------------------------------------------
std::optional<SecureByteArray> Settings::hostMlkemSeed() const
{
    if (ini_.stringValue(kHostSection, kMlkemSeedKey).isEmpty())
        return std::nullopt;

    return SecureByteArray(ini_.binaryValue(kHostSection, kMlkemSeedKey));
}

//--------------------------------------------------------------------------------------------------
void Settings::setRelayMlkemSeed(const SecureByteArray& seed)
{
    ini_.setBinaryValue(kRelaySection, kMlkemSeedKey, seed.toByteArray());
}

//--------------------------------------------------------------------------------------------------
std::optional<SecureByteArray> Settings::relayMlkemSeed() const
{
    if (ini_.stringValue(kRelaySection, kMlkemSeedKey).isEmpty())
        return std::nullopt;

    return SecureByteArray(ini_.binaryValue(kRelaySection, kMlkemSeedKey));
}

//--------------------------------------------------------------------------------------------------
void Settings::setClientWhiteList(const WhiteList& list)
{
    setWhiteList(kClientSection, list);
}

//--------------------------------------------------------------------------------------------------
Settings::WhiteList Settings::clientWhiteList() const
{
    return whiteList(kClientSection);
}

//--------------------------------------------------------------------------------------------------
void Settings::setHostWhiteList(const WhiteList& list)
{
    setWhiteList(kHostSection, list);
}

//--------------------------------------------------------------------------------------------------
Settings::WhiteList Settings::hostWhiteList() const
{
    return whiteList(kHostSection);
}

//--------------------------------------------------------------------------------------------------
void Settings::setRelayWhiteList(const WhiteList& list)
{
    setWhiteList(kRelaySection, list);
}

//--------------------------------------------------------------------------------------------------
Settings::WhiteList Settings::relayWhiteList() const
{
    return whiteList(kRelaySection);
}

//--------------------------------------------------------------------------------------------------
void Settings::setSeedKey(const QByteArray &seed_key)
{
    ini_.setBinaryValue(kRouterSection, "seed_key", seed_key);
}

//--------------------------------------------------------------------------------------------------
QByteArray Settings::seedKey() const
{
    return ini_.binaryValue(kRouterSection, "seed_key");
}

//--------------------------------------------------------------------------------------------------
void Settings::setEnableStun(bool enable)
{
    ini_.setBooleanValue(kStunSection, "enabled", enable);
}

//--------------------------------------------------------------------------------------------------
bool Settings::isStunEnabled() const
{
    return ini_.booleanValue(kStunSection, "enabled", true);
}

//--------------------------------------------------------------------------------------------------
void Settings::setStunPort(quint16 port)
{
    ini_.setUInt16Value(kStunSection, "port", port);
}

//--------------------------------------------------------------------------------------------------
quint16 Settings::stunPort() const
{
    return ini_.uint16Value(kStunSection, "port", kDefaultStunPort);
}

//--------------------------------------------------------------------------------------------------
void Settings::setAccessLogDays(int days)
{
    ini_.setInt32Value(kRouterSection, "access_log_days", days);
}

//--------------------------------------------------------------------------------------------------
int Settings::accessLogDays() const
{
    static constexpr qint64 kMinAccessLogDays = 1;
    static constexpr qint64 kMaxAccessLogDays = 365;

    const qint64 days = ini_.int64Value(kRouterSection, "access_log_days", kDefaultAccessLogDays);
    const qint64 clamped = std::clamp(days, kMinAccessLogDays, kMaxAccessLogDays);
    if (clamped != days)
        LOG(WARNING) << "Access log days" << days << "out of range, using" << clamped;

    return static_cast<int>(clamped);
}

//--------------------------------------------------------------------------------------------------
void Settings::setDeviceTokenDays(int days)
{
    ini_.setInt32Value(kRouterSection, "device_token_days", days);
}

//--------------------------------------------------------------------------------------------------
int Settings::deviceTokenDays() const
{
    const qint64 days = ini_.int64Value(kRouterSection, "device_token_days", kDefaultDeviceTokenDays);
    const qint64 clamped = std::clamp<qint64>(
        days, proto::router::kMinDeviceTokenDays, proto::router::kMaxDeviceTokenDays);
    if (clamped != days)
        LOG(WARNING) << "Device token days" << days << "out of range, using" << clamped;

    return static_cast<int>(clamped);
}

//--------------------------------------------------------------------------------------------------
void Settings::setSmtpServer(const QString& server)
{
    ini_.setStringValue(kSmtpSection, "server", server);
}

//--------------------------------------------------------------------------------------------------
QString Settings::smtpServer() const
{
    return ini_.stringValue(kSmtpSection, "server");
}

//--------------------------------------------------------------------------------------------------
void Settings::setSmtpPort(quint16 port)
{
    ini_.setUInt16Value(kSmtpSection, "port", port);
}

//--------------------------------------------------------------------------------------------------
quint16 Settings::smtpPort() const
{
    return ini_.uint16Value(kSmtpSection, "port", kDefaultSmtpPort);
}

//--------------------------------------------------------------------------------------------------
void Settings::setSmtpSecurity(SmtpSecurity security)
{
    ini_.setStringValue(kSmtpSection, "security", smtpSecurityName(security));
}

//--------------------------------------------------------------------------------------------------
Settings::SmtpSecurity Settings::smtpSecurity() const
{
    const QString value = ini_.stringValue(kSmtpSection, "security", smtpSecurityName(kDefaultSmtpSecurity));

    for (SmtpSecurity security : { SmtpSecurity::NONE, SmtpSecurity::STARTTLS, SmtpSecurity::TLS })
    {
        if (value == smtpSecurityName(security))
            return security;
    }

    LOG(WARNING) << "Unknown SMTP security" << value << "is replaced by" << smtpSecurityName(kDefaultSmtpSecurity);
    return kDefaultSmtpSecurity;
}

//--------------------------------------------------------------------------------------------------
void Settings::setSmtpUser(const QString& user)
{
    ini_.setStringValue(kSmtpSection, "user", user);
}

//--------------------------------------------------------------------------------------------------
QString Settings::smtpUser() const
{
    return ini_.stringValue(kSmtpSection, "user");
}

//--------------------------------------------------------------------------------------------------
void Settings::setSmtpPassword(const SecureString& password)
{
    ini_.setStringValue(kSmtpSection, "password", password.toString());
}

//--------------------------------------------------------------------------------------------------
SecureString Settings::smtpPassword() const
{
    return SecureString(ini_.stringValue(kSmtpSection, "password"));
}

//--------------------------------------------------------------------------------------------------
void Settings::setSmtpFrom(const QString& address)
{
    ini_.setStringValue(kSmtpSection, "from", address);
}

//--------------------------------------------------------------------------------------------------
QString Settings::smtpFrom() const
{
    return ini_.stringValue(kSmtpSection, "from");
}

//--------------------------------------------------------------------------------------------------
void Settings::setUpdateAddress(const QString& address)
{
    ini_.setStringValue(kUpdateSection, "address", address);
}

//--------------------------------------------------------------------------------------------------
QString Settings::updateAddress() const
{
    QString address = ini_.stringValue(kUpdateSection, "address");
    while (address.endsWith('/'))
        address.chop(1);

    return address.isEmpty() ? QString(kUpdateServer) : address;
}

//--------------------------------------------------------------------------------------------------
void Settings::setUpdateChannel(const QString& channel)
{
    ini_.setStringValue(kUpdateSection, "channel", channel);
}

//--------------------------------------------------------------------------------------------------
QString Settings::updateChannel() const
{
    const QString channel = ini_.stringValue(kUpdateSection, "channel", kStableUpdateChannel);
    if (!UpdateChannel::isValid(channel))
    {
        LOG(WARNING) << "Unknown update channel" << channel << ", using" << kStableUpdateChannel;
        return kStableUpdateChannel;
    }

    return channel;
}

//--------------------------------------------------------------------------------------------------
void Settings::setUpdateMirrorOffline(bool offline)
{
    ini_.setBooleanValue(kUpdateMirrorSection, "offline", offline);
}

//--------------------------------------------------------------------------------------------------
bool Settings::isUpdateMirrorOffline() const
{
    return ini_.booleanValue(kUpdateMirrorSection, "offline", false);
}

//--------------------------------------------------------------------------------------------------
void Settings::setUpdateMirrorCheckIntervalHours(int hours)
{
    ini_.setInt32Value(kUpdateMirrorSection, "check_interval_hours", hours);
}

//--------------------------------------------------------------------------------------------------
int Settings::updateMirrorCheckIntervalHours() const
{
    static constexpr qint64 kMinHours = 1;
    static constexpr qint64 kMaxHours = 24;

    const qint64 hours = ini_.int64Value(kUpdateMirrorSection, "check_interval_hours", kDefaultCheckIntervalHours);
    const qint64 clamped = std::clamp(hours, kMinHours, kMaxHours);
    if (clamped != hours)
        LOG(WARNING) << "Update check interval" << hours << "out of range, using" << clamped;

    return static_cast<int>(clamped);
}

//--------------------------------------------------------------------------------------------------
void Settings::setUpdateMirrorLeastStableChannel(const QString& channel)
{
    ini_.setStringValue(kUpdateMirrorSection, "least_stable_channel", channel);
}

//--------------------------------------------------------------------------------------------------
QString Settings::updateMirrorLeastStableChannel() const
{
    const QString channel = ini_.stringValue(kUpdateMirrorSection, "least_stable_channel", kStableUpdateChannel);
    if (!UpdateChannel::isValid(channel))
    {
        LOG(WARNING) << "Unknown least stable channel" << channel << ", using" << kStableUpdateChannel;
        return kStableUpdateChannel;
    }

    return channel;
}

//--------------------------------------------------------------------------------------------------
void Settings::setUpdateMirrorMaxConcurrentUpdates(int count)
{
    ini_.setInt32Value(kUpdateMirrorSection, "max_concurrent_updates", count);
}

//--------------------------------------------------------------------------------------------------
int Settings::updateMirrorMaxConcurrentUpdates() const
{
    static constexpr qint64 kMinCount = 1;
    static constexpr qint64 kMaxCount = 10;

    const qint64 count = ini_.int64Value(kUpdateMirrorSection, "max_concurrent_updates", kDefaultMaxConcurrentUpdates);
    const qint64 clamped = std::clamp(count, kMinCount, kMaxCount);
    if (clamped != count)
        LOG(WARNING) << "Concurrent updates" << count << "out of range, using" << clamped;

    return static_cast<int>(clamped);
}

//--------------------------------------------------------------------------------------------------
void Settings::setListenInterface(const QByteArray& section, const QString& iface)
{
    ini_.setStringValue(section, kListenInterfaceKey, iface);
}

//--------------------------------------------------------------------------------------------------
QString Settings::listenInterface(const QByteArray& section) const
{
    return ini_.stringValue(section, kListenInterfaceKey);
}

//--------------------------------------------------------------------------------------------------
void Settings::setWhiteList(const QByteArray& section, const WhiteList& value)
{
    WhiteList result;

    for (const auto& entry : value)
    {
        const QString trimmed_entry = entry.trimmed();

        if (isValidWhiteListEntry(trimmed_entry))
        {
            result.append(trimmed_entry);
        }
        else
        {
            LOG(ERROR) << "Invalid IP address or subnet" << entry << "in section" << section;
        }
    }

    ini_.setStringValue(section, kWhiteListKey, result.join(kWhiteListSeparator));
}

//--------------------------------------------------------------------------------------------------
Settings::WhiteList Settings::whiteList(const QByteArray& section) const
{
    WhiteList result = ini_.stringValue(section, kWhiteListKey)
        .split(kWhiteListSeparator, Qt::SkipEmptyParts);

    auto it = result.begin();
    while (it != result.end())
    {
        *it = it->trimmed();

        if (isValidWhiteListEntry(*it))
        {
            ++it;
        }
        else
        {
            LOG(ERROR) << "Invalid IP address or subnet" << *it << "in section" << section;
            it = result.erase(it);
        }
    }

    return result;
}
