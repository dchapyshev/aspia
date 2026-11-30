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

#include "base/sql/sql_database.h"
#include "base/sql/sql_query.h"
#include "base/sql/sql_transaction.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

namespace {

//--------------------------------------------------------------------------------------------------
bool createSchema(SqlDatabase& db)
{
    return db.exec("CREATE TABLE t ("
                      "id INTEGER PRIMARY KEY AUTOINCREMENT,"
                      "name TEXT NOT NULL,"
                      "data BLOB NOT NULL,"
                      "value INTEGER NOT NULL)");
}

} // namespace

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, OpenInMemory)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    EXPECT_TRUE(db.isOpen());
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, ReadOnlyDoesNotCreateFile)
{
    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());

    SqlDatabase db;
    EXPECT_FALSE(db.open(temp_dir.filePath("test.db"), SqlDatabase::OpenMode::READ_ONLY));
    EXPECT_FALSE(db.isOpen());
    EXPECT_FALSE(QFile::exists(temp_dir.filePath("test.db")));
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, ReadOnlyReadsButDoesNotWrite)
{
    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());

    {
        SqlDatabase writer;
        ASSERT_TRUE(writer.open(temp_dir.filePath("test.db")));
        ASSERT_TRUE(createSchema(writer));

        SqlQuery insert(writer, "INSERT INTO t (name, data, value) VALUES (?, ?, ?)");
        insert.addText(QString("row")).addBlob(QByteArray()).addInt64(1);
        ASSERT_TRUE(insert.exec());
    }

    SqlDatabase reader;
    ASSERT_TRUE(reader.open(temp_dir.filePath("test.db"), SqlDatabase::OpenMode::READ_ONLY));

    {
        SqlQuery select(reader, "SELECT name FROM t");
        ASSERT_EQ(select.next(), SqlQuery::StepResult::ROW);
        EXPECT_EQ(select.columnText(0), QString("row"));
    }

    EXPECT_FALSE(reader.exec("DELETE FROM t"));
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, InsertAndReadBack)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(createSchema(db));

    {
        SqlQuery insert(db, "INSERT INTO t (name, data, value) VALUES (?, ?, ?)");
        ASSERT_TRUE(insert.isValid());
        insert.addText(QString("host-1"))
              .addBlob(QByteArray("\x00\x01\x02", 3))
              .addInt64(42);
        EXPECT_TRUE(insert.exec());
    }

    EXPECT_EQ(db.lastInsertRowId(), 1);
    EXPECT_EQ(db.changes(), 1);

    SqlQuery select(db, "SELECT id, name, data, value FROM t");
    ASSERT_TRUE(select.isValid());
    ASSERT_EQ(select.next(), SqlQuery::StepResult::ROW);

    EXPECT_EQ(select.columnInt64(0), 1);
    EXPECT_EQ(select.columnTextView(1), std::string_view("host-1"));
    EXPECT_EQ(select.columnBlobView(2), std::string_view("\x00\x01\x02", 3));
    EXPECT_EQ(select.columnInt64(3), 42);

    EXPECT_EQ(select.next(), SqlQuery::StepResult::DONE);
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, EmptyTextIsNotNull)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(createSchema(db));

    SqlQuery insert(db, "INSERT INTO t (name, data, value) VALUES (?, ?, ?)");
    insert.addText(std::string_view()).addBlob(QByteArray()).addInt64(0);
    ASSERT_TRUE(insert.exec());

    SqlQuery select(db, "SELECT name, data FROM t");
    ASSERT_EQ(select.next(), SqlQuery::StepResult::ROW);
    EXPECT_FALSE(select.columnIsNull(0));
    EXPECT_FALSE(select.columnIsNull(1));
    EXPECT_TRUE(select.columnTextView(0).empty());
    EXPECT_TRUE(select.columnBlobView(1).empty());
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, BlobFromStringView)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(createSchema(db));

    const std::string_view payload("\x00\x10\x20\x00\x30", 5);

    SqlQuery insert(db, "INSERT INTO t (name, data, value) VALUES (?, ?, ?)");
    insert.addText(std::string_view()).addBlob(payload).addInt64(0);
    ASSERT_TRUE(insert.exec());

    // An empty view must still bind an empty blob, not NULL.
    insert.reset();
    insert.addText(std::string_view()).addBlob(std::string_view()).addInt64(1);
    ASSERT_TRUE(insert.exec());

    SqlQuery select(db, "SELECT data FROM t ORDER BY value");
    ASSERT_EQ(select.next(), SqlQuery::StepResult::ROW);
    EXPECT_EQ(select.columnBlobView(0), payload);
    ASSERT_EQ(select.next(), SqlQuery::StepResult::ROW);
    EXPECT_FALSE(select.columnIsNull(0));
    EXPECT_TRUE(select.columnBlobView(0).empty());
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, BlobFromNullPointer)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(createSchema(db));

    // A null pointer must bind an empty blob, not NULL - the NOT NULL column would reject the
    // row otherwise.
    SqlQuery insert(db, "INSERT INTO t (name, data, value) VALUES (?, ?, ?)");
    ASSERT_TRUE(insert.bindText(1, std::string_view()));
    ASSERT_TRUE(insert.bindBlob(2, nullptr, 0));
    ASSERT_TRUE(insert.bindInt64(3, 0));
    ASSERT_TRUE(insert.exec());

    SqlQuery select(db, "SELECT data FROM t");
    ASSERT_EQ(select.next(), SqlQuery::StepResult::ROW);
    EXPECT_FALSE(select.columnIsNull(0));
    EXPECT_TRUE(select.columnBlobView(0).empty());
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, ResetReusesStatement)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(createSchema(db));

    SqlQuery insert(db, "INSERT INTO t (name, data, value) VALUES (?, ?, ?)");
    for (int i = 0; i < 3; ++i)
    {
        ASSERT_TRUE(insert.reset());
        insert.addText(QString("n%1").arg(i)).addBlob(QByteArray()).addInt64(i);
        ASSERT_TRUE(insert.exec());
    }

    SqlQuery count(db, "SELECT COUNT(*) FROM t");
    ASSERT_EQ(count.next(), SqlQuery::StepResult::ROW);
    EXPECT_EQ(count.columnInt64(0), 3);
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, NextDistinguishesErrorFromEndOfRows)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(createSchema(db));
    ASSERT_TRUE(db.exec("INSERT INTO t (name, data, value) VALUES ('a', X'', 1)"));

    // A clean scan yields its rows and then reports the natural end.
    SqlQuery clean(db, "SELECT id FROM t");
    ASSERT_TRUE(clean.isValid());
    EXPECT_EQ(clean.next(), SqlQuery::StepResult::ROW);
    EXPECT_EQ(clean.next(), SqlQuery::StepResult::DONE);

    // zeroblob() over SQLITE_MAX_LENGTH fails at step time - the scan stops just like at the
    // end of the rows, and only the FAILED result tells the difference.
    SqlQuery broken(db, "SELECT zeroblob(1152921504606846976)");
    ASSERT_TRUE(broken.isValid());
    EXPECT_EQ(broken.next(), SqlQuery::StepResult::FAILED);
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, TransactionRollbackOnScopeExit)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(createSchema(db));

    {
        SqlTransaction transaction(db);
        ASSERT_TRUE(transaction.begin());

        SqlQuery insert(db, "INSERT INTO t (name, data, value) VALUES (?, ?, ?)");
        insert.addText(QString("temp")).addBlob(QByteArray()).addInt64(1);
        ASSERT_TRUE(insert.exec());
        // No commit() - the destructor must roll back.
    }

    SqlQuery count(db, "SELECT COUNT(*) FROM t");
    ASSERT_EQ(count.next(), SqlQuery::StepResult::ROW);
    EXPECT_EQ(count.columnInt64(0), 0);
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, TransactionCommitPersists)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(createSchema(db));

    {
        SqlTransaction transaction(db);
        ASSERT_TRUE(transaction.begin());

        SqlQuery insert(db, "INSERT INTO t (name, data, value) VALUES (?, ?, ?)");
        insert.addText(QString("kept")).addBlob(QByteArray()).addInt64(1);
        ASSERT_TRUE(insert.exec());

        ASSERT_TRUE(transaction.commit());
    }

    SqlQuery count(db, "SELECT COUNT(*) FROM t");
    ASSERT_EQ(count.next(), SqlQuery::StepResult::ROW);
    EXPECT_EQ(count.columnInt64(0), 1);
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, TransactionIsActiveUntilItEnds)
{
    SqlDatabase db;
    EXPECT_FALSE(db.isTransactionActive());

    ASSERT_TRUE(db.open(":memory:"));
    EXPECT_FALSE(db.isTransactionActive());

    {
        SqlTransaction transaction(db);
        ASSERT_TRUE(transaction.begin());
        EXPECT_TRUE(db.isTransactionActive());

        ASSERT_TRUE(transaction.commit());
        EXPECT_FALSE(db.isTransactionActive());
    }

    {
        SqlTransaction transaction(db);
        ASSERT_TRUE(transaction.begin(SqlTransaction::Mode::IMMEDIATE));
        EXPECT_TRUE(db.isTransactionActive());
    }

    EXPECT_FALSE(db.isTransactionActive());
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, FailedCommitDoesNotWedgeConnection)
{
    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());

    // Zero busy timeout: the test expects the lock collision to fail instantly, not after a wait.
    SqlDatabase writer;
    ASSERT_TRUE(writer.open(temp_dir.filePath("test.db"), SqlDatabase::OpenMode::READ_WRITE, MilliSeconds(0)));
    ASSERT_TRUE(createSchema(writer));

    SqlDatabase reader;
    ASSERT_TRUE(reader.open(temp_dir.filePath("test.db"), SqlDatabase::OpenMode::READ_WRITE, MilliSeconds(0)));

    // The reader holds a shared lock for the duration of its transaction, so the writer's COMMIT
    // (which needs an exclusive lock) fails with SQLITE_BUSY and leaves the transaction open.
    ASSERT_TRUE(reader.beginTransaction());
    {
        SqlQuery select(reader, "SELECT COUNT(*) FROM t");
        ASSERT_EQ(select.next(), SqlQuery::StepResult::ROW);
    }

    {
        SqlTransaction transaction(writer);
        ASSERT_TRUE(transaction.begin());

        SqlQuery insert(writer, "INSERT INTO t (name, data, value) VALUES (?, ?, ?)");
        insert.addText(QString("wedge")).addBlob(QByteArray()).addInt64(1);
        ASSERT_TRUE(insert.exec());

        EXPECT_FALSE(transaction.commit());
    }

    ASSERT_TRUE(reader.rollbackTransaction());

    // A failed commit must not leave the connection inside the old transaction: the next
    // transaction on it must begin and commit normally.
    SqlTransaction transaction(writer);
    EXPECT_TRUE(transaction.begin());
    EXPECT_TRUE(transaction.commit());
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, ImmediateTransactionTakesWriteLock)
{
    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());

    // Zero busy timeout: the test expects the lock collision to fail instantly, not after a wait.
    SqlDatabase first;
    ASSERT_TRUE(first.open(temp_dir.filePath("test.db"), SqlDatabase::OpenMode::READ_WRITE, MilliSeconds(0)));
    ASSERT_TRUE(createSchema(first));

    SqlDatabase second;
    ASSERT_TRUE(second.open(temp_dir.filePath("test.db"), SqlDatabase::OpenMode::READ_WRITE, MilliSeconds(0)));

    // IMMEDIATE takes the write lock at BEGIN, so a competing immediate begin fails up front
    // instead of at the first write statement.
    SqlTransaction holder(first);
    ASSERT_TRUE(holder.begin(SqlTransaction::Mode::IMMEDIATE));

    SqlTransaction competitor(second);
    EXPECT_FALSE(competitor.begin(SqlTransaction::Mode::IMMEDIATE));

    ASSERT_TRUE(holder.commit());
    EXPECT_TRUE(competitor.begin(SqlTransaction::Mode::IMMEDIATE));
    EXPECT_TRUE(competitor.commit());
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, ExclusiveTransactionLocksOutReaders)
{
    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());

    SqlDatabase first;
    ASSERT_TRUE(first.open(temp_dir.filePath("test.db"), SqlDatabase::OpenMode::READ_WRITE, MilliSeconds(0)));
    ASSERT_TRUE(createSchema(first));

    SqlDatabase second;
    ASSERT_TRUE(second.open(temp_dir.filePath("test.db"), SqlDatabase::OpenMode::READ_WRITE, MilliSeconds(0)));

    SqlTransaction holder(first);
    ASSERT_TRUE(holder.begin(SqlTransaction::Mode::EXCLUSIVE));

    EXPECT_FALSE(second.exec("SELECT COUNT(*) FROM t"));

    ASSERT_TRUE(holder.commit());
    EXPECT_TRUE(second.exec("SELECT COUNT(*) FROM t"));
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, UInt64RoundTrip)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(createSchema(db));

    const quint64 big = 0xFFFFFFFFFFFFFFF0ull;

    SqlQuery insert(db, "INSERT INTO t (name, data, value) VALUES (?, ?, ?)");
    insert.addText(QString("u")).addBlob(QByteArray()).addUInt64(big);
    ASSERT_TRUE(insert.exec());

    SqlQuery select(db, "SELECT value FROM t");
    ASSERT_EQ(select.next(), SqlQuery::StepResult::ROW);
    EXPECT_EQ(select.columnUInt64(0), big);
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, CaseFoldSearchCyrillic)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(createSchema(db));

    SqlQuery insert(db, "INSERT INTO t (name, data, value) VALUES (?, ?, ?)");
    insert.addText(QString::fromUtf8("Сервер Бухгалтерии")).addBlob(QByteArray()).addInt64(0);
    ASSERT_TRUE(insert.exec());

    // A lower-case Cyrillic substring must match the mixed-case stored name once both sides are
    // folded - the stock ASCII-only LIKE would miss it.
    SqlQuery select(db, "SELECT COUNT(*) FROM t "
                                 "WHERE casefold(name) LIKE casefold(?) ESCAPE '\\'");
    select.addText(QString::fromUtf8("%бухгалтерии%"));
    ASSERT_EQ(select.next(), SqlQuery::StepResult::ROW);
    EXPECT_EQ(select.columnInt64(0), 1);
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, CaseFoldFunctionFoldsValue)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));

    SqlQuery select(db, "SELECT casefold(?)");
    select.addText(QString::fromUtf8("ПРИВЕТ World"));
    ASSERT_EQ(select.next(), SqlQuery::StepResult::ROW);
    EXPECT_EQ(select.columnText(0), QString::fromUtf8("привет world"));
}

//--------------------------------------------------------------------------------------------------
TEST(SqliteTest, NaturalCollationComparesNumbersByValueInAnyCase)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(createSchema(db));

    for (std::string_view name : { "host10", "Host2", "host1", "HOST3" })
    {
        SqlQuery insert(db, "INSERT INTO t (name, data, value) VALUES (?, ?, ?)");
        insert.addText(name).addBlob(QByteArray()).addInt64(0);
        ASSERT_TRUE(insert.exec());
    }

    SqlQuery select(db, "SELECT name FROM t ORDER BY name COLLATE natural_nocase");

    QStringList names;
    while (select.next() == SqlQuery::StepResult::ROW)
        names.append(select.columnText(0));

    EXPECT_EQ(names, QStringList({ "host1", "Host2", "HOST3", "host10" }));
}

//--------------------------------------------------------------------------------------------------
// A double-quoted name that matches no column is a string literal to a stock SQLite connection.
// Our SQL quotes identifiers that way, so the fallback only ever hides a mistake - an index
// declared before its column exists silently indexes a constant. The connection refuses it.
TEST(SqliteTest, UnknownDoubleQuotedNameIsAnError)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(db.exec("CREATE TABLE t (a INTEGER)"));

    EXPECT_FALSE(db.exec("CREATE INDEX i ON t(\"b\")"));
    EXPECT_FALSE(db.exec("INSERT INTO t (a) SELECT \"b\""));
}

//--------------------------------------------------------------------------------------------------
// A column the table lacks is added with the definition it is given, and the rows the table
// already holds take the default. A column the table has is left as it is, so the call can be
// made every time the database is opened.
TEST(SqliteTest, ColumnIsAddedOnce)
{
    SqlDatabase db;
    ASSERT_TRUE(db.open(":memory:"));
    ASSERT_TRUE(db.exec("CREATE TABLE t (a INTEGER)"));
    ASSERT_TRUE(db.exec("INSERT INTO t (a) VALUES (1)"));

    ASSERT_TRUE(db.addColumn("t", "b", "INTEGER NOT NULL DEFAULT 7"));

    SqlQuery select(db, "SELECT b FROM t");
    ASSERT_EQ(select.next(), SqlQuery::StepResult::ROW);
    EXPECT_EQ(select.columnInt64(0), 7);

    ASSERT_TRUE(db.exec("UPDATE t SET b=9"));
    ASSERT_TRUE(db.addColumn("t", "b", "INTEGER NOT NULL DEFAULT 7"));

    SqlQuery reread(db, "SELECT b FROM t");
    ASSERT_EQ(reread.next(), SqlQuery::StepResult::ROW);
    EXPECT_EQ(reread.columnInt64(0), 9);

    SqlQuery columns(db, "SELECT COUNT(*) FROM pragma_table_info('t')");
    ASSERT_EQ(columns.next(), SqlQuery::StepResult::ROW);
    EXPECT_EQ(columns.columnInt64(0), 2);

    EXPECT_FALSE(db.addColumn("missing", "b", "INTEGER"));
}
