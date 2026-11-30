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

#include <QCollator>

#include <sqlite3.h>

#if defined(Q_OS_WINDOWS)
#include <qt_windows.h>
#elif defined(Q_OS_ANDROID)
#include <QString>
#else
#include <unicode/uchar.h>
#include <unicode/ustring.h>
#endif // defined(Q_OS_WINDOWS)

#include "base/logging.h"
#include "base/sql/sql_query.h"

namespace {

//--------------------------------------------------------------------------------------------------
void caseFold(sqlite3_context* context, int argc, sqlite3_value** argv)
{
    if (argc != 1)
    {
        sqlite3_result_null(context);
        return;
    }

    const auto* source = static_cast<const char16_t*>(sqlite3_value_text16(argv[0]));
    if (!source)
    {
        // NULL or non-text argument folds to NULL, matching sqlite's own string functions.
        sqlite3_result_null(context);
        return;
    }

    const int source_length = sqlite3_value_bytes16(argv[0]) / static_cast<int>(sizeof(char16_t));
    if (source_length <= 0)
    {
        sqlite3_result_text16(context, u"", 0, SQLITE_TRANSIENT);
        return;
    }

    std::u16string folded;
    int folded_length = 0;

#if defined(Q_OS_WINDOWS)
    // LCMAP_LOWERCASE applies the Unicode lowercase mapping; the invariant locale keeps the result
    // independent of the machine's locale.
    const auto* win_source = reinterpret_cast<const wchar_t*>(source);
    folded_length = LCMapStringEx(
        LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, win_source, source_length, nullptr, 0, nullptr,
        nullptr, 0);
    if (folded_length <= 0)
    {
        // Folding failed - fall back to the original value rather than dropping the row.
        sqlite3_result_value(context, argv[0]);
        return;
    }

    folded.resize(static_cast<size_t>(folded_length));
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, win_source, source_length,
                      reinterpret_cast<wchar_t*>(folded.data()), folded_length, nullptr, nullptr,
                      0) <= 0)
    {
        // The buffer would stay zero-filled and the row would silently stop matching searches;
        // fall back to the original value instead.
        sqlite3_result_value(context, argv[0]);
        return;
    }
#elif defined(Q_OS_ANDROID)
    // The NDK exposes u_strFoldCase only since API 31, so Qt's own Unicode case folding is used.
    const QString folded_string = QString::fromRawData(
        reinterpret_cast<const QChar*>(source), source_length).toCaseFolded();

    folded_length = static_cast<int>(folded_string.length());
    folded.assign(reinterpret_cast<const char16_t*>(folded_string.constData()),
                  static_cast<size_t>(folded_length));
#else
    // Preflight to learn the folded length (sets U_BUFFER_OVERFLOW_ERROR), then fold for real.
    UErrorCode status = U_ZERO_ERROR;
    folded_length = u_strFoldCase(nullptr, 0, reinterpret_cast<const UChar*>(source), source_length,
                                  U_FOLD_CASE_DEFAULT, &status);
    if (folded_length <= 0)
    {
        // Folding failed - fall back to the original value rather than dropping the row.
        sqlite3_result_value(context, argv[0]);
        return;
    }

    status = U_ZERO_ERROR;
    folded.resize(static_cast<size_t>(folded_length));
    u_strFoldCase(reinterpret_cast<UChar*>(folded.data()), folded_length,
                  reinterpret_cast<const UChar*>(source), source_length, U_FOLD_CASE_DEFAULT,
                  &status);
    if (U_FAILURE(status))
    {
        sqlite3_result_value(context, argv[0]);
        return;
    }
#endif

    sqlite3_result_text16(context, folded.data(),
                          folded_length * static_cast<int>(sizeof(char16_t)), SQLITE_TRANSIENT);
}

//--------------------------------------------------------------------------------------------------
int naturalCompare(void* collator, int first_size, const void* first, int second_size, const void* second)
{
    const int char_size = static_cast<int>(sizeof(char16_t));
    return static_cast<const QCollator*>(collator)->compare(
        QStringView(static_cast<const char16_t*>(first), first_size / char_size),
        QStringView(static_cast<const char16_t*>(second), second_size / char_size));
}

//--------------------------------------------------------------------------------------------------
void destroyCollator(void* collator)
{
    delete static_cast<QCollator*>(collator);
}

} // namespace

//--------------------------------------------------------------------------------------------------
SqlDatabase::~SqlDatabase()
{
    close();
}

//--------------------------------------------------------------------------------------------------
bool SqlDatabase::open(const QString& file_path, OpenMode mode, MilliSeconds busy_timeout)
{
    if (db_)
    {
        LOG(ERROR) << "Database is already open";
        return false;
    }

    const QByteArray utf8_path = file_path.toUtf8();

    // NOMUTEX selects multi-thread mode: the connection carries no internal mutex because it is
    // never touched by more than one thread at a time.
    int flags = SQLITE_OPEN_NOMUTEX;
    if (mode == OpenMode::READ_ONLY)
        flags |= SQLITE_OPEN_READONLY;
    else
        flags |= SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;

    const int result = sqlite3_open_v2(utf8_path.constData(), &db_, flags, nullptr);
    if (result != SQLITE_OK)
    {
        LOG(ERROR) << "Unable to open database:" << sqlite3_errstr(result) << "path:" << file_path;
        close();
        return false;
    }

    const int timeout_result = sqlite3_busy_timeout(db_, static_cast<int>(busy_timeout.count()));
    if (timeout_result != SQLITE_OK)
        LOG(WARNING) << "Unable to set busy timeout:" << sqlite3_errstr(timeout_result);

    // By default SQLite reads a double-quoted name that matches no column as a string literal.
    // Our SQL quotes identifiers with double quotes and strings with single ones, so that
    // fallback only ever hides a mistake: an index declared on a column that does not exist yet
    // is silently built over two constants and corrupts the table for every later write. With
    // the fallback off such a statement fails at once. A connection that cannot be set up this
    // way is not used.
    const int dqs_ddl = sqlite3_db_config(db_, SQLITE_DBCONFIG_DQS_DDL, 0, nullptr);
    const int dqs_dml = sqlite3_db_config(db_, SQLITE_DBCONFIG_DQS_DML, 0, nullptr);
    if (dqs_ddl != SQLITE_OK || dqs_dml != SQLITE_OK)
    {
        LOG(ERROR) << "Unable to disable double-quoted strings:" << sqlite3_errstr(dqs_ddl)
                   << sqlite3_errstr(dqs_dml);
        close();
        return false;
    }

    // Register a Unicode-aware casefold() so case-insensitive search works for non-ASCII text.
    // The stock sqlite LIKE folds ASCII only; casefold() folds via the platform Unicode API and
    // the search query folds both operands: casefold(col) LIKE casefold(?). See caseFold above.
    // A connection without it would break every search query later, so the failure is fatal.
    if (!createScalarFunction("casefold", 1, &caseFold))
    {
        close();
        return false;
    }

    // The locale is not left to the system, because in the C locale the numeric mode is ignored.
    auto* collator = new QCollator(QLocale(QLocale::English));
    collator->setCaseSensitivity(Qt::CaseInsensitive);
    collator->setNumericMode(true);

    const int collation_result =
        sqlite3_create_collation_v2(db_, "natural_nocase", SQLITE_UTF16, collator, &naturalCompare, &destroyCollator);
    if (collation_result != SQLITE_OK)
    {
        LOG(ERROR) << "Unable to create collation:" << sqlite3_errstr(collation_result);
        delete collator;
        close();
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
void SqlDatabase::close()
{
    if (!db_)
        return;

    // close_v2 tolerates outstanding prepared statements: the connection becomes a zombie that
    // is reclaimed once the last Statement finalizes. close() (without _v2) would fail instead.
    const int result = sqlite3_close_v2(db_);
    if (result != SQLITE_OK)
        LOG(ERROR) << "Unable to close database:" << sqlite3_errstr(result);

    db_ = nullptr;
}

//--------------------------------------------------------------------------------------------------
QString SqlDatabase::filePath() const
{
    if (!db_)
        return QString();
    return QString::fromUtf8(sqlite3_db_filename(db_, "main"));
}

//--------------------------------------------------------------------------------------------------
bool SqlDatabase::exec(const char* sql)
{
    if (!db_)
    {
        LOG(ERROR) << "Database is not open";
        return false;
    }

    char* error_message = nullptr;
    const int result = sqlite3_exec(db_, sql, nullptr, nullptr, &error_message);
    if (result != SQLITE_OK)
    {
        LOG(ERROR) << "Unable to execute statement:" << (error_message ? error_message : "")
                   << "SQL:" << sql;
        sqlite3_free(error_message);
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool SqlDatabase::addColumn(const char* table, const char* column, const char* definition)
{
    {
        SqlQuery query(*this, "SELECT COUNT(*) FROM pragma_table_info(?) WHERE name=?");
        query.addText(std::string_view(table));
        query.addText(std::string_view(column));

        if (query.next() != SqlQuery::StepResult::ROW)
        {
            LOG(ERROR) << "Unable to read the columns of" << table << ":" << lastError();
            return false;
        }

        if (query.columnInt64(0) != 0)
            return true;
    }

    const std::string sql = QString("ALTER TABLE \"%1\" ADD COLUMN \"%2\" %3")
        .arg(table, column, definition).toStdString();

    if (!exec(sql.c_str()))
    {
        LOG(ERROR) << "Unable to add the column" << column << "to" << table << ":" << lastError();
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
bool SqlDatabase::beginTransaction(TransactionMode mode)
{
    switch (mode)
    {
        case TransactionMode::IMMEDIATE:
            return exec("BEGIN IMMEDIATE");

        case TransactionMode::EXCLUSIVE:
            return exec("BEGIN EXCLUSIVE");

        case TransactionMode::DEFERRED:
            break;
    }

    return exec("BEGIN");
}

//--------------------------------------------------------------------------------------------------
bool SqlDatabase::commitTransaction()
{
    return exec("COMMIT");
}

//--------------------------------------------------------------------------------------------------
bool SqlDatabase::rollbackTransaction()
{
    return exec("ROLLBACK");
}

//--------------------------------------------------------------------------------------------------
bool SqlDatabase::isTransactionActive() const
{
    return db_ && sqlite3_get_autocommit(db_) == 0;
}

//--------------------------------------------------------------------------------------------------
bool SqlDatabase::createScalarFunction(const char* name, int arg_count, ScalarFunc func)
{
    if (!db_)
    {
        LOG(ERROR) << "Database is not open";
        return false;
    }

    // DETERMINISTIC lets sqlite reuse results for identical inputs and use the function in more
    // contexts (indexed expressions, the WHERE clause optimizer).
    const int result = sqlite3_create_function_v2(
        db_, name, arg_count, SQLITE_UTF8 | SQLITE_DETERMINISTIC, nullptr, func, nullptr, nullptr,
        nullptr);
    if (result != SQLITE_OK)
    {
        LOG(ERROR) << "Unable to create function" << name << ":" << sqlite3_errstr(result);
        return false;
    }

    return true;
}

//--------------------------------------------------------------------------------------------------
qint64 SqlDatabase::lastInsertRowId() const
{
    if (!db_)
        return 0;
    return sqlite3_last_insert_rowid(db_);
}

//--------------------------------------------------------------------------------------------------
int SqlDatabase::changes() const
{
    if (!db_)
        return 0;
    return sqlite3_changes(db_);
}

//--------------------------------------------------------------------------------------------------
QString SqlDatabase::lastError() const
{
    if (!db_)
        return QString();
    return QString::fromUtf8(sqlite3_errmsg(db_));
}

//--------------------------------------------------------------------------------------------------
int SqlDatabase::lastErrorCode() const
{
    if (!db_)
        return SQLITE_ERROR;
    return sqlite3_errcode(db_);
}
