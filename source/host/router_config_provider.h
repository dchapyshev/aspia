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

#ifndef HOST_ROUTER_CONFIG_PROVIDER_H
#define HOST_ROUTER_CONFIG_PROVIDER_H

#include "host/router_manager.h"

#if defined(Q_OS_WINDOWS)
#include "host/win/portable_package.h"
#endif // defined(Q_OS_WINDOWS)

class Database;

class DatabaseConfigProvider final : public RouterManager::ConfigProvider
{
public:
    explicit DatabaseConfigProvider(Database& database);
    ~DatabaseConfigProvider() final;

    // RouterManager::ConfigProvider implementation.
    bool isPortable() const final;
    Address routerAddress() const final;
    QByteArray routerPublicKey() const final;
    bool setRouterPublicKey(const QByteArray& key) final;
    ProxySettings proxySettings() const final;
    bool oneTimePassword() const final;
    quint32 oneTimePasswordCharacters() const final;
    int oneTimePasswordLength() const final;
    MilliSeconds oneTimePasswordExpire() const final;
    QByteArray hostKey() const final;
    bool setHostKey(const QByteArray& key) final;
    SecureByteArray mlkemSeed() final;
    QVector<User> userList() const final;
    Database::PasswordProtection passwordProtectionState() const final;
    SharedPointer<UserList> createUserList() const final;

private:
    Database& database_;

    Q_DISABLE_COPY_MOVE(DatabaseConfigProvider)
};

#if defined(Q_OS_WINDOWS)
class PortableConfigProvider final : public RouterManager::ConfigProvider
{
public:
    PortableConfigProvider();
    ~PortableConfigProvider() final;

    // RouterManager::ConfigProvider implementation.
    bool isPortable() const final;
    Address routerAddress() const final;
    QByteArray routerPublicKey() const final;
    bool setRouterPublicKey(const QByteArray& key) final;
    ProxySettings proxySettings() const final;
    bool oneTimePassword() const final;
    quint32 oneTimePasswordCharacters() const final;
    int oneTimePasswordLength() const final;
    MilliSeconds oneTimePasswordExpire() const final;
    QByteArray hostKey() const final;
    bool setHostKey(const QByteArray& key) final;
    SecureByteArray mlkemSeed() final;
    QVector<User> userList() const final;
    Database::PasswordProtection passwordProtectionState() const final;
    SharedPointer<UserList> createUserList() const final;

private:
    PortablePackage::Settings settings_;

    Q_DISABLE_COPY_MOVE(PortableConfigProvider)
};
#endif // defined(Q_OS_WINDOWS)

#endif // HOST_ROUTER_CONFIG_PROVIDER_H
