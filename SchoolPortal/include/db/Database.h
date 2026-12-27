#pragma once
#include <map>
#include <string>
#include <vector>

// SQL Server access through ODBC Driver 18.
//
// Rules for the whole project:
//  - Always use parameterized queries (the ? placeholders below).
//    Never build SQL by joining user input into a string.
//  - A new ODBC connection is opened per operation. This is simple
//    and safe for a school portal; a connection pool can be added
//    later if the load ever needs it.
//
// adds generic helpers (query / execute) on top of the
// queryInt / testConnection helpers.

// One column value. isNull tells SQL NULL apart from an empty string,
// which matters for columns such as LockedUntilUtc or StudentId.
struct DbValue {
    bool isNull = true;
    std::string value;  // text form of the value (numbers, dates, bits)

    // Convenience readers. They return the fallback for NULL or for
    // values that do not parse, so callers stay short and safe.
    long long asInt(long long fallback = 0) const;
    bool asBool(bool fallback = false) const;
};

// One result row: column name -> value. Column names come from the
// SELECT list, so always give computed columns an alias (AS Name).
using DbRow = std::map<std::string, DbValue>;

class Database {
public:
    explicit Database(std::string connectionString);

    bool isConfigured() const { return !connectionString_.empty(); }

    // test: can C++ connect to SQL Server and run SELECT 1?
    bool testConnection(std::string& error) const;

    // Runs a query that returns one integer, e.g. SELECT COUNT(*) ...
    // Text parameters are bound safely with SQLBindParameter.
    bool queryInt(const std::string& sql,
                  const std::vector<std::string>& parameters,
                  long long& value,
                  std::string& error) const;

    // Runs a SELECT and returns every row. All values come
    // back as UTF-8 text; use DbValue::asInt()/asBool() where needed.
    // Parameters are UTF-8 in C++ and are converted to UTF-16 and
    // bound as SQL_WVARCHAR, so Urdu/Unicode text is stored correctly
    // in NVARCHAR columns; SQL Server converts the text to INT /
    // DATETIME2 / BIT columns automatically where needed.
    bool query(const std::string& sql,
               const std::vector<std::string>& parameters,
               std::vector<DbRow>& rows,
               std::string& error) const;

    // Runs an INSERT / UPDATE / DELETE and reports how many
    // rows were affected (0 often means "nothing matched").
    bool execute(const std::string& sql,
                 const std::vector<std::string>& parameters,
                 long long& affectedRows,
                 std::string& error) const;

private:
    std::string connectionString_;
};
