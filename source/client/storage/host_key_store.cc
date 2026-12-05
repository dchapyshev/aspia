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


#include "client/storage/host_key_store.h"

#include "base/logging.h"
#include "base/peer/host_id.h"
#include "base/sql/sql_query.h"

namespace {

//--------------------------------------------------------------------------------------------------
HostId routerHostId(const HostConfig& host)
{
    if (host.entryId() > 0 || !isHostId(host.address()))
        return kInvalidHostId;

    const HostId host_id = stringToHostId(host.address());
    if (isTempHostId(host_id))
        return kInvalidHostId;

    return host_id;
}

} // namespace

//--------------------------------------------------------------------------------------------------
HostKeyStore::HostKeyStore(Database& db)
    : DatabaseStore(db)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
QByteArray HostKeyStore::find(const HostConfig& host) const
{
    if (!isValid())
    {
        LOG(ERROR) << "Database is not valid";
        return QByteArray();
    }

    std::optional<SqlQuery> query;

    if (host.entryId() > 0)
    {
        query.emplace(db(), "SELECT k.mlkem_public_key FROM local_host_keys k "
                            "JOIN local_hosts h ON h.id=k.local_host_id "
                            "WHERE k.local_host_id=? AND h.sync_state=0");
        query->addInt64(host.entryId());
    }
    else
    {
        const HostId host_id = routerHostId(host);
        if (host_id == kInvalidHostId)
            return QByteArray();

        query.emplace(db(), "SELECT mlkem_public_key FROM router_host_keys WHERE host_id=?");
        query->addUInt64(host_id);
    }

    const SqlQuery::StepResult step = query->next();
    if (step == SqlQuery::StepResult::FAILED)
    {
        LOG(ERROR) << "Unable to execute query:" << db().lastError();
        return QByteArray();
    }

    if (step != SqlQuery::StepResult::ROW)
        return QByteArray();

    return query->columnBlob(0);
}

//--------------------------------------------------------------------------------------------------
bool HostKeyStore::save(const HostConfig& host, const QByteArray& public_key)
{
    if (!isValid())
    {
        LOG(ERROR) << "Database is not valid";
        return false;
    }

    if (public_key.isEmpty())
    {
        LOG(ERROR) << "Empty public key";
        return false;
    }

    std::optional<SqlQuery> query;

    if (host.entryId() > 0)
    {
        query.emplace(db(), "INSERT OR REPLACE INTO local_host_keys (local_host_id, mlkem_public_key) "
                            "SELECT id, ? FROM local_hosts WHERE id=? AND sync_state=0");
        query->addBlob(public_key);
        query->addInt64(host.entryId());
    }
    else
    {
        const HostId host_id = routerHostId(host);
        if (host_id == kInvalidHostId)
            return true;

        query.emplace(db(), "INSERT OR REPLACE INTO router_host_keys (host_id, mlkem_public_key) "
                            "VALUES (?, ?)");
        query->addUInt64(host_id);
        query->addBlob(public_key);
    }

    if (!query->exec())
    {
        LOG(ERROR) << "Unable to execute query:" << db().lastError();
        return false;
    }

    if (db().changes() == 0)
    {
        LOG(ERROR) << "Local host" << host.entryId() << "not found";
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool HostKeyStore::remove(const HostConfig& host)
{
    if (!isValid())
    {
        LOG(ERROR) << "Database is not valid";
        return false;
    }

    std::optional<SqlQuery> query;

    if (host.entryId() > 0)
    {
        query.emplace(db(), "DELETE FROM local_host_keys WHERE local_host_id=?");
        query->addInt64(host.entryId());
    }
    else
    {
        const HostId host_id = routerHostId(host);
        if (host_id == kInvalidHostId)
            return true;

        query.emplace(db(), "DELETE FROM router_host_keys WHERE host_id=?");
        query->addUInt64(host_id);
    }

    if (!query->exec())
    {
        LOG(ERROR) << "Unable to execute query:" << db().lastError();
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool HostKeyStore::removeRouterHostKeys()
{
    if (!isValid())
    {
        LOG(ERROR) << "Database is not valid";
        return false;
    }

    if (!db().exec("DELETE FROM router_host_keys"))
    {
        LOG(ERROR) << "Unable to remove the keys of router hosts:" << db().lastError();
        return false;
    }

    LOG(INFO) << "Keys of router hosts are removed";
    return true;
}
