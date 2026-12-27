#include "db/Database.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <sql.h>
#include <sqlext.h>

#include <cstdint>
#include <cstdlib>
#include <utility>

namespace {

// RAII wrappers so ODBC handles are always freed, even on error.
struct EnvHandle {
    SQLHENV handle = SQL_NULL_HENV;
    ~EnvHandle() { if (handle) SQLFreeHandle(SQL_HANDLE_ENV, handle); }
};
struct DbcHandle {
    SQLHDBC handle = SQL_NULL_HDBC;
    ~DbcHandle() {
        if (handle) {
            SQLDisconnect(handle);
            SQLFreeHandle(SQL_HANDLE_DBC, handle);
        }
    }
};
struct StmtHandle {
    SQLHSTMT handle = SQL_NULL_HSTMT;
    ~StmtHandle() { if (handle) SQLFreeHandle(SQL_HANDLE_STMT, handle); }
};


// ---- UTF-8 <-> UTF-16 conversion -----------------------------------
// The C++ code and JSON use UTF-8, but SQL Server NVARCHAR columns
// and the ODBC wide-character types use UTF-16. Binding parameters
// as plain SQL_VARCHAR would send UTF-8 bytes through the database
// code page and mangle Urdu names into "?" characters, so every
// parameter is converted to UTF-16 and bound as SQL_WVARCHAR, and
// every result column is read back as SQL_C_WCHAR.
static_assert(sizeof(SQLWCHAR) == 2, "SQLWCHAR must be UTF-16");

std::vector<SQLWCHAR> utf8ToUtf16(const std::string& text) {
    std::vector<SQLWCHAR> out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char first = static_cast<unsigned char>(text[i]);
        uint32_t codePoint = 0xFFFD;  // replacement character
        size_t length = 1;
        if (first < 0x80) {
            codePoint = first;
        } else if ((first & 0xE0) == 0xC0 && i + 1 < text.size()) {
            codePoint = ((first & 0x1F) << 6) |
                        (static_cast<unsigned char>(text[i + 1]) & 0x3F);
            length = 2;
        } else if ((first & 0xF0) == 0xE0 && i + 2 < text.size()) {
            codePoint = ((first & 0x0F) << 12) |
                        ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 6) |
                        (static_cast<unsigned char>(text[i + 2]) & 0x3F);
            length = 3;
        } else if ((first & 0xF8) == 0xF0 && i + 3 < text.size()) {
            codePoint = ((first & 0x07) << 18) |
                        ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 12) |
                        ((static_cast<unsigned char>(text[i + 2]) & 0x3F) << 6) |
                        (static_cast<unsigned char>(text[i + 3]) & 0x3F);
            length = 4;
        }
        if (codePoint > 0x10FFFF ||
            (codePoint >= 0xD800 && codePoint <= 0xDFFF)) {
            codePoint = 0xFFFD;
        }
        if (codePoint < 0x10000) {
            out.push_back(static_cast<SQLWCHAR>(codePoint));
        } else {
            codePoint -= 0x10000;
            out.push_back(static_cast<SQLWCHAR>(0xD800 + (codePoint >> 10)));
            out.push_back(static_cast<SQLWCHAR>(0xDC00 + (codePoint & 0x3FF)));
        }
        i += length;
    }
    return out;
}

std::string utf16ToUtf8(const std::vector<SQLWCHAR>& text) {
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        uint32_t codePoint = text[i];
        if (codePoint >= 0xD800 && codePoint <= 0xDBFF &&
            i + 1 < text.size() && text[i + 1] >= 0xDC00 &&
            text[i + 1] <= 0xDFFF) {
            codePoint = 0x10000 + ((codePoint - 0xD800) << 10) +
                        (text[i + 1] - 0xDC00);
            i += 2;
        } else {
            if (codePoint >= 0xD800 && codePoint <= 0xDFFF) {
                codePoint = 0xFFFD;  // unpaired surrogate
            }
            i += 1;
        }
        if (codePoint < 0x80) {
            out += static_cast<char>(codePoint);
        } else if (codePoint < 0x800) {
            out += static_cast<char>(0xC0 | (codePoint >> 6));
            out += static_cast<char>(0x80 | (codePoint & 0x3F));
        } else if (codePoint < 0x10000) {
            out += static_cast<char>(0xE0 | (codePoint >> 12));
            out += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (codePoint & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (codePoint >> 18));
            out += static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (codePoint & 0x3F));
        }
    }
    return out;
}

bool succeeded(SQLRETURN rc) {
    return rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO;
}

// Reads the ODBC error message so it can be shown in the API response
// and in the server console. This makes setup problems easy to find.
std::string diagnostics(SQLSMALLINT handleType, SQLHANDLE handle) {
    SQLCHAR state[6] = {};
    SQLCHAR message[1024] = {};
    SQLINTEGER nativeError = 0;
    SQLSMALLINT messageLength = 0;

    SQLRETURN rc = SQLGetDiagRecA(handleType, handle, 1, state, &nativeError,
                                  message, sizeof(message), &messageLength);
    if (!succeeded(rc)) return "Unknown ODBC error";
    return std::string(reinterpret_cast<char*>(state)) + ": " +
           std::string(reinterpret_cast<char*>(message));
}

bool connect(const std::string& connectionString,
             EnvHandle& env, DbcHandle& dbc, std::string& error) {
    SQLRETURN rc = SQLAllocHandle(SQL_HANDLE_ENV, SQL_NULL_HANDLE, &env.handle);
    if (!succeeded(rc)) { error = "Could not allocate ODBC environment"; return false; }

    rc = SQLSetEnvAttr(env.handle, SQL_ATTR_ODBC_VERSION,
                       reinterpret_cast<SQLPOINTER>(SQL_OV_ODBC3), 0);
    if (!succeeded(rc)) { error = diagnostics(SQL_HANDLE_ENV, env.handle); return false; }

    rc = SQLAllocHandle(SQL_HANDLE_DBC, env.handle, &dbc.handle);
    if (!succeeded(rc)) { error = diagnostics(SQL_HANDLE_ENV, env.handle); return false; }

    SQLCHAR outConnectionString[1024] = {};
    SQLSMALLINT outLength = 0;
    rc = SQLDriverConnectA(
        dbc.handle, nullptr,
        reinterpret_cast<SQLCHAR*>(const_cast<char*>(connectionString.c_str())),
        SQL_NTS, outConnectionString, sizeof(outConnectionString),
        &outLength, SQL_DRIVER_NOPROMPT);
    if (!succeeded(rc)) { error = diagnostics(SQL_HANDLE_DBC, dbc.handle); return false; }

    return true;
}

// Shared first half of every operation: connect, prepare the SQL and
// bind the ? parameters. The caller keeps `env`/`dbc`/`stmt` alive
// until it has read the results. Parameter strings must also stay
// alive until SQLExecute finishes, which the callers guarantee by
// holding them in a local vector.
bool prepareAndExecute(const std::string& connectionString,
                       const std::string& sql,
                       const std::vector<std::string>& parameters,
                       EnvHandle& env, DbcHandle& dbc, StmtHandle& stmt,
                       std::vector<SQLLEN>& indicators,
                       std::vector<std::vector<SQLWCHAR>>& wideParameters,
                       std::string& error) {
    if (connectionString.empty()) {
        error = "Database connection string is not configured in config.json";
        return false;
    }
    if (!connect(connectionString, env, dbc, error)) return false;

    SQLRETURN rc = SQLAllocHandle(SQL_HANDLE_STMT, dbc.handle, &stmt.handle);
    if (!succeeded(rc)) { error = diagnostics(SQL_HANDLE_DBC, dbc.handle); return false; }

    rc = SQLPrepareA(stmt.handle,
                     reinterpret_cast<SQLCHAR*>(const_cast<char*>(sql.c_str())),
                     SQL_NTS);
    if (!succeeded(rc)) { error = diagnostics(SQL_HANDLE_STMT, stmt.handle); return false; }

    // Bind every ? placeholder as UTF-16 text (SQL_WVARCHAR) so
    // Urdu/Unicode values survive into NVARCHAR columns. SQL Server
    // converts the text to the target column type (INT, BIT,
    // DATETIME2, ...) for us. The converted buffers are kept in
    // wideParameters, owned by the caller, until execution finishes.
    wideParameters.clear();
    wideParameters.reserve(parameters.size());
    for (const std::string& parameter : parameters) {
        wideParameters.push_back(utf8ToUtf16(parameter));
    }
    indicators.assign(parameters.size(), 0);
    static SQLWCHAR emptyValue = 0;
    for (size_t i = 0; i < parameters.size(); ++i) {
        std::vector<SQLWCHAR>& wide = wideParameters[i];
        const SQLULEN columnSize =
            wide.empty() ? 1 : static_cast<SQLULEN>(wide.size());
        indicators[i] =
            static_cast<SQLLEN>(wide.size() * sizeof(SQLWCHAR));
        rc = SQLBindParameter(
            stmt.handle, static_cast<SQLUSMALLINT>(i + 1), SQL_PARAM_INPUT,
            SQL_C_WCHAR, SQL_WVARCHAR, columnSize, 0,
            wide.empty() ? static_cast<SQLPOINTER>(&emptyValue)
                         : static_cast<SQLPOINTER>(wide.data()),
            static_cast<SQLLEN>(wide.size() * sizeof(SQLWCHAR)),
            &indicators[i]);
        if (!succeeded(rc)) {
            error = diagnostics(SQL_HANDLE_STMT, stmt.handle);
            return false;
        }
    }

    rc = SQLExecute(stmt.handle);
    if (!succeeded(rc)) { error = diagnostics(SQL_HANDLE_STMT, stmt.handle); return false; }
    return true;
}

}  // namespace

long long DbValue::asInt(long long fallback) const {
    if (isNull || value.empty()) return fallback;
    char* end = nullptr;
    const long long parsed = std::strtoll(value.c_str(), &end, 10);
    return end == value.c_str() ? fallback : parsed;
}

bool DbValue::asBool(bool fallback) const {
    if (isNull) return fallback;
    // SQL Server BIT comes back as "1" / "0" text.
    return value == "1" || value == "true" || value == "True";
}

Database::Database(std::string connectionString)
    : connectionString_(std::move(connectionString)) {}

bool Database::query(const std::string& sql,
                     const std::vector<std::string>& parameters,
                     std::vector<DbRow>& rows,
                     std::string& error) const {
    rows.clear();
    EnvHandle env;
    DbcHandle dbc;
    StmtHandle stmt;
    std::vector<SQLLEN> indicators;
    std::vector<std::vector<SQLWCHAR>> wideParameters;
    if (!prepareAndExecute(connectionString_, sql, parameters,
                           env, dbc, stmt, indicators, wideParameters,
                           error)) {
        return false;
    }

    // A batch may contain statements with no result set before the
    // SELECT / OUTPUT we care about (for example BEGIN TRANSACTION
    // ... INSERT ... OUTPUT ... COMMIT). Walk through every result
    // set and keep the rows of the ones that have columns.
    while (true) {
        SQLSMALLINT columnCount = 0;
        SQLRETURN rc = SQLNumResultCols(stmt.handle, &columnCount);
        if (!succeeded(rc)) {
            error = diagnostics(SQL_HANDLE_STMT, stmt.handle);
            return false;
        }
        if (columnCount > 0) {
            // Remember the column names so rows read by name.
            std::vector<std::string> columnNames;
            for (SQLSMALLINT col = 1; col <= columnCount; ++col) {
                SQLCHAR name[256] = {};
                SQLSMALLINT nameLength = 0;
                SQLSMALLINT dataType = 0;
                SQLULEN columnSize = 0;
                SQLSMALLINT decimalDigits = 0;
                SQLSMALLINT nullable = 0;
                rc = SQLDescribeColA(stmt.handle, col, name, sizeof(name),
                                     &nameLength, &dataType, &columnSize,
                                     &decimalDigits, &nullable);
                if (!succeeded(rc)) {
                    error = diagnostics(SQL_HANDLE_STMT, stmt.handle);
                    return false;
                }
                columnNames.emplace_back(reinterpret_cast<char*>(name));
            }
            while (true) {
                rc = SQLFetch(stmt.handle);
                if (rc == SQL_NO_DATA) break;
                if (!succeeded(rc)) {
                    error = diagnostics(SQL_HANDLE_STMT, stmt.handle);
                    return false;
                }
                DbRow row;
                for (SQLSMALLINT col = 1; col <= columnCount; ++col) {
                    DbValue cell;
                    // Read as UTF-16 in chunks so long text also
                    // works, then convert the value to UTF-8.
                    std::vector<SQLWCHAR> wideValue;
                    SQLWCHAR buffer[512];
                    while (true) {
                        SQLLEN indicator = 0;
                        rc = SQLGetData(stmt.handle, col, SQL_C_WCHAR,
                                        buffer, sizeof(buffer), &indicator);
                        if (indicator == SQL_NULL_DATA) {
                            cell.isNull = true;
                            wideValue.clear();
                            break;
                        }
                        cell.isNull = false;
                        if (rc == SQL_SUCCESS) {
                            for (size_t k = 0; k < 512 && buffer[k] != 0; ++k) {
                                wideValue.push_back(buffer[k]);
                            }
                            break;
                        }
                        if (rc == SQL_SUCCESS_WITH_INFO) {
                            wideValue.insert(wideValue.end(), buffer,
                                             buffer + 511);
                            continue;
                        }
                        error = diagnostics(SQL_HANDLE_STMT, stmt.handle);
                        return false;
                    }
                    if (!cell.isNull) cell.value = utf16ToUtf8(wideValue);
                    row[columnNames[col - 1]] = cell;
                }
                rows.push_back(std::move(row));
            }
        }
        rc = SQLMoreResults(stmt.handle);
        if (rc == SQL_NO_DATA) break;
        if (!succeeded(rc)) {
            error = diagnostics(SQL_HANDLE_STMT, stmt.handle);
            return false;
        }
    }
    return true;
}

bool Database::execute(const std::string& sql,
                       const std::vector<std::string>& parameters,
                       long long& affectedRows,
                       std::string& error) const {
    affectedRows = 0;
    EnvHandle env;
    DbcHandle dbc;
    StmtHandle stmt;
    std::vector<SQLLEN> indicators;
    std::vector<std::vector<SQLWCHAR>> wideParameters;
    if (!prepareAndExecute(connectionString_, sql, parameters,
                           env, dbc, stmt, indicators, wideParameters,
                           error)) {
        return false;
    }

    // Drain every statement in the batch so transactions commit and
    // errors in later statements are not silently missed.
    affectedRows = 0;
    while (true) {
        SQLLEN count = 0;
        SQLRETURN rc = SQLRowCount(stmt.handle, &count);
        if (!succeeded(rc)) {
            error = diagnostics(SQL_HANDLE_STMT, stmt.handle);
            return false;
        }
        if (count > 0) affectedRows += static_cast<long long>(count);
        rc = SQLMoreResults(stmt.handle);
        if (rc == SQL_NO_DATA) break;
        if (!succeeded(rc)) {
            error = diagnostics(SQL_HANDLE_STMT, stmt.handle);
            return false;
        }
    }
    return true;
}

bool Database::queryInt(const std::string& sql,
                        const std::vector<std::string>& parameters,
                        long long& value,
                        std::string& error) const {
    std::vector<DbRow> rows;
    if (!query(sql, parameters, rows, error)) return false;
    if (rows.empty() || rows[0].empty()) {
        error = "Query returned no rows";
        return false;
    }
    value = rows[0].begin()->second.asInt(0);
    return true;
}

bool Database::testConnection(std::string& error) const {
    long long value = 0;
    return queryInt("SELECT 1", {}, value, error) && value == 1;
}
