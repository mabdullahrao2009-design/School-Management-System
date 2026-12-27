#pragma once
// Shared helpers for the admin route files:
//   AdminRoutes.cpp           dashboard, students, teachers, accounts
//   AdminStructureRoutes.cpp  classes, sections, subjects, assignments
// This header is internal to src/routes (not part of include/) because
// only those two .cpp files use it. Everything here is inline so both
// files can include it without linker errors.

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <string>
#include <vector>

#include "auth/Crypto.h"
#include "auth/Session.h"
#include "db/Database.h"
#include "util/Json.h"

// Implemented in AdminStructureRoutes.cpp, called by registerAdminRoutes.
void registerAdminStructureRoutes(httplib::Server& server, const Database& db);

namespace admin {

using nlohmann::json;

// ------------------------------------------------------------------
// Small text helpers
// ------------------------------------------------------------------

inline std::string trim(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "";
    const size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

inline std::string toLower(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

inline std::string toUpper(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return text;
}

// Counts characters, not bytes, so an Urdu name is measured the same
// way SQL Server measures NVARCHAR length. In UTF-8 every character
// starts with a byte that is NOT in the 0x80..0xBF continuation range.
inline size_t textLength(const std::string& text) {
    size_t count = 0;
    for (unsigned char c : text) {
        if ((c & 0xC0) != 0x80) ++count;
    }
    return count;
}

// Escapes a search text for SQL LIKE ... ESCAPE '\', so a user typing
// "%" or "_" searches for those characters instead of matching
// everything. The result is still bound as a ? parameter.
inline std::string likePattern(const std::string& search) {
    std::string pattern = "%";
    for (char c : search) {
        if (c == '\\' || c == '%' || c == '_' || c == '[') pattern += '\\';
        pattern += c;
    }
    pattern += "%";
    return pattern;
}

// ------------------------------------------------------------------
// Dates (school days are Pakistan Standard Time dates)
// ------------------------------------------------------------------

// Today's date in Pakistan (UTC+5, no daylight saving) as YYYY-MM-DD.
// Computed from UTC so it is correct whatever timezone the Windows PC
// running the server is set to.
inline std::string todayPkt() {
    const std::time_t pkt = std::time(nullptr) + 5 * 60 * 60;
    std::tm parts{};
#ifdef _WIN32
    gmtime_s(&parts, &pkt);
#else
    gmtime_r(&pkt, &parts);
#endif
    char buffer[16] = {};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", &parts);
    return buffer;
}

// Strict YYYY-MM-DD with a real calendar day (2026-02-30 is rejected).
// Valid dates in this format also compare correctly as plain strings.
inline bool isValidDate(const std::string& text) {
    if (text.size() != 10 || text[4] != '-' || text[7] != '-') return false;
    for (size_t i = 0; i < text.size(); ++i) {
        if (i == 4 || i == 7) continue;
        if (!std::isdigit(static_cast<unsigned char>(text[i]))) return false;
    }
    const int year = std::stoi(text.substr(0, 4));
    const int month = std::stoi(text.substr(5, 2));
    const int day = std::stoi(text.substr(8, 2));
    if (year < 1900 || year > 2100 || month < 1 || month > 12 || day < 1) {
        return false;
    }
    static const int kDaysInMonth[] = {31, 28, 31, 30, 31, 30,
                                       31, 31, 30, 31, 30, 31};
    int maxDay = kDaysInMonth[month - 1];
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    if (month == 2 && leap) maxDay = 29;
    return day <= maxDay;
}

// ------------------------------------------------------------------
// Guards and responses
// ------------------------------------------------------------------

// Admin responses contain personal data: never let a browser or proxy
// cache them. Set before the guard so even 401/403 answers carry it.
inline void noStore(httplib::Response& res) {
    res.set_header("Cache-Control", "no-store");
}

// Every admin route starts here: valid session + Admin role (a user
// who still has a temporary password is blocked inside requireRole),
// plus the CSRF header on state-changing requests.
inline bool guardAdmin(const Database& db, const httplib::Request& req,
                       httplib::Response& res, CurrentUser& user,
                       bool needsCsrf) {
    noStore(res);
    if (!requireRole(db, req, res, user, {"Admin"})) return false;
    if (needsCsrf && !requireCsrf(req, res, user)) return false;
    return true;
}

// Parses the JSON request body. Returns false (and sends 400) when the
// body is missing, invalid JSON, or not a JSON object. With
// allowEmpty, a completely empty body counts as {} (used by
// reset-password, where every field is optional).
inline bool parseBody(const httplib::Request& req, httplib::Response& res,
                      json& body, bool allowEmpty = false) {
    if (allowEmpty && trim(req.body).empty()) {
        body = json::object();
        return true;
    }
    try {
        body = json::parse(req.body);
    } catch (...) {
        sendError(res, 400,
                  "Invalid request. Please refresh the page and try again.");
        return false;
    }
    if (!body.is_object()) {
        sendError(res, 400,
                  "Invalid request. Please refresh the page and try again.");
        return false;
    }
    return true;
}

// Path ids arrive as text (the routes match any path segment so a bad
// id can be answered with 400 instead of a generic 404). Only plain
// positive integers are accepted: "5" yes; "0", "-3", "5.5", "abc" no.
inline bool parsePathId(const httplib::Request& req, httplib::Response& res,
                        long long& id) {
    const std::string text = req.matches.size() > 1 ? req.matches[1].str() : "";
    bool ok = !text.empty() && text.size() <= 10;
    for (char c : text) {
        if (!std::isdigit(static_cast<unsigned char>(c))) ok = false;
    }
    id = ok ? std::strtoll(text.c_str(), nullptr, 10) : 0;
    if (!ok || id <= 0 || id > 2147483647LL) {
        sendError(res, 400, "Invalid id in the address.");
        return false;
    }
    return true;
}

// ------------------------------------------------------------------
// Query-string parameters (lists)
// ------------------------------------------------------------------

struct ListParams {
    std::string search;        // trimmed, may be empty
    int page = 1;
    int pageSize = 10;         // capped at 100
    bool includeInactive = false;

    long long offset() const {
        return static_cast<long long>(page - 1) * pageSize;
    }
};

inline int positiveIntOr(const std::string& text, int fallback) {
    if (text.empty()) return fallback;
    for (char c : text) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return fallback;
    }
    const long long value = std::strtoll(text.c_str(), nullptr, 10);
    if (value <= 0 || value > 1000000) return fallback;
    return static_cast<int>(value);
}

inline ListParams listParams(const httplib::Request& req) {
    ListParams params;
    params.search = trim(req.get_param_value("search"));
    params.page = positiveIntOr(req.get_param_value("page"), 1);
    params.pageSize = positiveIntOr(req.get_param_value("pageSize"), 10);
    if (params.pageSize > 100) params.pageSize = 100;
    const std::string include = toLower(trim(req.get_param_value("includeInactive")));
    params.includeInactive = (include == "true" || include == "1");
    return params;
}

// Optional ?classId= / ?teacherId= style filter. Returns false when
// the parameter is present but not a positive integer (caller sends
// 400); present=false means "no filter".
inline bool optionalIdParam(const httplib::Request& req, const char* name,
                            bool& present, long long& value) {
    present = false;
    value = 0;
    if (!req.has_param(name)) return true;
    const std::string text = trim(req.get_param_value(name));
    if (text.empty()) return true;
    const int parsed = positiveIntOr(text, 0);
    if (parsed <= 0) return false;
    present = true;
    value = parsed;
    return true;
}

// The list response shape shared by every list route.
inline void sendList(httplib::Response& res, const json& items,
                     long long total, const ListParams& params) {
    const long long totalPages =
        total == 0 ? 0 : (total + params.pageSize - 1) / params.pageSize;
    sendJson(res, 200,
             {{"items", items},
              {"total", total},
              {"page", params.page},
              {"pageSize", params.pageSize},
              {"totalPages", totalPages}});
}

// ------------------------------------------------------------------
// JSON body fields. Each reader returns false and fills `error` with
// a message naming the field; the handler sends it as 400.
// ------------------------------------------------------------------

// Required text: must be present, a string, non-empty after trimming,
// and within the schema column length. The trimmed value is returned.
inline bool requiredText(const json& body, const char* name,
                         const char* label, size_t maxLength,
                         std::string& value, std::string& error) {
    if (!body.contains(name) || body[name].is_null()) {
        error = std::string(label) + " is required.";
        return false;
    }
    if (!body[name].is_string()) {
        error = std::string(label) + " must be text.";
        return false;
    }
    value = trim(body[name].get<std::string>());
    if (value.empty()) {
        error = std::string(label) + " is required.";
        return false;
    }
    if (textLength(value) > maxLength) {
        error = std::string(label) + " must be at most " +
                std::to_string(maxLength) + " characters.";
        return false;
    }
    return true;
}

// Optional text: absent / null / empty-after-trim all become "" (the
// SQL writes NULLIF(?, '') so they are stored as SQL NULL).
inline bool optionalText(const json& body, const char* name,
                         const char* label, size_t maxLength,
                         std::string& value, std::string& error) {
    value = "";
    if (!body.contains(name) || body[name].is_null()) return true;
    if (!body[name].is_string()) {
        error = std::string(label) + " must be text.";
        return false;
    }
    value = trim(body[name].get<std::string>());
    if (textLength(value) > maxLength) {
        error = std::string(label) + " must be at most " +
                std::to_string(maxLength) + " characters.";
        return false;
    }
    return true;
}

// Reads an integer from a JSON number (or a numeric string, so the
// frontend may send either). Rejects fractions and non-numbers.
inline bool jsonInt(const json& body, const char* name, long long& value) {
    if (!body.contains(name) || body[name].is_null()) return false;
    const json& field = body[name];
    if (field.is_number_integer() || field.is_number_unsigned()) {
        value = field.get<long long>();
        return true;
    }
    if (field.is_string()) {
        const std::string text = trim(field.get<std::string>());
        if (text.empty()) return false;
        char* end = nullptr;
        value = std::strtoll(text.c_str(), &end, 10);
        return end != text.c_str() && *end == '\0';
    }
    return false;
}

// Required positive id / number field (classId, rollNumber, ...).
inline bool requiredId(const json& body, const char* name,
                       const char* label, long long& value,
                       std::string& error) {
    if (!body.contains(name) || body[name].is_null()) {
        error = std::string(label) + " is required.";
        return false;
    }
    if (!jsonInt(body, name, value) || value <= 0 || value > 2147483647LL) {
        error = std::string(label) + " must be a positive number.";
        return false;
    }
    return true;
}

// Optional id field: absent/null means "not given" (present=false).
inline bool optionalId(const json& body, const char* name,
                       const char* label, bool& present, long long& value,
                       std::string& error) {
    present = false;
    value = 0;
    if (!body.contains(name) || body[name].is_null()) return true;
    if (!jsonInt(body, name, value) || value <= 0 || value > 2147483647LL) {
        error = std::string(label) + " must be a positive number.";
        return false;
    }
    present = true;
    return true;
}

// Boolean field (isActive, isClassTeacher). Accepts JSON true/false
// and, leniently, the numbers 1/0.
inline bool boolField(const json& body, const char* name, const char* label,
                      bool required, bool defaultValue, bool& value,
                      std::string& error) {
    value = defaultValue;
    if (!body.contains(name) || body[name].is_null()) {
        if (required) {
            error = std::string(label) + " is required.";
            return false;
        }
        return true;
    }
    const json& field = body[name];
    if (field.is_boolean()) {
        value = field.get<bool>();
        return true;
    }
    long long number = 0;
    if (jsonInt(body, name, number) && (number == 0 || number == 1)) {
        value = number == 1;
        return true;
    }
    error = std::string(label) + " must be true or false.";
    return false;
}

// Optional date field: absent/null/empty becomes "" (stored as NULL);
// otherwise it must be a real YYYY-MM-DD date.
inline bool optionalDate(const json& body, const char* name,
                         const char* label, std::string& value,
                         std::string& error) {
    if (!optionalText(body, name, label, 10, value, error)) return false;
    if (!value.empty() && !isValidDate(value)) {
        error = std::string(label) + " must be a valid date (YYYY-MM-DD).";
        return false;
    }
    return true;
}

// ------------------------------------------------------------------
// Database helpers. Every query is parameterized; values are bound as
// text and SQL casts them (CAST(? AS INT), NULLIF(?, ''), ...).
// ------------------------------------------------------------------

// True when SQL Server rejected a write because of a unique
// constraint/index. Handlers pre-check duplicates for friendly 409
// messages; this catches the race where two admins save at once, so
// the answer is still 409 instead of 500.
inline bool isUniqueViolation(const std::string& dbError) {
    return dbError.find("Violation of UNIQUE KEY") != std::string::npos ||
           dbError.find("Cannot insert duplicate key") != std::string::npos;
}

// Sends 409 with conflictMessage for a unique violation (when given),
// otherwise logs the real error and sends a generic 500. Database
// error text itself is never sent to the browser.
inline void dbFailure(httplib::Response& res, const char* where,
                      const std::string& dbError,
                      const std::string& conflictMessage) {
    if (!conflictMessage.empty() && isUniqueViolation(dbError)) {
        sendError(res, 409, conflictMessage);
        return;
    }
    std::cerr << where << " failed: " << dbError << "\n";
    sendError(res, 500, "Server error. Please try again.");
}

inline bool runQuery(const Database& db, httplib::Response& res,
                     const char* where, const std::string& sql,
                     const std::vector<std::string>& parameters,
                     std::vector<DbRow>& rows,
                     const std::string& conflictMessage = "") {
    std::string dbError;
    if (db.query(sql, parameters, rows, dbError)) return true;
    dbFailure(res, where, dbError, conflictMessage);
    return false;
}

inline bool runExecute(const Database& db, httplib::Response& res,
                       const char* where, const std::string& sql,
                       const std::vector<std::string>& parameters,
                       const std::string& conflictMessage = "") {
    long long affected = 0;
    std::string dbError;
    if (db.execute(sql, parameters, affected, dbError)) return true;
    dbFailure(res, where, dbError, conflictMessage);
    return false;
}

// One-number query (COUNT checks). Returns false after sending 500.
inline bool runCount(const Database& db, httplib::Response& res,
                     const char* where, const std::string& sql,
                     const std::vector<std::string>& parameters,
                     long long& count) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, where, sql, parameters, rows)) return false;
    count = rows.empty() || rows[0].empty() ? 0 : rows[0].begin()->second.asInt(0);
    return true;
}

// History check for hard deletes: the SQL selects one COUNT column per
// referencing table; any non-zero count means "has history".
inline bool hasHistory(const Database& db, httplib::Response& res,
                       const char* where, const std::string& sql,
                       const std::vector<std::string>& parameters,
                       bool& anyHistory) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, where, sql, parameters, rows)) return false;
    anyHistory = false;
    if (!rows.empty()) {
        for (const auto& column : rows[0]) {
            if (column.second.asInt(0) > 0) anyHistory = true;
        }
    }
    return true;
}

// Audit trail for admin changes. Details must never contain passwords
// or hashes. This runs after the main change has saved; if the audit
// insert itself fails we log it instead of failing the request (the
// change is already done, and an error reply would make the admin
// retry and create a duplicate).
inline void writeAudit(const Database& db, long long adminUserId,
                       const std::string& action,
                       const std::string& entityType, long long entityId,
                       const json& details) {
    long long affected = 0;
    std::string dbError;
    const bool ok = db.execute(
        "INSERT INTO dbo.AuditLog (UserId, Action, EntityType, EntityId, "
        "DetailsJson) VALUES (CAST(? AS INT), ?, ?, CAST(? AS INT), ?)",
        {std::to_string(adminUserId), action, entityType,
         std::to_string(entityId), details.dump()},
        affected, dbError);
    if (!ok) std::cerr << "Audit log write failed: " << dbError << "\n";
}

// ------------------------------------------------------------------
// Row -> JSON value helpers (SQL NULL becomes JSON null)
// ------------------------------------------------------------------

inline json textOrNull(const DbValue& value) {
    return value.isNull ? json(nullptr) : json(value.value);
}

inline json intOrNull(const DbValue& value) {
    return value.isNull ? json(nullptr) : json(value.asInt());
}

inline json boolOrNull(const DbValue& value) {
    return value.isNull ? json(nullptr) : json(value.asBool(false));
}

// Rounds to 2 decimals for money amounts returned as JSON numbers.
inline double moneyNumber(const DbValue& value) {
    const double amount = value.isNull ? 0.0 : std::strtod(value.value.c_str(), nullptr);
    return std::round(amount * 100.0) / 100.0;
}

// ------------------------------------------------------------------
// Temporary passwords
// ------------------------------------------------------------------

// Generates a temporary password with unbiased random numbers
// from the Windows BCrypt RNG (rejection sampling, no modulo bias).
// numbers. The alphabet avoids look-alike characters (0/O, 1/l/I) so
// the admin can read it out or copy it without mistakes. Always at
// least 10 characters with a letter and a digit, so it passes the
// normal password rule; the user must still change it at first login.
// Uniform random index in [0, bound) without modulo bias.
inline size_t randomIndexBelow(size_t bound) {
    const unsigned int limit =
        256u - (256u % static_cast<unsigned int>(bound));
    std::vector<unsigned char> byte(1);
    while (true) {
        if (!crypto::randomBytes(byte)) return 0;
        if (byte[0] < limit) return byte[0] % bound;
    }
}

inline std::string generateTemporaryPassword() {
    static const char kLetters[] =
        "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnpqrstuvwxyz";
    static const char kDigits[] = "23456789";
    const std::string alphabet = std::string(kLetters) + kDigits;
    std::string password;
    for (int i = 0; i < 12; ++i) {
        password += alphabet[randomIndexBelow(alphabet.size())];
    }
    // Guarantee one letter and one digit whatever was drawn.
    password[0] = kLetters[randomIndexBelow(sizeof(kLetters) - 1)];
    password[1] = kDigits[randomIndexBelow(sizeof(kDigits) - 1)];
    return password;
}

}  // namespace admin
