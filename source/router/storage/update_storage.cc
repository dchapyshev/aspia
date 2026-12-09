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

#include "router/storage/update_storage.h"

#include <QDir>
#include <QFileInfo>

#include "base/logging.h"
#include "base/files/base_paths.h"
#include "base/sql/sql_query.h"
#include "base/sql/sql_transaction.h"

namespace {

//--------------------------------------------------------------------------------------------------
bool ensureSchema(SqlDatabase& db)
{
    // |channel| is the most stable channel the version is approved for.
    if (!db.exec("CREATE TABLE IF NOT EXISTS \"approved_versions\" ("
                 "\"version\" TEXT PRIMARY KEY,"
                 "\"channel\" TEXT NOT NULL)"))
    {
        LOG(ERROR) << "Unable to create the approved versions table:" << db.lastError();
        return false;
    }

    return true;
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

    LOG(INFO) << "Version of the schema:" << version;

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
QString UpdateStorage::filePath()
{
    return BasePaths::appDataDir() + "/updates.db3";
}

//--------------------------------------------------------------------------------------------------
bool UpdateStorage::open(const QString& file_path)
{
    if (file_path.isEmpty())
    {
        LOG(ERROR) << "Invalid file path";
        return false;
    }

    if (!QDir().mkpath(QFileInfo(file_path).absolutePath()))
    {
        LOG(ERROR) << "Unable to create directory for update storage";
        return false;
    }

    LOG(INFO) << (!QFileInfo::exists(file_path) ? "Creating" : "Opening") << "update storage:" << file_path;

    if (!db_.open(file_path))
        return false;

    if (!db_.exec("PRAGMA journal_mode = WAL"))
        LOG(WARNING) << "Unable to enable WAL journal mode:" << db_.lastError();

    if (!ensureSchema(db_) || !migrateTables(db_))
    {
        db_.close();
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
void UpdateStorage::close()
{
    db_.close();
}

//--------------------------------------------------------------------------------------------------
bool UpdateStorage::isValid() const
{
    return db_.isOpen();
}

//--------------------------------------------------------------------------------------------------
std::optional<QList<UpdateStorage::Approval>> UpdateStorage::approvals() const
{
    if (!isValid())
    {
        LOG(ERROR) << "Update storage is not valid";
        return std::nullopt;
    }

    SqlQuery query(db_, "SELECT version, channel FROM approved_versions");
    QList<Approval> approvals;

    while (true)
    {
        const SqlQuery::StepResult step = query.next();
        if (step == SqlQuery::StepResult::FAILED)
        {
            LOG(ERROR) << "Unable to execute query:" << db_.lastError();
            return std::nullopt;
        }

        if (step == SqlQuery::StepResult::DONE)
            break;

        approvals.emplaceBack(QVersionNumber::fromString(query.columnText(0)), query.columnText(1));
    }

    return approvals;
}

//--------------------------------------------------------------------------------------------------
bool UpdateStorage::setApprovals(const QList<Approval>& approvals)
{
    if (!isValid())
    {
        LOG(ERROR) << "Update storage is not valid";
        return false;
    }

    for (const Approval& approval : approvals)
    {
        if (approval.version.isNull() || approval.channel.isEmpty())
        {
            LOG(ERROR) << "Invalid approval of version" << approval.version << "for channel" << approval.channel;
            return false;
        }
    }

    SqlTransaction transaction(db_);
    if (!transaction.begin(SqlTransaction::Mode::IMMEDIATE))
    {
        LOG(ERROR) << "Unable to begin transaction";
        return false;
    }

    if (!db_.exec("DELETE FROM approved_versions"))
    {
        LOG(ERROR) << "Unable to remove the approvals:" << db_.lastError();
        return false;
    }

    for (const Approval& approval : approvals)
    {
        SqlQuery query(db_, "INSERT INTO approved_versions (version, channel) VALUES (?, ?)");
        query.addText(approval.version.toString());
        query.addText(approval.channel);

        if (!query.exec())
        {
            LOG(ERROR) << "Unable to execute query:" << db_.lastError();
            return false;
        }
    }

    if (!transaction.commit())
    {
        LOG(ERROR) << "Unable to commit transaction";
        return false;
    }

    return true;
}
