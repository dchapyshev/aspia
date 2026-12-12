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

#include "client/storage/database.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QUuid>

#include "base/logging.h"
#include "base/files/base_paths.h"
#include "base/sql/sql_query.h"
#include "base/sql/sql_transaction.h"
#include "client/storage/credential_store.h"
#include "client/storage/local_group_store.h"
#include "client/storage/local_host_store.h"
#include "client/storage/profile_store.h"
#include "client/storage/router_host_store.h"
#include "client/storage/router_store.h"
#include "client/storage/settings_store.h"
#include "client/storage/sync_store.h"
#include "client/storage/unlock_store.h"
#include "client/storage/user_settings.h"

namespace {

QString g_test_dir_path;
QString g_selected_id;

//--------------------------------------------------------------------------------------------------
QString filePathOf(const QString& id)
{
    const QString dir_path = Database::directoryPath();
    if (dir_path.isEmpty() || id.isEmpty())
        return QString();

    return dir_path + '/' + id + ".db3";
}

//--------------------------------------------------------------------------------------------------
bool migrateTables(SqlDatabase& db)
{
    SqlTransaction transaction(db);
    if (!transaction.begin(SqlTransaction::Mode::IMMEDIATE))
    {
        LOG(ERROR) << "Unable to begin transaction:" << db.lastError();
        return false;
    }

    qint64 version = 0;

    {
        SqlQuery query(db, "PRAGMA user_version");
        if (query.next() != SqlQuery::StepResult::ROW)
        {
            LOG(ERROR) << "Unable to read the version of the schema:" << db.lastError();
            return false;
        }

        version = query.columnInt64(0);
    }

    //----------------------------------------------------------------------------------------------
    // 3.4.x -> 3.5.0
    //----------------------------------------------------------------------------------------------
    if (version < 1)
    {
        if (!db.addColumn("credentials", "sync_state", "INTEGER NOT NULL DEFAULT 0") ||
            !db.addColumn("profiles", "sync_state", "INTEGER NOT NULL DEFAULT 0") ||
            !db.addColumn("router_hosts", "sync_state", "INTEGER NOT NULL DEFAULT 0") ||
            !db.addColumn("local_hosts", "sync_state", "INTEGER NOT NULL DEFAULT 0") ||
            !db.addColumn("local_groups", "data", "BLOB DEFAULT X''") ||
            !db.addColumn("local_groups", "sync_state", "INTEGER NOT NULL DEFAULT 0"))
        {
            return false;
        }

        if (!db.exec("DROP TRIGGER IF EXISTS \"router_hosts_drop_empty\""))
        {
            LOG(ERROR) << "Unable to drop router_hosts_drop_empty trigger:" << db.lastError();
            return false;
        }

        // The state the trigger sets is SyncStore::SYNC_STATE_DELETED.
        if (!db.exec("CREATE TRIGGER \"router_hosts_drop_empty\" "
                     "AFTER UPDATE ON \"router_hosts\" "
                     "WHEN NEW.\"sync_state\" = 0 AND NEW.\"data\" = X'' AND NEW.\"credential_id\" IS NULL AND "
                     "NEW.\"os_credential_id\" IS NULL AND NEW.\"profile_id\" IS NULL "
                     "BEGIN "
                     "DELETE FROM \"router_hosts\" WHERE \"host_id\" = NEW.\"host_id\" AND \"sync_revision\" = 0; "
                     "UPDATE \"router_hosts\" SET \"sync_state\" = 1, \"sync_dirty\" = \"sync_dirty\" + 1, "
                     "\"modify_time\" = CAST(strftime('%s', 'now') AS INTEGER) WHERE \"host_id\" = NEW.\"host_id\"; "
                     "END"))
        {
            LOG(ERROR) << "Unable to create router_hosts_drop_empty trigger:" << db.lastError();
            return false;
        }

        if (!db.exec("UPDATE credentials SET sync_dirty=1"))
        {
            LOG(ERROR) << "Unable to mark credentials for sending:" << db.lastError();
            return false;
        }

        if (!db.exec("UPDATE local_hosts SET sync_dirty=1"))
        {
            LOG(ERROR) << "Unable to mark local hosts for sending:" << db.lastError();
            return false;
        }

        if (!db.exec("UPDATE local_groups SET sync_dirty=1"))
        {
            LOG(ERROR) << "Unable to mark local groups for sending:" << db.lastError();
            return false;
        }

        if (!db.exec("PRAGMA user_version = 1"))
        {
            LOG(ERROR) << "Unable to set the schema version to 1:" << db.lastError();
            return false;
        }
    }

    if (!transaction.commit())
    {
        LOG(ERROR) << "Unable to commit transaction:" << db.lastError();
        return false;
    }

    return true;
}

} // namespace

//--------------------------------------------------------------------------------------------------
// static
Database& Database::instance()
{
    static thread_local Database database;

    if (!database.db_.isOpen())
        database.openDatabase();

    return database;
}

//--------------------------------------------------------------------------------------------------
// static
QString Database::directoryPath()
{
    if (!g_test_dir_path.isEmpty())
        return g_test_dir_path;

    QString dir_path = BasePaths::appUserDataDir();
    if (dir_path.isEmpty())
        return QString();

    return dir_path + '/' + kDirectoryName;
}

//--------------------------------------------------------------------------------------------------
// static
QString Database::filePath()
{
    return filePathOf(g_selected_id);
}

//--------------------------------------------------------------------------------------------------
// static
QList<Database::Info> Database::list()
{
    QList<Info> result;

    const QString dir_path = directoryPath();
    if (dir_path.isEmpty())
        return result;

    const QDir dir(dir_path);
    const QStringList file_names = dir.entryList({ "*.db3" }, QDir::Files, QDir::Name);

    for (const QString& file_name : file_names)
    {
        const QString id = QFileInfo(file_name).completeBaseName();
        if (QUuid::fromString(id).toString(QUuid::WithoutBraces) != id)
            continue;

        Info& info = result.emplaceBack();
        info.id = id;

        const QString file_path = dir.filePath(file_name);

        SqlDatabase db;
        if (db.open(file_path, SqlDatabase::OpenMode::READ_ONLY))
        {
            SqlQuery query(db, "SELECT name, value FROM settings WHERE name IN (?, ?, ?)");
            query.addText(std::string_view(DatabaseStore::kSettingName));
            query.addText(std::string_view(DatabaseStore::kSettingAutoUnlock));
            query.addText(std::string_view(DatabaseStore::kSettingVerifier));

            bool has_password = false;

            SqlQuery::StepResult step = query.next();
            while (step == SqlQuery::StepResult::ROW)
            {
                const std::string_view name = query.columnTextView(0);

                if (name == DatabaseStore::kSettingName)
                    info.name = query.columnText(1);
                else if (name == DatabaseStore::kSettingAutoUnlock)
                    info.auto_unlock = !query.columnTextView(1).empty();
                else
                    has_password = !query.columnTextView(1).empty();

                step = query.next();
            }

            if (step == SqlQuery::StepResult::FAILED)
                LOG(ERROR) << "Unable to read" << file_path << ":" << db.lastError();
            else
                info.has_password = has_password;
        }
    }

    return result;
}

//--------------------------------------------------------------------------------------------------
// static
QString Database::defaultId()
{
    return UserSettings().defaultDatabase();
}

//--------------------------------------------------------------------------------------------------
// static
bool Database::setDefaultId(const QString& id)
{
    if (!QFileInfo::exists(filePathOf(id)))
    {
        LOG(ERROR) << "Database" << id << "does not exist";
        return false;
    }

    UserSettings().setDefaultDatabase(id);
    return true;
}

//--------------------------------------------------------------------------------------------------
// static
void Database::ensureDefaultId(const QList<Info>& databases)
{
    UserSettings settings;

    const QString default_id = settings.defaultDatabase();
    auto is_default = [&default_id](const Info& info) { return info.id == default_id; };
    if (std::any_of(databases.cbegin(), databases.cend(), is_default))
        return;

    const QString new_default_id = databases.isEmpty() ? QString() : databases.first().id;
    if (new_default_id == default_id)
        return;

    LOG(INFO) << "Default database" << default_id << "is not listed, the default is now" << new_default_id;
    settings.setDefaultDatabase(new_default_id);
}

//--------------------------------------------------------------------------------------------------
// static
bool Database::create(const QString& id)
{
    const QString file_path = filePathOf(id);
    if (file_path.isEmpty())
    {
        LOG(ERROR) << "Invalid file path";
        return false;
    }

    if (QFileInfo::exists(file_path))
    {
        LOG(ERROR) << "Database already exists:" << file_path;
        return false;
    }

    if (!QDir().mkpath(directoryPath()))
    {
        LOG(ERROR) << "Unable to create directory for database:" << directoryPath();
        return false;
    }

    bool created = false;

    {
        Database database;
        created = database.open(file_path);
    }

    if (!created)
    {
        LOG(ERROR) << "Unable to create database:" << file_path;

        if (QFileInfo::exists(file_path) && !QFile::remove(file_path))
            LOG(ERROR) << "Unable to remove the incomplete database:" << file_path;

        return false;
    }

    ensureDefaultId(list());
    return true;
}

//--------------------------------------------------------------------------------------------------
// static
void Database::select(const QString& id)
{
    g_selected_id = id;
    instance().db_.close();
}

//--------------------------------------------------------------------------------------------------
// static
bool Database::moveToTrash(const QString& id)
{
    if (id == g_selected_id)
        select(QString());

    if (!QFile::moveToTrash(filePathOf(id)))
        return false;

    ensureDefaultId(list());
    return true;
}

//--------------------------------------------------------------------------------------------------
// static
bool Database::remove(const QString& id)
{
    if (id == g_selected_id)
        select(QString());

    if (!QFile::remove(filePathOf(id)))
        return false;

    ensureDefaultId(list());
    return true;
}

//--------------------------------------------------------------------------------------------------
bool Database::open(const QString& file_path)
{
    LOG(INFO) << (!QFileInfo::exists(file_path) ? "Creating" : "Opening") << "database:" << file_path;

    if (!db_.open(file_path))
        return false;

    if (!db_.exec("PRAGMA secure_delete = ON"))
        LOG(WARNING) << "Unable to enable secure_delete:" << db_.lastError();

    {
        SqlQuery pragma(db_, "PRAGMA quick_check");
        if (pragma.next() == SqlQuery::StepResult::ROW)
        {
            const QString result = pragma.columnText(0);
            if (result != "ok")
                LOG(ERROR) << "Database integrity check failed:" << result;
        }
        else
        {
            LOG(WARNING) << "Unable to run quick_check:" << db_.lastError();
        }
    }

    if (!createTables(db_) || !migrateTables(db_) || !ProfileStore(*this).ensureDefaultProfile())
    {
        db_.close();
        return false;
    }

    if (!db_.exec("PRAGMA foreign_keys = ON"))
    {
        LOG(ERROR) << "Unable to enable foreign keys:" << db_.lastError();
        db_.close();
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool Database::isValid() const
{
    return db_.isOpen();
}

//--------------------------------------------------------------------------------------------------
QString Database::guid() const
{
    return QFileInfo(db_.filePath()).completeBaseName();
}

//--------------------------------------------------------------------------------------------------
bool Database::import(const std::optional<RouterConfig>& router,
                      const QList<LocalGroupConfig>& local_groups,
                      const QList<LocalHostConfig>& local_hosts,
                      const QList<RouterHostConfig>& router_hosts,
                      const QList<CredentialConfig>& credentials,
                      const QList<ProfileConfig>& profiles)
{
    if (!isValid())
    {
        LOG(ERROR) << "Database is not valid";
        return false;
    }

    SqlTransaction transaction(db_);
    if (!transaction.begin(SqlTransaction::Mode::IMMEDIATE))
    {
        LOG(ERROR) << "Unable to begin transaction";
        return false;
    }

    RouterStore router_store(*this);

    RouterConfig stored;
    if (router_store.find(&stored) == FindResult::FAILED)
    {
        LOG(ERROR) << "Unable to read the router";
        return false;
    }

    const bool sync_kept = router && stored.isSyncEnabled();

    if (stored.isSyncEnabled())
        LOG(INFO) << "Import into a database with the synchronization turned on, synchronization kept:" << sync_kept;

    if (!db_.exec("DELETE FROM local_groups") || !router_store.clearConfig() ||
        !db_.exec("DELETE FROM router_hosts") || !db_.exec("DELETE FROM local_hosts") ||
        !db_.exec("DELETE FROM credentials") || !db_.exec("DELETE FROM profiles") ||
        !db_.exec("DELETE FROM sync_sent_records") || !SyncStore(*this).clearReceivedRevisions())
    {
        LOG(ERROR) << "Unable to clear the address book:" << db_.lastError();
        return false;
    }

    // The ids the keys of this call turned into. A link that is not one of the keys already names
    // what it means in the address book, so it is left as it is.
    QHash<qint64, qint64> credential_ids;
    for (const CredentialConfig& credential : credentials)
    {
        CredentialConfig config = credential;
        config.setId(-1);

        if (!CredentialStore(*this).add(config))
            return false;

        credential_ids.insert(credential.id(), config.id());
    }

    ProfileStore profile_store(*this);

    QHash<qint64, qint64> profile_ids;
    for (const ProfileConfig& profile : profiles)
    {
        ProfileConfig config = profile;
        config.setId(-1);

        if (!profile_store.add(config))
            return false;

        profile_ids.insert(profile.id(), config.id());
    }

    if (!profile_store.ensureDefaultProfile())
        return false;

    if (router)
    {
        RouterConfig config = *router;
        config.setSyncEnabled(sync_kept);
        config.setSyncStorageId(QByteArray());
        config.setSyncStorageKey(SecureByteArray());
        config.setSyncStorageResetPending(sync_kept);

        if (stored.hasSameAccount(config))
            config.setUserGuid(stored.userGuid());

        if (!router_store.writeConfig(config))
        {
            LOG(ERROR) << "Unable to write the router";
            return false;
        }
    }

    QHash<qint64, qint64> group_ids;
    for (const LocalGroupConfig& group : local_groups)
    {
        LocalGroupConfig config = group;
        config.setParentId(group_ids.value(group.parentId(), group.parentId()));

        if (!LocalGroupStore(*this).add(config))
            return false;

        group_ids.insert(group.id(), config.id());
    }

    for (const LocalHostConfig& host : local_hosts)
    {
        LocalHostConfig config = host;
        config.setGroupId(group_ids.value(host.groupId(), host.groupId()));
        config.setCredentialId(credential_ids.value(host.credentialId(), host.credentialId()));
        config.setOsCredentialId(credential_ids.value(host.osCredentialId(), host.osCredentialId()));
        config.setProfileId(profile_ids.value(host.profileId(), host.profileId()));

        if (!config.isValid())
        {
            LOG(ERROR) << "Invalid parameters";
            return false;
        }

        std::optional<QByteArray> encrypted_data = config.encryptedData();
        if (!encrypted_data.has_value())
            return false;

        if (config.guid().isEmpty())
            config.setGuid(QUuid::createUuid().toString(QUuid::WithoutBraces));

        SqlQuery query(db_, "INSERT INTO local_hosts (id, group_id, name, comment, data, create_time, "
                            "modify_time, connect_time, guid, credential_id, os_credential_id, profile_id, "
                            "sync_dirty) VALUES (NULL, NULLIF(?, 0), ?, ?, ?, ?, ?, ?, ?, NULLIF(?, 0), "
                            "NULLIF(?, 0), NULLIF(?, 0), 1)");
        query.addInt64(config.groupId());
        query.addText(config.name());
        query.addText(config.comment());
        query.addBlob(*encrypted_data);
        query.addInt64(config.createTime());
        query.addInt64(config.modifyTime());
        query.addInt64(config.connectTime());
        query.addText(config.guid());
        query.addInt64(config.credentialId());
        query.addInt64(config.osCredentialId());
        query.addInt64(config.profileId());

        if (!query.exec())
        {
            LOG(ERROR) << "Unable to execute query:" << db_.lastError();
            return false;
        }
    }

    for (const RouterHostConfig& host : router_hosts)
    {
        RouterHostConfig config = host;
        config.setCredentialId(credential_ids.value(host.credentialId(), host.credentialId()));
        config.setOsCredentialId(credential_ids.value(host.osCredentialId(), host.osCredentialId()));
        config.setProfileId(profile_ids.value(host.profileId(), host.profileId()));

        if (!RouterHostStore(*this).add(config))
            return false;
    }

    return transaction.commit();
}

//--------------------------------------------------------------------------------------------------
Database::Reencryption::Reencryption(Database& db)
    : db_(db)
{
    // Nothing
}

//--------------------------------------------------------------------------------------------------
Database::ReencryptResult Database::Reencryption::begin()
{
    if (!db_.isValid())
    {
        LOG(ERROR) << "Database is not valid";
        return ReencryptResult::FAILED;
    }

    transaction_.emplace(db_.db_);

    if (!transaction_->begin(SqlTransaction::Mode::EXCLUSIVE))
    {
        LOG(ERROR) << "Unable to begin transaction";
        transaction_.reset();
        return ReencryptResult::FAILED;
    }

    RouterConfig router;

    const ReadResult read_results[] =
    {
        LocalHostStore(db_).all(LocalHostStore::Scope::WITH_WAITING, &local_hosts_),
        RouterHostStore(db_).list(&router_hosts_),
        CredentialStore(db_).list(&credentials_),
        SettingsStore(db_).proxyConfig(&proxy_)
    };

    const FindResult router_found = RouterStore(db_).find(&router);
    if (router_found == FindResult::FAILED)
    {
        LOG(ERROR) << "Unable to read the router";
        transaction_.reset();
        return ReencryptResult::FAILED;
    }

    bool incomplete = router_found == FindResult::UNREADABLE;

    for (ReadResult read_result : read_results)
    {
        if (read_result == ReadResult::FAILED)
        {
            LOG(ERROR) << "Unable to read the records";
            transaction_.reset();
            return ReencryptResult::FAILED;
        }

        if (read_result == ReadResult::INCOMPLETE)
            incomplete = true;
    }

    if (incomplete)
    {
        LOG(ERROR) << "Unable to read the records completely";
        transaction_.reset();
        return ReencryptResult::UNREADABLE_RECORD;
    }

    if (router_found == FindResult::FOUND)
        router_ = router;

    return ReencryptResult::DONE;
}

//--------------------------------------------------------------------------------------------------
bool Database::Reencryption::commit(const QByteArray& salt, const QByteArray& verifier, quint32 version)
{
    if (!transaction_.has_value() || !transaction_->isActive())
    {
        LOG(ERROR) << "The transaction is not active";
        return false;
    }

    if (!db_.rewriteEncryptedData(local_hosts_, router_, router_hosts_, credentials_, proxy_))
    {
        LOG(ERROR) << "Unable to rewrite the encrypted data";
        return false;
    }

    if (!UnlockStore(db_).setMasterPassword(salt, verifier, version))
    {
        LOG(ERROR) << "Unable to write the master password";
        return false;
    }

    if (!transaction_->commit())
    {
        LOG(ERROR) << "Unable to commit transaction";
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
// static
void Database::setDirectoryPathForTesting(const QString& dir_path)
{
    g_test_dir_path = dir_path;
}

//--------------------------------------------------------------------------------------------------
// static
bool Database::createTables(SqlDatabase& db)
{
    // A group without a parent and a host without a group are the ones at the root: the root is
    // where the tree starts and not a record of its own, so there is no id for them to name.
    if (!db.exec("CREATE TABLE IF NOT EXISTS \"local_groups\" ("
                 "\"id\" INTEGER UNIQUE,"
                 "\"parent_id\" INTEGER REFERENCES \"local_groups\"(\"id\") ON DELETE CASCADE,"
                 "\"name\" TEXT NOT NULL DEFAULT '',"
                 "\"comment\" TEXT NOT NULL DEFAULT '',"
                 "\"guid\" TEXT NOT NULL UNIQUE,"
                 "\"modify_time\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_revision\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_dirty\" INTEGER NOT NULL DEFAULT 0,"
                 "\"data\" BLOB DEFAULT X'',"
                 "\"sync_state\" INTEGER NOT NULL DEFAULT 0,"
                 "PRIMARY KEY(\"id\" AUTOINCREMENT))"))
    {
        LOG(ERROR) << "Unable to create local_groups table:" << db.lastError();
        return false;
    }

    if (!db.exec("CREATE TABLE IF NOT EXISTS \"local_hosts\" ("
                 "\"id\" INTEGER UNIQUE,"
                 "\"group_id\" INTEGER REFERENCES \"local_groups\"(\"id\") ON DELETE SET NULL,"
                 "\"name\" TEXT NOT NULL DEFAULT '',"
                 "\"comment\" TEXT NOT NULL DEFAULT '',"
                 "\"data\" BLOB DEFAULT X'',"
                 "\"create_time\" INTEGER NOT NULL DEFAULT 0,"
                 "\"modify_time\" INTEGER NOT NULL DEFAULT 0,"
                 "\"connect_time\" INTEGER NOT NULL DEFAULT 0,"
                 "\"guid\" TEXT NOT NULL UNIQUE,"
                 "\"credential_id\" INTEGER REFERENCES \"credentials\"(\"id\") ON DELETE SET NULL,"
                 "\"os_credential_id\" INTEGER REFERENCES \"credentials\"(\"id\") ON DELETE SET NULL,"
                 "\"profile_id\" INTEGER REFERENCES \"profiles\"(\"id\") ON DELETE SET NULL,"
                 "\"sync_revision\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_dirty\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_state\" INTEGER NOT NULL DEFAULT 0,"
                 "PRIMARY KEY(\"id\" AUTOINCREMENT))"))
    {
        LOG(ERROR) << "Unable to create local_hosts table:" << db.lastError();
        return false;
    }

    if (!db.exec("CREATE TABLE IF NOT EXISTS \"router_hosts\" ("
                 "\"host_id\" INTEGER PRIMARY KEY,"
                 "\"check_time\" INTEGER NOT NULL DEFAULT 0,"
                 "\"data\" BLOB DEFAULT X'',"
                 "\"credential_id\" INTEGER REFERENCES \"credentials\"(\"id\") ON DELETE SET NULL,"
                 "\"os_credential_id\" INTEGER REFERENCES \"credentials\"(\"id\") ON DELETE SET NULL,"
                 "\"profile_id\" INTEGER REFERENCES \"profiles\"(\"id\") ON DELETE SET NULL,"
                 "\"modify_time\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_revision\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_dirty\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_state\" INTEGER NOT NULL DEFAULT 0)"))
    {
        LOG(ERROR) << "Unable to create router_hosts table:" << db.lastError();
        return false;
    }

    if (!db.exec("CREATE TABLE IF NOT EXISTS \"credentials\" ("
                 "\"id\" INTEGER UNIQUE,"
                 "\"type\" INTEGER NOT NULL DEFAULT 0,"
                 "\"name\" TEXT NOT NULL DEFAULT '',"
                 "\"data\" BLOB DEFAULT X'',"
                 "\"guid\" TEXT NOT NULL UNIQUE,"
                 "\"modify_time\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_revision\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_dirty\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_state\" INTEGER NOT NULL DEFAULT 0,"
                 "PRIMARY KEY(\"id\" AUTOINCREMENT))"))
    {
        LOG(ERROR) << "Unable to create credentials table:" << db.lastError();
        return false;
    }

    if (!db.exec("CREATE TABLE IF NOT EXISTS \"profiles\" ("
                 "\"id\" INTEGER UNIQUE,"
                 "\"name\" TEXT NOT NULL DEFAULT '',"
                 "\"data\" BLOB DEFAULT X'',"
                 "\"guid\" TEXT NOT NULL UNIQUE,"
                 "\"modify_time\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_revision\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_dirty\" INTEGER NOT NULL DEFAULT 0,"
                 "\"sync_state\" INTEGER NOT NULL DEFAULT 0,"
                 "PRIMARY KEY(\"id\" AUTOINCREMENT))"))
    {
        LOG(ERROR) << "Unable to create profiles table:" << db.lastError();
        return false;
    }

    // The state the trigger sets is SyncStore::SYNC_STATE_DELETED.
    if (!db.exec("CREATE TRIGGER IF NOT EXISTS \"router_hosts_drop_empty\" "
                 "AFTER UPDATE ON \"router_hosts\" "
                 "WHEN NEW.\"sync_state\" = 0 AND NEW.\"data\" = X'' AND NEW.\"credential_id\" IS NULL AND "
                 "NEW.\"os_credential_id\" IS NULL AND NEW.\"profile_id\" IS NULL "
                 "BEGIN "
                 "DELETE FROM \"router_hosts\" WHERE \"host_id\" = NEW.\"host_id\" AND \"sync_revision\" = 0; "
                 "UPDATE \"router_hosts\" SET \"sync_state\" = 1, \"sync_dirty\" = \"sync_dirty\" + 1, "
                 "\"modify_time\" = CAST(strftime('%s', 'now') AS INTEGER) WHERE \"host_id\" = NEW.\"host_id\"; "
                 "END"))
    {
        LOG(ERROR) << "Unable to create router_hosts_drop_empty trigger:" << db.lastError();
        return false;
    }

    if (!db.exec("CREATE TABLE IF NOT EXISTS \"local_host_keys\" ("
                 "\"local_host_id\" INTEGER PRIMARY KEY REFERENCES \"local_hosts\"(\"id\") ON DELETE CASCADE,"
                 "\"mlkem_public_key\" BLOB NOT NULL)"))
    {
        LOG(ERROR) << "Unable to create local_host_keys table:" << db.lastError();
        return false;
    }

    if (!db.exec("CREATE TABLE IF NOT EXISTS \"router_host_keys\" ("
                 "\"host_id\" INTEGER PRIMARY KEY,"
                 "\"mlkem_public_key\" BLOB NOT NULL)"))
    {
        LOG(ERROR) << "Unable to create router_host_keys table:" << db.lastError();
        return false;
    }

    if (!db.exec("CREATE TABLE IF NOT EXISTS \"sync_sent_records\" ("
                 "\"type\" INTEGER NOT NULL,"
                 "\"id\" TEXT NOT NULL,"
                 "\"data_hash\" BLOB NOT NULL,"
                 "\"sync_dirty\" INTEGER NOT NULL,"
                 "PRIMARY KEY(\"type\", \"id\", \"data_hash\"))"))
    {
        LOG(ERROR) << "Unable to create sync_sent_records table:" << db.lastError();
        return false;
    }

    if (!db.exec("CREATE TABLE IF NOT EXISTS \"settings\" ("
                 "\"name\" TEXT PRIMARY KEY NOT NULL,"
                 "\"value\" TEXT NOT NULL)"))
    {
        LOG(ERROR) << "Unable to create settings table:" << db.lastError();
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool Database::openDatabase()
{
    QString file_path = filePath();
    if (file_path.isEmpty())
    {
        LOG(ERROR) << "Invalid file path";
        return false;
    }

    if (!QFileInfo::exists(file_path))
    {
        LOG(ERROR) << "Database does not exist:" << file_path;
        return false;
    }

    return open(file_path);
}

//--------------------------------------------------------------------------------------------------
bool Database::rewriteEncryptedData(const QList<LocalHostConfig>& local_hosts,
                                    const std::optional<RouterConfig>& router,
                                    const QList<RouterHostConfig>& router_hosts,
                                    const QList<CredentialConfig>& credentials,
                                    const ProxyConfig& proxy)
{
    CHECK(db_.isTransactionActive());

    // Only the ciphertext is written. Going through modifyHost() would stamp every host as edited
    // now, and the moment a host was last edited is a column of the list the user reads. Names and
    // comments are plain text, so a change of key leaves them alone.
    for (const LocalHostConfig& local_host : local_hosts)
    {
        std::optional<QByteArray> encrypted_data = local_host.encryptedData();
        if (!encrypted_data.has_value())
            return false;

        SqlQuery query(db_, "UPDATE local_hosts SET data=? WHERE id=?");
        query.addBlob(*encrypted_data);
        query.addInt64(local_host.id());

        if (!query.exec())
        {
            LOG(ERROR) << "Unable to re-encrypt host" << local_host.id() << ":" << db_.lastError();
            return false;
        }
    }

    if (router && !RouterStore(*this).writeConfig(*router))
    {
        LOG(ERROR) << "Unable to re-encrypt the router";
        return false;
    }

    for (const RouterHostConfig& router_host : router_hosts)
    {
        std::optional<QByteArray> encrypted_data = router_host.encryptedData();
        if (!encrypted_data.has_value())
            return false;

        SqlQuery query(db_, "UPDATE router_hosts SET data=? WHERE host_id=?");
        query.addBlob(*encrypted_data);
        query.addUInt64(router_host.hostId());

        if (!query.exec())
        {
            LOG(ERROR) << "Unable to re-encrypt credentials of router host" << router_host.hostId() << ":"
                       << db_.lastError();
            return false;
        }
    }

    for (const CredentialConfig& credential : credentials)
    {
        std::optional<QByteArray> encrypted_data = credential.encryptedData();
        if (!encrypted_data.has_value())
            return false;

        SqlQuery query(db_, "UPDATE credentials SET data=? WHERE id=?");
        query.addBlob(*encrypted_data);
        query.addInt64(credential.id());

        if (!query.exec())
        {
            LOG(ERROR) << "Unable to re-encrypt credential" << credential.id() << ":" << db_.lastError();
            return false;
        }
    }

    if (!SettingsStore(*this).setProxyConfig(proxy))
    {
        LOG(ERROR) << "Unable to re-encrypt proxy";
        return false;
    }

    return true;
}
