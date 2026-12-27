// Admin routes (fees, timetable, reports): fees + payments, admin timetable
// (entries + official PDF upload/download/delete), school-wide
// holidays, school-wide announcements, CSV student import, student
// promotion, JSON reports and the audit-log viewer.
// (Contract summary in routes/AdminRoutes.h; shared helpers reused
// from AdminCommon.h, same patterns as the earlier admin files.)
//
// Rules followed by every handler below:
//   - guardAdmin first: Admin role always, CSRF header on writes
//     (including the multipart timetable upload), no-store responses.
//   - All SQL is parameterized; user input is only ever a ?
//     parameter. WHERE clauses are assembled from fixed fragments.
//   - Multi-table writes run as one SQL batch inside
//     BEGIN TRANSACTION / COMMIT with SET XACT_ABORT ON, because
//     each Database call opens a new connection.
//   - Every write writes an AuditLog row (never passwords/hashes).
//   - Money/marks are JSON numbers rounded to 2 decimals; dates are
//     Pakistan (PKT) dates; amounts in messages are in Rs.
//
// Decisions (also in docs/PHASE_7_NOTES.md):
//   - Fee amount may be 0 (a free month); such a fee reads "Paid",
//     matching the student fee calculation. Overpayment is
//     rejected with 409, including under a race (the payment insert
//     itself is conditional on the remaining amount).
//   - The official timetable PDF is at most 5 MB, must have a .pdf
//     name and start with %PDF-. It is stored under a generated
//     name in config.uploadsPath; replacing/deleting removes the
//     old physical file best-effort after the database change.
//   - CSV import is all-or-nothing and uses OPENJSON so 1000 rows
//     stay a single parameter (SQL Server allows 2100 parameters
//     per batch, so one INSERT per student would break at ~190).

#include "routes/AdminRoutes.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "AdminCommon.h"

namespace {

using namespace admin;

// ==================================================================
// Small helpers
// ==================================================================

double round2(double value) { return std::round(value * 100.0) / 100.0; }

double decimalValue(const DbValue& value) {
    if (value.isNull) return 0.0;
    return round2(std::strtod(value.value.c_str(), nullptr));
}

json decimalOrNull(const DbValue& value) {
    if (value.isNull) return json(nullptr);
    return json(decimalValue(value));
}

std::string decimalText(double value) {
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%.2f", round2(value));
    return buffer;
}

// "Rs. 1,500.00" for messages the admin reads.
std::string moneyText(double value) {
    const std::string plain = decimalText(value);
    const size_t dot = plain.find('.');
    std::string whole = plain.substr(0, dot);
    const std::string fraction =
        dot == std::string::npos ? "" : plain.substr(dot);
    const bool negative = !whole.empty() && whole[0] == '-';
    if (negative) whole = whole.substr(1);
    std::string grouped;
    int digits = 0;
    for (size_t i = whole.size(); i-- > 0;) {
        grouped = whole[i] + grouped;
        if (++digits % 3 == 0 && i > 0) grouped = "," + grouped;
    }
    return std::string("Rs. ") + (negative ? "-" : "") + grouped + fraction;
}

std::string monthLabel(int year, int month) {
    static const char* kNames[] = {"January",   "February", "March",
                                   "April",     "May",      "June",
                                   "July",      "August",   "September",
                                   "October",   "November", "December"};
    if (month < 1 || month > 12) return std::to_string(year);
    return std::string(kNames[month - 1]) + " " + std::to_string(year);
}

// Reads a money/marks field: JSON number or numeric string, rounded
// to 2 decimals. Absent / null / empty string means "not given"
// (present=false) unless required. Same behaviour as the teacher
// marks reader.
bool moneyValue(const json& body, const char* name, const char* label,
                bool required, bool& present, double& value,
                std::string& error) {
    present = false;
    value = 0;
    if (!body.contains(name) || body[name].is_null()) {
        if (required) error = std::string(label) + " is required.";
        return !required;
    }
    const json& field = body[name];
    if (field.is_string()) {
        const std::string text = trim(field.get<std::string>());
        if (text.empty()) {
            if (required) error = std::string(label) + " is required.";
            return !required;
        }
        char* end = nullptr;
        value = std::strtod(text.c_str(), &end);
        if (end == text.c_str() || *end != '\0') {
            error = std::string(label) + " must be a number.";
            return false;
        }
    } else if (field.is_number_integer() || field.is_number_unsigned()) {
        value = static_cast<double>(field.get<long long>());
    } else {
        try {
            value = field.get<double>();
        } catch (...) {
            error = std::string(label) + " must be a number.";
            return false;
        }
    }
    if (!std::isfinite(value)) {
        error = std::string(label) + " must be a number.";
        return false;
    }
    value = round2(value);
    present = true;
    return true;
}

// DECIMAL(12,2) ceiling for fee/payment amounts.
constexpr double kMaxMoney = 9999999999.99;

// Optional ?month= / ?year= style integer. Returns false when the
// parameter is present but not a plain non-negative integer.
bool optionalIntParam(const httplib::Request& req, const char* name,
                      bool& present, long long& value) {
    present = false;
    value = 0;
    if (!req.has_param(name)) return true;
    const std::string text = trim(req.get_param_value(name));
    if (text.empty()) return true;
    if (text.size() > 6) return false;
    for (char c : text) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    }
    present = true;
    value = std::strtoll(text.c_str(), nullptr, 10);
    return true;
}

// Day of week, 0 = Sunday .. 6 = Saturday (days-from-civil integer
// arithmetic, same as StudentRoutes, so no timezone can shift it).
long long daysFromCivil(int year, int month, int day) {
    year -= month <= 2 ? 1 : 0;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const int yearOfEra = year - era * 400;                    // [0, 399]
    const int dayOfYear =
        (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int dayOfEra =
        yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    return static_cast<long long>(era) * 146097 + dayOfEra - 719468;
}

bool isWeekendDate(const std::string& date) {
    const int year = std::stoi(date.substr(0, 4));
    const int month = std::stoi(date.substr(5, 2));
    const int day = std::stoi(date.substr(8, 2));
    long long weekday = (daysFromCivil(year, month, day) + 4) % 7;
    if (weekday < 0) weekday += 7;
    return weekday == 0 || weekday == 6;  // Sunday / Saturday
}

// Runs a write and reports affected rows (needed where a conditional
// UPDATE/INSERT returning 0 rows means "conflict", not an error).
bool executeAffected(const Database& db, httplib::Response& res,
                     const char* where, const std::string& sql,
                     const std::vector<std::string>& parameters,
                     long long& affected,
                     const std::string& conflictMessage = "") {
    std::string dbError;
    if (db.execute(sql, parameters, affected, dbError)) return true;
    dbFailure(res, where, dbError, conflictMessage);
    return false;
}

// Class lookup shared by the handlers. found=false means the
// id does not exist (caller answers 404); inactive classes are
// reported so write handlers can answer 409.
bool lookupClass(const Database& db, httplib::Response& res,
                 long long classId, bool& found, bool& isActive,
                 std::string& label, std::string& academicYear) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin class lookup ",
                  "SELECT c.IsActive AS IsActive, "
                  "c.Name + '-' + sec.Name AS ClassLabel, "
                  "c.AcademicYear AS AcademicYear "
                  "FROM dbo.Classes c "
                  "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                  "WHERE c.Id = CAST(? AS INT)",
                  {std::to_string(classId)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) {
        isActive = rows[0].at("IsActive").asBool(false);
        label = rows[0].at("ClassLabel").value;
        academicYear = rows[0].at("AcademicYear").value;
    }
    return true;
}

// ==================================================================
// Fees
// ==================================================================

// One fee row with the total paid so far, the student, and the class
// of the student's ACTIVE enrollment (null when there is none - the
// fee still belongs to the student). The derived table lets the
// status filter and the summary use PaidAmount directly; every join
// is one-to-one, so sums are never duplicated.
const char* kFeeFrom =
    "FROM (SELECT f.Id AS Id, f.StudentId AS StudentId, "
    "f.FeeMonth AS FeeMonth, f.FeeYear AS FeeYear, "
    "f.Amount AS Amount, f.DueDate AS DueDate, "
    "COALESCE((SELECT SUM(p.AmountPaid) FROM dbo.Payments p "
    "          WHERE p.FeeId = f.Id), 0) AS PaidAmount "
    "FROM dbo.Fees f) x "
    "JOIN dbo.Students s ON s.Id = x.StudentId "
    "LEFT JOIN dbo.Enrollments e ON e.StudentId = s.Id "
    "  AND e.Status = 'Active' "
    "LEFT JOIN dbo.Classes c ON c.Id = e.ClassId "
    "LEFT JOIN dbo.Sections sec ON sec.Id = c.SectionId ";

const char* kFeeSelect =
    "SELECT x.Id AS Id, x.StudentId AS StudentId, "
    "s.FullName AS StudentName, s.FatherName AS FatherName, "
    "s.RegistrationNumber AS RegistrationNumber, "
    "e.ClassId AS ClassId, e.RollNumber AS RollNumber, "
    "CASE WHEN c.Id IS NULL THEN NULL "
    "ELSE c.Name + '-' + sec.Name END AS ClassLabel, "
    "x.FeeMonth AS FeeMonth, x.FeeYear AS FeeYear, "
    "x.Amount AS Amount, x.PaidAmount AS PaidAmount, "
    "CONVERT(VARCHAR(10), x.DueDate, 23) AS DueDate ";

struct FeeCalc {
    double amount = 0.0;
    double paid = 0.0;
    double remaining = 0.0;
    std::string status = "Unpaid";
};

// Same status rule as the student portal: a zero-amount fee is "Paid".
FeeCalc calcFee(const DbRow& row) {
    FeeCalc fee;
    fee.amount = decimalValue(row.at("Amount"));
    fee.paid = decimalValue(row.at("PaidAmount"));
    fee.remaining =
        fee.amount > fee.paid ? round2(fee.amount - fee.paid) : 0.0;
    if (fee.amount <= 0 || fee.paid >= fee.amount) {
        fee.status = "Paid";
    } else if (fee.paid > 0) {
        fee.status = "Partially Paid";
    } else {
        fee.status = "Unpaid";
    }
    return fee;
}

json feeJson(const DbRow& row) {
    const FeeCalc calc = calcFee(row);
    const long long feeMonth = row.at("FeeMonth").asInt();
    const long long feeYear = row.at("FeeYear").asInt();
    return {{"id", row.at("Id").asInt()},
            {"studentId", row.at("StudentId").asInt()},
            {"studentName", row.at("StudentName").value},
            {"fatherName", row.at("FatherName").value},
            {"registrationNumber", row.at("RegistrationNumber").value},
            {"rollNumber", intOrNull(row.at("RollNumber"))},
            {"classId", intOrNull(row.at("ClassId"))},
            {"classLabel", textOrNull(row.at("ClassLabel"))},
            {"feeMonth", feeMonth},
            {"feeYear", feeYear},
            {"monthLabel", monthLabel(static_cast<int>(feeYear),
                                      static_cast<int>(feeMonth))},
            {"amount", calc.amount},
            {"paid", calc.paid},
            {"remaining", calc.remaining},
            {"status", calc.status},
            {"dueDate", row.at("DueDate").value}};
}

// Loads one fee item. Returns false after sending 500; found=false
// (no response sent) when the id does not exist.
bool fetchFee(const Database& db, httplib::Response& res, long long feeId,
              json& item, bool& found) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin fee lookup",
                  std::string(kFeeSelect) + kFeeFrom +
                      "WHERE x.Id = CAST(? AS INT)",
                  {std::to_string(feeId)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) item = feeJson(rows[0]);
    return true;
}

// Canonical fee status from the ?status= filter. Accepts the exact
// display values plus unpaid/partial/paid, case-insensitive. Empty
// input means "no filter" (status=""); false means invalid (400).
bool parseFeeStatus(const std::string& text, std::string& status) {
    const std::string lower = toLower(trim(text));
    if (lower.empty()) {
        status = "";
        return true;
    }
    if (lower == "unpaid") status = "Unpaid";
    else if (lower == "partial" || lower == "partially paid")
        status = "Partially Paid";
    else if (lower == "paid") status = "Paid";
    else return false;
    return true;
}

struct FeeFilter {
    std::string search;
    bool hasClass = false;
    long long classId = 0;
    bool hasMonth = false;
    long long month = 0;
    bool hasYear = false;
    long long year = 0;
    std::string status;      // "", Unpaid, Partially Paid, Paid
    bool unpaidOnly = false; // unpaid + partially paid (the /unpaid list)
};

// Fixed fragments + bound parameters only.
std::string feeWhere(const FeeFilter& filter,
                     std::vector<std::string>& parameters) {
    std::string where = "WHERE 1 = 1 ";
    if (filter.hasClass) {
        where += "AND e.ClassId = CAST(? AS INT) ";
        parameters.push_back(std::to_string(filter.classId));
    }
    if (filter.hasMonth) {
        where += "AND x.FeeMonth = CAST(? AS INT) ";
        parameters.push_back(std::to_string(filter.month));
    }
    if (filter.hasYear) {
        where += "AND x.FeeYear = CAST(? AS INT) ";
        parameters.push_back(std::to_string(filter.year));
    }
    if (filter.unpaidOnly) {
        where += "AND x.Amount > x.PaidAmount ";
    } else if (filter.status == "Unpaid") {
        where += "AND x.Amount > 0 AND x.PaidAmount = 0 ";
    } else if (filter.status == "Partially Paid") {
        where += "AND x.PaidAmount > 0 AND x.PaidAmount < x.Amount ";
    } else if (filter.status == "Paid") {
        where += "AND (x.Amount <= 0 OR x.PaidAmount >= x.Amount) ";
    }
    if (!filter.search.empty()) {
        where +=
            "AND (s.FullName LIKE ? ESCAPE '\\' "
            "OR s.RegistrationNumber LIKE ? ESCAPE '\\' "
            "OR (c.Name + '-' + sec.Name) LIKE ? ESCAPE '\\') ";
        parameters.insert(parameters.end(), 3, likePattern(filter.search));
    }
    return where;
}

// Summary over the FULL filter (not just the page), plus the
// per-status counts the fees report needs.
bool feeSummary(const Database& db, httplib::Response& res,
                const std::string& where,
                const std::vector<std::string>& parameters, json& summary,
                long long& total) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin fee summary",
                  "SELECT COUNT(*) AS Total, "
                  "COALESCE(SUM(x.Amount), 0) AS TotalBilled, "
                  "COALESCE(SUM(x.PaidAmount), 0) AS TotalCollected, "
                  "COALESCE(SUM(CASE WHEN x.Amount > x.PaidAmount "
                  "THEN x.Amount - x.PaidAmount ELSE 0 END), 0) "
                  "AS TotalOutstanding, "
                  "COALESCE(SUM(CASE WHEN x.Amount <= 0 "
                  "OR x.PaidAmount >= x.Amount THEN 1 ELSE 0 END), 0) "
                  "AS PaidCount, "
                  "COALESCE(SUM(CASE WHEN x.PaidAmount > 0 "
                  "AND x.PaidAmount < x.Amount THEN 1 ELSE 0 END), 0) "
                  "AS PartialCount, "
                  "COALESCE(SUM(CASE WHEN x.Amount > 0 "
                  "AND x.PaidAmount = 0 THEN 1 ELSE 0 END), 0) "
                  "AS UnpaidCount " +
                      std::string(kFeeFrom) + where,
                  parameters, rows)) {
        return false;
    }
    const DbRow& row = rows[0];
    total = row.at("Total").asInt();
    summary = {{"count", total},
               {"totalBilled", decimalValue(row.at("TotalBilled"))},
               {"totalCollected", decimalValue(row.at("TotalCollected"))},
               {"totalOutstanding",
                decimalValue(row.at("TotalOutstanding"))},
               {"paidCount", row.at("PaidCount").asInt()},
               {"partialCount", row.at("PartialCount").asInt()},
               {"unpaidCount", row.at("UnpaidCount").asInt()}};
    return true;
}

// Reads the shared fee list filters. Sends 400 itself on bad input.
bool readFeeFilter(const httplib::Request& req, httplib::Response& res,
                   bool unpaidOnly, FeeFilter& filter) {
    filter.unpaidOnly = unpaidOnly;
    filter.search = trim(req.get_param_value("search"));
    if (!optionalIdParam(req, "classId", filter.hasClass, filter.classId)) {
        sendError(res, 400, "classId must be a positive number.");
        return false;
    }
    if (!optionalIntParam(req, "month", filter.hasMonth, filter.month) ||
        (filter.hasMonth && (filter.month < 1 || filter.month > 12))) {
        sendError(res, 400, "Month must be between 1 and 12.");
        return false;
    }
    if (!optionalIntParam(req, "year", filter.hasYear, filter.year) ||
        (filter.hasYear && (filter.year < 2000 || filter.year > 2100))) {
        sendError(res, 400, "Year must be between 2000 and 2100.");
        return false;
    }
    if (!unpaidOnly &&
        !parseFeeStatus(req.get_param_value("status"), filter.status)) {
        sendError(res, 400,
                  "Status must be Unpaid, Partially Paid or Paid.");
        return false;
    }
    return true;
}

// GET /api/admin/fees and GET /api/admin/fees/unpaid
// Paginated list + summary over the full filter. The unpaid list is
// ordered by due date (most overdue first); the full list newest
// fee month first.
void listFees(const Database& db, const httplib::Request& req,
              httplib::Response& res, bool unpaidOnly) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;
    const ListParams params = listParams(req);
    FeeFilter filter;
    if (!readFeeFilter(req, res, unpaidOnly, filter)) return;

    std::vector<std::string> parameters;
    const std::string where = feeWhere(filter, parameters);
    json summary;
    long long total = 0;
    if (!feeSummary(db, res, where, parameters, summary, total)) return;

    std::vector<std::string> pageParameters = parameters;
    pageParameters.push_back(std::to_string(params.offset()));
    pageParameters.push_back(std::to_string(params.pageSize));
    const std::string orderBy =
        unpaidOnly
            ? "ORDER BY x.DueDate ASC, s.FullName, x.Id "
            : "ORDER BY x.FeeYear DESC, x.FeeMonth DESC, "
              "ClassLabel, s.FullName, x.Id ";
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin fee list",
                  std::string(kFeeSelect) + kFeeFrom + where + orderBy +
                      "OFFSET CAST(? AS INT) ROWS "
                      "FETCH NEXT CAST(? AS INT) ROWS ONLY",
                  pageParameters, rows)) {
        return;
    }
    json items = json::array();
    for (const DbRow& row : rows) items.push_back(feeJson(row));
    const long long totalPages =
        total == 0 ? 0 : (total + params.pageSize - 1) / params.pageSize;
    // The list summary carries exactly the contract fields; the
    // per-status counts belong to the fees report.
    sendJson(res, 200,
             {{"items", items},
              {"total", total},
              {"page", params.page},
              {"pageSize", params.pageSize},
              {"totalPages", totalPages},
              {"summary",
               {{"count", summary["count"]},
                {"totalBilled", summary["totalBilled"]},
                {"totalCollected", summary["totalCollected"]},
                {"totalOutstanding", summary["totalOutstanding"]}}}});
}

// POST /api/admin/fees
// Single: {studentId, feeMonth, feeYear, amount, dueDate}
// Bulk:   {classId, feeMonth, feeYear, amount, dueDate} - one fee
//         for every active enrolled student of the class who does
//         not have one for that month yet; the rest are skipped and
//         reported. Exactly one of studentId/classId must be given.
// Amount 0 is allowed (free month; the fee reads "Paid").
void createFee(const Database& db, const httplib::Request& req,
               httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    std::string error;
    bool hasStudent = false;
    bool hasClass = false;
    long long studentId = 0;
    long long classId = 0;
    if (!optionalId(body, "studentId", "Student", hasStudent, studentId,
                    error) ||
        !optionalId(body, "classId", "Class", hasClass, classId, error)) {
        sendError(res, 400, error);
        return;
    }
    if (hasStudent == hasClass) {
        sendError(res, 400,
                  "Give either studentId (one student) or classId "
                  "(whole class), not both.");
        return;
    }
    long long feeMonth = 0;
    long long feeYear = 0;
    if (!jsonInt(body, "feeMonth", feeMonth) || feeMonth < 1 ||
        feeMonth > 12) {
        sendError(res, 400, "Fee month must be between 1 and 12.");
        return;
    }
    if (!jsonInt(body, "feeYear", feeYear) || feeYear < 2000 ||
        feeYear > 2100) {
        sendError(res, 400, "Fee year must be between 2000 and 2100.");
        return;
    }
    bool amountPresent = false;
    double amount = 0;
    if (!moneyValue(body, "amount", "Amount", true, amountPresent, amount,
                    error)) {
        sendError(res, 400, error);
        return;
    }
    if (amount < 0 || amount > kMaxMoney) {
        sendError(res, 400, "Amount must be 0 or more.");
        return;
    }
    std::string dueDate;
    if (!requiredText(body, "dueDate", "Due date", 10, dueDate, error)) {
        sendError(res, 400, error);
        return;
    }
    if (!isValidDate(dueDate)) {
        sendError(res, 400, "Due date must be a valid date (YYYY-MM-DD).");
        return;
    }
    const std::string label =
        monthLabel(static_cast<int>(feeYear), static_cast<int>(feeMonth));

    if (hasStudent) {
        std::vector<DbRow> rows;
        if (!runQuery(db, res, "Admin fee student lookup",
                      "SELECT FullName AS FullName, IsActive AS IsActive "
                      "FROM dbo.Students WHERE Id = CAST(? AS INT)",
                      {std::to_string(studentId)}, rows)) {
            return;
        }
        if (rows.empty()) {
            sendError(res, 404, "Student not found.");
            return;
        }
        const std::string studentName = rows[0].at("FullName").value;
        if (!rows[0].at("IsActive").asBool(false)) {
            sendError(res, 409,
                      studentName +
                          " is not an active student, so a fee cannot "
                          "be added.");
            return;
        }
        long long count = 0;
        if (!runCount(db, res, "Admin fee duplicate check",
                      "SELECT COUNT(*) AS Total FROM dbo.Fees "
                      "WHERE StudentId = CAST(? AS INT) "
                      "AND FeeMonth = CAST(? AS INT) "
                      "AND FeeYear = CAST(? AS INT)",
                      {std::to_string(studentId),
                       std::to_string(feeMonth), std::to_string(feeYear)},
                      count)) {
            return;
        }
        if (count > 0) {
            sendError(res, 409,
                      "A fee for " + studentName + " already exists for " +
                          label + ".");
            return;
        }
        if (!runQuery(db, res, "Admin fee create",
                      "INSERT INTO dbo.Fees (StudentId, FeeMonth, "
                      "FeeYear, Amount, DueDate) OUTPUT INSERTED.Id AS Id "
                      "VALUES (CAST(? AS INT), CAST(? AS INT), "
                      "CAST(? AS INT), CAST(? AS DECIMAL(12,2)), "
                      "CAST(? AS DATE))",
                      {std::to_string(studentId),
                       std::to_string(feeMonth), std::to_string(feeYear),
                       decimalText(amount), dueDate},
                      rows,
                      "A fee for this student already exists for " + label +
                          ". Please refresh and try again.")) {
            return;
        }
        const long long feeId = rows.empty() ? 0 : rows[0].at("Id").asInt();
        writeAudit(db, user.userId, "CreateFee", "Fee", feeId,
                   {{"studentId", studentId},
                    {"studentName", studentName},
                    {"feeMonth", feeMonth},
                    {"feeYear", feeYear},
                    {"amount", amount},
                    {"dueDate", dueDate}});
        json item;
        bool found = false;
        if (!fetchFee(db, res, feeId, item, found)) return;
        sendJson(res, 201,
                 {{"message", "Fee added successfully."}, {"fee", item}});
        return;
    }

    // Bulk: whole class.
    bool classFound = false;
    bool classActive = false;
    std::string classLabel;
    std::string academicYear;
    if (!lookupClass(db, res, classId, classFound, classActive, classLabel,
                     academicYear)) {
        return;
    }
    if (!classFound) {
        sendError(res, 404, "Class not found.");
        return;
    }
    if (!classActive) {
        sendError(res, 409,
                  "Class " + classLabel +
                      " is inactive. Please choose an active class.");
        return;
    }
    // Who would be skipped (fee already exists for this month)?
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin fee bulk students",
                  "SELECT s.Id AS StudentId, s.FullName AS StudentName, "
                  "s.RegistrationNumber AS RegistrationNumber, "
                  "CASE WHEN EXISTS (SELECT 1 FROM dbo.Fees f "
                  "  WHERE f.StudentId = s.Id "
                  "  AND f.FeeMonth = CAST(? AS INT) "
                  "  AND f.FeeYear = CAST(? AS INT)) "
                  "THEN 1 ELSE 0 END AS HasFee "
                  "FROM dbo.Enrollments e "
                  "JOIN dbo.Students s ON s.Id = e.StudentId "
                  "  AND s.IsActive = 1 "
                  "WHERE e.ClassId = CAST(? AS INT) "
                  "AND e.Status = 'Active' "
                  "ORDER BY e.RollNumber, s.FullName",
                  {std::to_string(feeMonth), std::to_string(feeYear),
                   std::to_string(classId)},
                  rows)) {
        return;
    }
    json skippedStudents = json::array();
    for (const DbRow& row : rows) {
        if (!row.at("HasFee").asBool(false)) continue;
        skippedStudents.push_back(
            {{"studentId", row.at("StudentId").asInt()},
             {"studentName", row.at("StudentName").value},
             {"registrationNumber", row.at("RegistrationNumber").value},
             {"reason", "Fee already exists for " + label + "."}});
    }
    // One set-based insert; NOT EXISTS keeps it correct even if a fee
    // was added between the check above and this insert.
    long long created = 0;
    if (!executeAffected(
            db, res, "Admin fee bulk create",
            "INSERT INTO dbo.Fees (StudentId, FeeMonth, FeeYear, "
            "Amount, DueDate) "
            "SELECT e.StudentId, CAST(? AS INT), CAST(? AS INT), "
            "CAST(? AS DECIMAL(12,2)), CAST(? AS DATE) "
            "FROM dbo.Enrollments e "
            "JOIN dbo.Students s ON s.Id = e.StudentId "
            "  AND s.IsActive = 1 "
            "WHERE e.ClassId = CAST(? AS INT) AND e.Status = 'Active' "
            "AND NOT EXISTS (SELECT 1 FROM dbo.Fees f "
            "  WHERE f.StudentId = e.StudentId "
            "  AND f.FeeMonth = CAST(? AS INT) "
            "  AND f.FeeYear = CAST(? AS INT))",
            {std::to_string(feeMonth), std::to_string(feeYear),
             decimalText(amount), dueDate, std::to_string(classId),
             std::to_string(feeMonth), std::to_string(feeYear)},
            created,
            "Fees for this class and month were just added by someone "
            "else. Please refresh and try again.")) {
        return;
    }
    const long long skipped =
        static_cast<long long>(skippedStudents.size());
    writeAudit(db, user.userId, "CreateFeesBulk", "Fee", 0,
               {{"classId", classId},
                {"classLabel", classLabel},
                {"feeMonth", feeMonth},
                {"feeYear", feeYear},
                {"amount", amount},
                {"dueDate", dueDate},
                {"created", created},
                {"skipped", skipped}});
    sendJson(res, 201,
             {{"message",
               "Fees added for class " + classLabel + " (" + label +
                   "): " + std::to_string(created) + " created, " +
                   std::to_string(skipped) + " skipped."},
              {"created", created},
              {"skipped", skipped},
              {"skippedStudents", skippedStudents}});
}

// GET /api/admin/fees/{id} - fee item plus its payments.
void getFee(const Database& db, const httplib::Request& req,
            httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;
    long long feeId = 0;
    if (!parsePathId(req, res, feeId)) return;
    json item;
    bool found = false;
    if (!fetchFee(db, res, feeId, item, found)) return;
    if (!found) {
        sendError(res, 404, "Fee not found.");
        return;
    }
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin fee payments",
                  "SELECT p.Id AS Id, p.AmountPaid AS AmountPaid, "
                  "CONVERT(VARCHAR(10), p.PaidOn, 23) AS PaidOn, "
                  "p.Method AS Method, p.Note AS Note, "
                  "COALESCE(t.FullName, st.FullName, "
                  "CASE WHEN u.Role = 'Admin' THEN 'Administrator' "
                  "ELSE u.LoginId END) AS ReceivedByName "
                  "FROM dbo.Payments p "
                  "JOIN dbo.Users u ON u.Id = p.ReceivedByUserId "
                  "LEFT JOIN dbo.Teachers t ON t.Id = u.TeacherId "
                  "LEFT JOIN dbo.Students st ON st.Id = u.StudentId "
                  "WHERE p.FeeId = CAST(? AS INT) "
                  "ORDER BY p.PaidOn, p.Id",
                  {std::to_string(feeId)}, rows)) {
        return;
    }
    json payments = json::array();
    for (const DbRow& row : rows) {
        payments.push_back(
            {{"id", row.at("Id").asInt()},
             {"amountPaid", decimalValue(row.at("AmountPaid"))},
             {"paidOn", row.at("PaidOn").value},
             {"method", textOrNull(row.at("Method"))},
             {"note", textOrNull(row.at("Note"))},
             {"receivedByName", row.at("ReceivedByName").value}});
    }
    item["payments"] = payments;
    sendJson(res, 200, {{"fee", item}});
}

// PUT /api/admin/fees/{id} {amount, dueDate}
// The amount may not drop below what is already paid (409). The
// UPDATE itself carries that condition, so a payment recorded at
// the same moment cannot be undercut either.
void updateFee(const Database& db, const httplib::Request& req,
               httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long feeId = 0;
    if (!parsePathId(req, res, feeId)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    std::string error;
    bool amountPresent = false;
    double amount = 0;
    if (!moneyValue(body, "amount", "Amount", true, amountPresent, amount,
                    error)) {
        sendError(res, 400, error);
        return;
    }
    if (amount < 0 || amount > kMaxMoney) {
        sendError(res, 400, "Amount must be 0 or more.");
        return;
    }
    std::string dueDate;
    if (!requiredText(body, "dueDate", "Due date", 10, dueDate, error)) {
        sendError(res, 400, error);
        return;
    }
    if (!isValidDate(dueDate)) {
        sendError(res, 400, "Due date must be a valid date (YYYY-MM-DD).");
        return;
    }

    json before;
    bool found = false;
    if (!fetchFee(db, res, feeId, before, found)) return;
    if (!found) {
        sendError(res, 404, "Fee not found.");
        return;
    }
    const double paid = before["paid"].get<double>();
    if (amount < paid) {
        sendError(res, 409,
                  "Fee amount cannot be less than " + moneyText(paid) +
                      " already paid.");
        return;
    }
    long long affected = 0;
    if (!executeAffected(
            db, res, "Admin fee update",
            "UPDATE dbo.Fees SET Amount = CAST(? AS DECIMAL(12,2)), "
            "DueDate = CAST(? AS DATE) "
            "WHERE Id = CAST(? AS INT) "
            "AND CAST(? AS DECIMAL(12,2)) >= COALESCE("
            "(SELECT SUM(p.AmountPaid) FROM dbo.Payments p "
            " WHERE p.FeeId = dbo.Fees.Id), 0)",
            {decimalText(amount), dueDate, std::to_string(feeId),
             decimalText(amount)},
            affected)) {
        return;
    }
    if (affected == 0) {
        // Deleted, or a payment landed first and now exceeds the
        // new amount.
        json now;
        bool stillThere = false;
        if (!fetchFee(db, res, feeId, now, stillThere)) return;
        if (!stillThere) {
            sendError(res, 404, "Fee not found.");
        } else {
            sendError(res, 409,
                      "Fee amount cannot be less than " +
                          moneyText(now["paid"].get<double>()) +
                          " already paid.");
        }
        return;
    }
    writeAudit(db, user.userId, "UpdateFee", "Fee", feeId,
               {{"studentId", before["studentId"]},
                {"studentName", before["studentName"]},
                {"oldAmount", before["amount"]},
                {"newAmount", amount},
                {"oldDueDate", before["dueDate"]},
                {"newDueDate", dueDate}});
    json item;
    if (!fetchFee(db, res, feeId, item, found)) return;
    sendJson(res, 200,
             {{"message", "Fee updated successfully."}, {"fee", item}});
}

// DELETE /api/admin/fees/{id} - only when no payment exists yet.
void deleteFee(const Database& db, const httplib::Request& req,
               httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long feeId = 0;
    if (!parsePathId(req, res, feeId)) return;
    json before;
    bool found = false;
    if (!fetchFee(db, res, feeId, before, found)) return;
    if (!found) {
        sendError(res, 404, "Fee not found.");
        return;
    }
    long long paymentCount = 0;
    if (!runCount(db, res, "Admin fee payment count",
                  "SELECT COUNT(*) AS Total FROM dbo.Payments "
                  "WHERE FeeId = CAST(? AS INT)",
                  {std::to_string(feeId)}, paymentCount)) {
        return;
    }
    if (paymentCount > 0) {
        sendError(res, 409,
                  "This fee has payments recorded, so it cannot be "
                  "deleted.");
        return;
    }
    // The NOT EXISTS guard closes the race with a payment being
    // recorded at the same moment.
    long long affected = 0;
    if (!executeAffected(
            db, res, "Admin fee delete",
            "DELETE FROM dbo.Fees WHERE Id = CAST(? AS INT) "
            "AND NOT EXISTS (SELECT 1 FROM dbo.Payments p "
            "WHERE p.FeeId = dbo.Fees.Id)",
            {std::to_string(feeId)}, affected)) {
        return;
    }
    if (affected == 0) {
        json now;
        bool stillThere = false;
        if (!fetchFee(db, res, feeId, now, stillThere)) return;
        if (!stillThere) {
            sendError(res, 404, "Fee not found.");
        } else {
            sendError(res, 409,
                      "This fee has payments recorded, so it cannot be "
                      "deleted.");
        }
        return;
    }
    writeAudit(db, user.userId, "DeleteFee", "Fee", feeId,
               {{"studentId", before["studentId"]},
                {"studentName", before["studentName"]},
                {"feeMonth", before["feeMonth"]},
                {"feeYear", before["feeYear"]},
                {"amount", before["amount"]},
                {"dueDate", before["dueDate"]}});
    sendJson(res, 200, {{"message", "Fee deleted successfully."}});
}

// POST /api/admin/fees/{id}/payments {amountPaid, paidOn?, method, note?}
// Overpayment is rejected (409 with the remaining amount). The
// INSERT ... SELECT carries the remaining-amount condition so two
// admins recording payments at once cannot overpay either.
void createPayment(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long feeId = 0;
    if (!parsePathId(req, res, feeId)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    std::string error;
    bool amountPresent = false;
    double amountPaid = 0;
    if (!moneyValue(body, "amountPaid", "Amount paid", true, amountPresent,
                    amountPaid, error)) {
        sendError(res, 400, error);
        return;
    }
    if (amountPaid <= 0 || amountPaid > kMaxMoney) {
        sendError(res, 400, "Amount paid must be more than 0.");
        return;
    }
    std::string paidOn;
    if (!optionalDate(body, "paidOn", "Paid on", paidOn, error)) {
        sendError(res, 400, error);
        return;
    }
    if (paidOn.empty()) paidOn = todayPkt();
    std::string method;
    std::string note;
    if (!requiredText(body, "method", "Payment method", 50, method,
                      error) ||
        !optionalText(body, "note", "Note", 300, note, error)) {
        sendError(res, 400, error);
        return;
    }
    // Admin only updates the fee status: how was it paid, and when.
    if (method != "Cash" && method != "Online") {
        sendError(res, 400, "Payment method must be Cash or Online.");
        return;
    }

    json before;
    bool found = false;
    if (!fetchFee(db, res, feeId, before, found)) return;
    if (!found) {
        sendError(res, 404, "Fee not found.");
        return;
    }
    const double remaining = before["remaining"].get<double>();
    if (amountPaid > remaining) {
        sendError(res, 409,
                  "Payment of " + moneyText(amountPaid) +
                      " is more than the remaining amount. Remaining "
                      "amount is " +
                      moneyText(remaining) + ".");
        return;
    }

    std::vector<DbRow> rows;
    if (!runQuery(
            db, res, "Admin payment create",
            "SET XACT_ABORT ON; BEGIN TRANSACTION; "
            "DECLARE @lockedFee INT = (SELECT Id FROM dbo.Fees "
            "WITH (UPDLOCK, HOLDLOCK) WHERE Id = CAST(? AS INT)); "
            "INSERT INTO dbo.Payments (FeeId, AmountPaid, PaidOn, "
            "Method, ReceivedByUserId, Note) "
            "OUTPUT INSERTED.Id AS Id "
            "SELECT CAST(? AS INT), CAST(? AS DECIMAL(12,2)), "
            "CAST(? AS DATE), ?, CAST(? AS INT), NULLIF(?, '') "
            "WHERE COALESCE((SELECT SUM(p.AmountPaid) "
            "  FROM dbo.Payments p WHERE p.FeeId = CAST(? AS INT)), 0) "
            "  + CAST(? AS DECIMAL(12,2)) "
            "<= (SELECT f.Amount FROM dbo.Fees f "
            "    WHERE f.Id = CAST(? AS INT)); "
            "COMMIT TRANSACTION;",
            {std::to_string(feeId), std::to_string(feeId),
             decimalText(amountPaid), paidOn, method,
             std::to_string(user.userId), note, std::to_string(feeId),
             decimalText(amountPaid), std::to_string(feeId)},
            rows)) {
        return;
    }
    if (rows.empty()) {
        // A payment landed first (or the fee was deleted).
        json now;
        bool stillThere = false;
        if (!fetchFee(db, res, feeId, now, stillThere)) return;
        if (!stillThere) {
            sendError(res, 404, "Fee not found.");
        } else {
            sendError(res, 409,
                      "Payment of " + moneyText(amountPaid) +
                          " is more than the remaining amount. "
                          "Remaining amount is " +
                          moneyText(now["remaining"].get<double>()) + ".");
        }
        return;
    }
    const long long paymentId = rows[0].at("Id").asInt();
    writeAudit(db, user.userId, "CreatePayment", "Payment", paymentId,
               {{"feeId", feeId},
                {"studentId", before["studentId"]},
                {"studentName", before["studentName"]},
                {"amountPaid", amountPaid},
                {"paidOn", paidOn},
                {"method", method}});
    json item;
    if (!fetchFee(db, res, feeId, item, found)) return;
    sendJson(res, 201,
             {{"message", "Fee status updated successfully."},
              {"fee", item},
              {"payment",
               {{"id", paymentId},
                {"amountPaid", amountPaid},
                {"paidOn", paidOn},
                {"method", method},
                {"note", note.empty() ? json(nullptr) : json(note)}}}});
}

// ==================================================================
// Admin timetable (entries + official PDF)
// The entry validation / clash logic intentionally mirrors
// TeacherExtraRoutes.cpp exactly (draft saves with warnings,
// publish with clashes is 409 and saves nothing, clashes include
// other classes' Published timetables). It is duplicated rather
// than extracted because the teacher helpers live in that file's
// anonymous namespace and behaviour must not change; the
// only difference here is the guard (Admin, any active class).
// ==================================================================

std::string dayName(int dayOfWeek) {
    static const char* kDays[] = {"",       "Monday", "Tuesday",
                                  "Wednesday", "Thursday", "Friday"};
    if (dayOfWeek < 1 || dayOfWeek > 5)
        return "Day " + std::to_string(dayOfWeek);
    return kDays[dayOfWeek];
}

// Strict "HH:MM" (a trailing ":00" seconds part is also accepted).
// Returns minutes since midnight, or -1 when invalid.
int parseTimeMinutes(const std::string& text, std::string& normalized) {
    std::string value = trim(text);
    if (value.size() == 8 && value[5] == ':' && value.substr(6) == "00") {
        value = value.substr(0, 5);
    }
    if (value.size() != 5 || value[2] != ':') return -1;
    for (size_t i = 0; i < value.size(); ++i) {
        if (i == 2) continue;
        if (!std::isdigit(static_cast<unsigned char>(value[i]))) return -1;
    }
    const int hour = std::stoi(value.substr(0, 2));
    const int minute = std::stoi(value.substr(3, 2));
    if (hour > 23 || minute > 59) return -1;
    normalized = value;
    return hour * 60 + minute;
}

struct OfficialFile {
    bool found = false;
    long long id = 0;
    std::string originalFileName;
    std::string storedFileName;
    long long fileSizeBytes = 0;
    std::string uploadedAtUtc;
};

bool loadOfficialFile(const Database& db, httplib::Response& res,
                      long long classId, OfficialFile& file) {
    file = OfficialFile{};
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin timetable file row",
                  "SELECT Id AS Id, "
                  "OriginalFileName AS OriginalFileName, "
                  "StoredFileName AS StoredFileName, "
                  "FileSizeBytes AS FileSizeBytes, "
                  "CONVERT(VARCHAR(19), UploadedAtUtc, 126) + 'Z' "
                  "AS UploadedAtUtc "
                  "FROM dbo.TimetableFiles "
                  "WHERE ClassId = CAST(? AS INT) AND IsActive = 1",
                  {std::to_string(classId)}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        file.found = true;
        file.id = rows[0].at("Id").asInt();
        file.originalFileName = rows[0].at("OriginalFileName").value;
        file.storedFileName = rows[0].at("StoredFileName").value;
        file.fileSizeBytes = rows[0].at("FileSizeBytes").asInt();
        file.uploadedAtUtc = rows[0].at("UploadedAtUtc").value;
    }
    return true;
}

json officialFileJson(const OfficialFile& file, long long classId) {
    if (!file.found) return json(nullptr);
    return {{"originalFileName", file.originalFileName},
            {"fileSizeBytes", file.fileSizeBytes},
            {"uploadedAtUtc", file.uploadedAtUtc},
            {"downloadUrl", "/api/admin/timetable/" +
                                std::to_string(classId) + "/file"}};
}

// The stored name comes from the database, but it is still checked
// before it touches the filesystem: one plain file name, never a
// path (same check as the student download).
bool isPlainFileName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    if (name.find("..") != std::string::npos) return false;
    for (unsigned char c : name) {
        if (c == '/' || c == '\\' || c == ':' || c < 32 || c == 127) {
            return false;
        }
    }
    return true;
}

std::string sanitizedDownloadName(const std::string& original) {
    std::string name;
    for (unsigned char c : original) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                        c == '-';
        name += ok ? static_cast<char>(c) : '_';
    }
    while (!name.empty() && name.front() == '.') name.erase(name.begin());
    if (name.empty() || name == "pdf") return "timetable.pdf";
    const std::string lower = toLower(name);
    if (lower.size() < 4 || lower.substr(lower.size() - 4) != ".pdf") {
        name += ".pdf";
    }
    if (name == ".pdf") return "timetable.pdf";
    return name;
}

std::string uploadsFolder(const std::string& uploadsPath) {
    std::string folder = uploadsPath.empty() ? "uploads" : uploadsPath;
    const char last = folder.back();
    if (last != '/' && last != '\\') folder += '/';
    return folder;
}

// Best-effort removal of a stored file (plain names only). Failure
// is logged, never fatal: the database row is the source of truth.
void removeStoredFile(const std::string& uploadsPath,
                      const std::string& storedFileName) {
    if (!isPlainFileName(storedFileName)) return;
    std::error_code ec;
    std::filesystem::remove(
        std::filesystem::path(uploadsFolder(uploadsPath) + storedFileName),
        ec);
    if (ec) {
        std::cerr << "Could not remove timetable file " << storedFileName
                  << ": " << ec.message() << "\n";
    }
}

// GET /api/admin/timetable/{classId}
// Same shape as the teacher GET (Draft wins over Published), plus
// academicYear/isActive and officialFile. Any existing class may be
// viewed (even inactive, for history); writes need an active class.
void getAdminTimetable(const Database& db, const httplib::Request& req,
                       httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;
    long long classId = 0;
    if (!parsePathId(req, res, classId)) return;
    bool found = false;
    bool isActive = false;
    std::string classLabel;
    std::string academicYear;
    if (!lookupClass(db, res, classId, found, isActive, classLabel,
                     academicYear)) {
        return;
    }
    if (!found) {
        sendError(res, 404, "Class not found.");
        return;
    }

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin timetable entries",
                  "SELECT te.DayOfWeek AS DayOfWeek, "
                  "te.PeriodNumber AS PeriodNumber, "
                  "te.EntryType AS EntryType, "
                  "te.SubjectId AS SubjectId, sub.Name AS SubjectName, "
                  "te.TeacherId AS TeacherId, t.FullName AS TeacherName, "
                  "CONVERT(VARCHAR(5), te.StartTime, 108) AS StartTime, "
                  "CONVERT(VARCHAR(5), te.EndTime, 108) AS EndTime, "
                  "te.Room AS Room, te.Status AS Status "
                  "FROM dbo.TimetableEntries te "
                  "LEFT JOIN dbo.Subjects sub ON sub.Id = te.SubjectId "
                  "LEFT JOIN dbo.Teachers t ON t.Id = te.TeacherId "
                  "WHERE te.ClassId = CAST(? AS INT) "
                  "ORDER BY te.DayOfWeek, te.PeriodNumber",
                  {std::to_string(classId)}, rows)) {
        return;
    }
    bool hasDraft = false;
    bool hasPublished = false;
    for (const DbRow& row : rows) {
        if (row.at("Status").value == "Draft") hasDraft = true;
        if (row.at("Status").value == "Published") hasPublished = true;
    }
    const std::string status =
        hasDraft ? "Draft" : (hasPublished ? "Published" : "None");
    json entries = json::array();
    for (const DbRow& row : rows) {
        if (row.at("Status").value != status) continue;
        entries.push_back(
            {{"dayOfWeek", row.at("DayOfWeek").asInt()},
             {"periodNumber", row.at("PeriodNumber").asInt()},
             {"entryType", row.at("EntryType").value},
             {"subjectId", intOrNull(row.at("SubjectId"))},
             {"subjectName", textOrNull(row.at("SubjectName"))},
             {"teacherId", intOrNull(row.at("TeacherId"))},
             {"teacherName", textOrNull(row.at("TeacherName"))},
             {"startTime", row.at("StartTime").value},
             {"endTime", row.at("EndTime").value},
             {"room", textOrNull(row.at("Room"))}});
    }

    if (!runQuery(db, res, "Admin timetable subjects",
                  "SELECT s.Id AS Id, s.Name AS Name "
                  "FROM dbo.ClassSubjects cs "
                  "JOIN dbo.Subjects s ON s.Id = cs.SubjectId "
                  "  AND s.IsActive = 1 "
                  "WHERE cs.ClassId = CAST(? AS INT) ORDER BY s.Name",
                  {std::to_string(classId)}, rows)) {
        return;
    }
    json subjects = json::array();
    for (const DbRow& row : rows) {
        subjects.push_back({{"id", row.at("Id").asInt()},
                            {"name", row.at("Name").value},
});
    }

    if (!runQuery(db, res, "Admin timetable teachers",
                  "SELECT Id AS Id, FullName AS FullName "
                  "FROM dbo.Teachers WHERE IsActive = 1 "
                  "ORDER BY FullName",
                  {}, rows)) {
        return;
    }
    json teachers = json::array();
    for (const DbRow& row : rows) {
        teachers.push_back({{"id", row.at("Id").asInt()},
                            {"fullName", row.at("FullName").value}});
    }

    long long activeClassCount = 0;
    if (!runCount(db, res, "Admin timetable class count",
                  "SELECT COUNT(*) AS Total FROM dbo.Classes "
                  "WHERE IsActive = 1",
                  {}, activeClassCount)) {
        return;
    }

    OfficialFile file;
    if (!loadOfficialFile(db, res, classId, file)) return;

    sendJson(res, 200,
             {{"assignedClassCount", activeClassCount},
              {"classId", classId},
              {"classLabel", classLabel},
              {"academicYear", academicYear},
              {"isActive", isActive},
              {"status", status},
              {"entries", entries},
              {"subjects", subjects},
              {"teachers", teachers},
              {"officialFile", officialFileJson(file, classId)}});
}

struct TimetableEntry {
    int dayOfWeek = 0;
    int periodNumber = 0;
    std::string entryType;    // Lesson / Break
    long long subjectId = 0;  // 0 = none (Break)
    long long teacherId = 0;  // 0 = none (Break)
    std::string startTime;    // HH:MM
    std::string endTime;      // HH:MM
    int startMinutes = 0;
    int endMinutes = 0;
    std::string room;  // empty = NULL
};

std::string describeEntry(
    const TimetableEntry& entry,
    const std::map<long long, std::string>& subjectNames,
    const std::map<long long, std::string>& teacherNames) {
    std::string text = "Period " + std::to_string(entry.periodNumber) + " (";
    if (entry.entryType == "Break") {
        text += "Break";
    } else {
        const auto subject = subjectNames.find(entry.subjectId);
        const auto teacher = teacherNames.find(entry.teacherId);
        text += (subject == subjectNames.end() ? "Lesson" : subject->second);
        if (teacher != teacherNames.end()) text += ", " + teacher->second;
    }
    text += ", " + entry.startTime + "-" + entry.endTime + ")";
    return text;
}

// PUT /api/admin/timetable/{classId} {status, entries:[...]}
// Identical semantics to the teacher save (see the section comment
// above); the admin may edit any active class.
void saveAdminTimetable(const Database& db, const httplib::Request& req,
                        httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long classId = 0;
    if (!parsePathId(req, res, classId)) return;
    bool found = false;
    bool isActive = false;
    std::string classLabel;
    std::string academicYear;
    if (!lookupClass(db, res, classId, found, isActive, classLabel,
                     academicYear)) {
        return;
    }
    if (!found) {
        sendError(res, 404, "Class not found.");
        return;
    }
    if (!isActive) {
        sendError(res, 409,
                  "Class " + classLabel +
                      " is inactive, so its timetable cannot be changed.");
        return;
    }

    json body;
    if (!parseBody(req, res, body)) return;
    std::string statusText;
    std::string error;
    if (!requiredText(body, "status", "Status", 20, statusText, error)) {
        sendError(res, 400, error);
        return;
    }
    std::string status;
    if (toLower(statusText) == "draft") {
        status = "Draft";
    } else if (toLower(statusText) == "published") {
        status = "Published";
    } else {
        sendError(res, 400, "Status must be Draft or Published.");
        return;
    }
    if (!body.contains("entries") || !body["entries"].is_array()) {
        sendError(res, 400, "Entries are required (a list, possibly empty).");
        return;
    }
    if (body["entries"].size() > 200) {
        sendError(res, 400, "Too many timetable entries (maximum 200).");
        return;
    }

    std::map<long long, std::string> subjectNames;
    std::map<long long, std::string> teacherNames;
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin timetable save subjects",
                  "SELECT s.Id AS Id, s.Name AS Name "
                  "FROM dbo.ClassSubjects cs "
                  "JOIN dbo.Subjects s ON s.Id = cs.SubjectId "
                  "  AND s.IsActive = 1 "
                  "WHERE cs.ClassId = CAST(? AS INT)",
                  {std::to_string(classId)}, rows)) {
        return;
    }
    for (const DbRow& row : rows) {
        subjectNames[row.at("Id").asInt()] = row.at("Name").value;
    }
    if (!runQuery(db, res, "Admin timetable save teachers",
                  "SELECT Id AS Id, FullName AS FullName "
                  "FROM dbo.Teachers WHERE IsActive = 1",
                  {}, rows)) {
        return;
    }
    for (const DbRow& row : rows) {
        teacherNames[row.at("Id").asInt()] = row.at("FullName").value;
    }

    std::vector<TimetableEntry> entries;
    std::set<std::pair<int, int>> seenDayPeriod;
    for (const json& item : body["entries"]) {
        if (!item.is_object()) {
            sendError(res, 400, "Every timetable entry must be an object.");
            return;
        }
        TimetableEntry entry;
        long long dayOfWeek = 0;
        long long periodNumber = 0;
        if (!jsonInt(item, "dayOfWeek", dayOfWeek) || dayOfWeek < 1 ||
            dayOfWeek > 5) {
            sendError(res, 400,
                      "Every entry needs a dayOfWeek from 1 (Monday) "
                      "to 5 (Friday).");
            return;
        }
        if (!jsonInt(item, "periodNumber", periodNumber) ||
            periodNumber < 1 || periodNumber > 50) {
            sendError(res, 400,
                      "Every entry needs a periodNumber of 1 or more.");
            return;
        }
        entry.dayOfWeek = static_cast<int>(dayOfWeek);
        entry.periodNumber = static_cast<int>(periodNumber);
        if (!seenDayPeriod.emplace(entry.dayOfWeek, entry.periodNumber)
                 .second) {
            sendError(res, 400,
                      "Duplicate entry for " + dayName(entry.dayOfWeek) +
                          " period " + std::to_string(entry.periodNumber) +
                          ".");
            return;
        }

        std::string entryType;
        if (!requiredText(item, "entryType", "Entry type", 20, entryType,
                          error)) {
            sendError(res, 400, error);
            return;
        }
        if (toLower(entryType) == "lesson") {
            entry.entryType = "Lesson";
        } else if (toLower(entryType) == "break") {
            entry.entryType = "Break";
        } else {
            sendError(res, 400, "Entry type must be Lesson or Break.");
            return;
        }

        std::string startText;
        std::string endText;
        if (!requiredText(item, "startTime", "Start time", 8, startText,
                          error) ||
            !requiredText(item, "endTime", "End time", 8, endText, error)) {
            sendError(res, 400, error);
            return;
        }
        entry.startMinutes = parseTimeMinutes(startText, entry.startTime);
        entry.endMinutes = parseTimeMinutes(endText, entry.endTime);
        if (entry.startMinutes < 0 || entry.endMinutes < 0) {
            sendError(res, 400,
                      "Times must be in HH:MM format (for example 08:00).");
            return;
        }
        if (entry.startMinutes >= entry.endMinutes) {
            sendError(res, 400,
                      dayName(entry.dayOfWeek) + " period " +
                          std::to_string(entry.periodNumber) +
                          ": start time must be before end time.");
            return;
        }
        if (!optionalText(item, "room", "Room", 50, entry.room, error)) {
            sendError(res, 400, error);
            return;
        }

        if (entry.entryType == "Lesson") {
            if (!requiredId(item, "subjectId", "Subject", entry.subjectId,
                            error) ||
                !requiredId(item, "teacherId", "Teacher", entry.teacherId,
                            error)) {
                sendError(res, 400,
                          dayName(entry.dayOfWeek) + " period " +
                              std::to_string(entry.periodNumber) + ": " +
                              error);
                return;
            }
            if (subjectNames.count(entry.subjectId) == 0) {
                sendError(res, 400,
                          dayName(entry.dayOfWeek) + " period " +
                              std::to_string(entry.periodNumber) +
                              ": that subject is not linked to class " +
                              classLabel + ".");
                return;
            }
            if (teacherNames.count(entry.teacherId) == 0) {
                sendError(res, 400,
                          dayName(entry.dayOfWeek) + " period " +
                              std::to_string(entry.periodNumber) +
                              ": that teacher was not found or is not "
                              "active.");
                return;
            }
        }
        entries.push_back(entry);
    }

    // ---- Clash detection (identical to the teacher save) ----------
    json clashes = json::array();
    for (size_t i = 0; i < entries.size(); ++i) {
        for (size_t j = i + 1; j < entries.size(); ++j) {
            const TimetableEntry& a = entries[i];
            const TimetableEntry& b = entries[j];
            if (a.dayOfWeek != b.dayOfWeek) continue;
            if (a.startMinutes < b.endMinutes &&
                b.startMinutes < a.endMinutes) {
                clashes.push_back(
                    {{"dayOfWeek", a.dayOfWeek},
                     {"message",
                      dayName(a.dayOfWeek) + ": " +
                          describeEntry(a, subjectNames, teacherNames) +
                          " overlaps " +
                          describeEntry(b, subjectNames, teacherNames) +
                          " in class " + classLabel + "."}});
            }
        }
    }
    std::set<long long> lessonTeacherIds;
    for (const TimetableEntry& entry : entries) {
        if (entry.entryType == "Lesson") {
            lessonTeacherIds.insert(entry.teacherId);
        }
    }
    if (!lessonTeacherIds.empty()) {
        if (!runQuery(db, res, "Admin timetable clash check",
                      "SELECT te.ClassId AS ClassId, "
                      "c.Name + '-' + sec.Name AS ClassLabel, "
                      "te.DayOfWeek AS DayOfWeek, "
                      "te.PeriodNumber AS PeriodNumber, "
                      "sub.Name AS SubjectName, "
                      "te.TeacherId AS TeacherId, "
                      "CONVERT(VARCHAR(5), te.StartTime, 108) AS StartTime, "
                      "CONVERT(VARCHAR(5), te.EndTime, 108) AS EndTime "
                      "FROM dbo.TimetableEntries te "
                      "JOIN dbo.Classes c ON c.Id = te.ClassId "
                      "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                      "LEFT JOIN dbo.Subjects sub ON sub.Id = te.SubjectId "
                      "WHERE te.Status = 'Published' "
                      "AND te.ClassId <> CAST(? AS INT) "
                      "AND te.TeacherId IS NOT NULL",
                      {std::to_string(classId)}, rows)) {
            return;
        }
        for (const DbRow& row : rows) {
            const long long otherTeacherId = row.at("TeacherId").asInt();
            if (lessonTeacherIds.count(otherTeacherId) == 0) continue;
            const int otherDay =
                static_cast<int>(row.at("DayOfWeek").asInt());
            std::string normalized;
            const int otherStart =
                parseTimeMinutes(row.at("StartTime").value, normalized);
            const int otherEnd =
                parseTimeMinutes(row.at("EndTime").value, normalized);
            for (const TimetableEntry& entry : entries) {
                if (entry.entryType != "Lesson" ||
                    entry.teacherId != otherTeacherId ||
                    entry.dayOfWeek != otherDay) {
                    continue;
                }
                if (entry.startMinutes < otherEnd &&
                    otherStart < entry.endMinutes) {
                    const std::string teacherName =
                        teacherNames.count(otherTeacherId)
                            ? teacherNames[otherTeacherId]
                            : "That teacher";
                    clashes.push_back(
                        {{"dayOfWeek", entry.dayOfWeek},
                         {"message",
                          dayName(entry.dayOfWeek) + ": " + teacherName +
                              " is already teaching " +
                              (row.at("SubjectName").isNull
                                   ? std::string("a lesson")
                                   : row.at("SubjectName").value) +
                              " in class " + row.at("ClassLabel").value +
                              " at " + row.at("StartTime").value + "-" +
                              row.at("EndTime").value +
                              " (Published), which overlaps " +
                              describeEntry(entry, subjectNames,
                                            teacherNames) +
                              " in class " + classLabel + "."}});
                }
            }
        }
    }

    if (status == "Published" && clashes.size() > 0) {
        sendJson(res, 409,
                 {{"error",
                   "The timetable cannot be published because of "
                   "clashes. Fix them, or save as Draft first."},
                  {"clashes", clashes}});
        return;
    }

    std::string sql =
        "SET NOCOUNT ON; SET XACT_ABORT ON; BEGIN TRANSACTION; "
        "DELETE FROM dbo.TimetableEntries "
        "WHERE ClassId = CAST(? AS INT) AND Status = ?; ";
    std::vector<std::string> parameters{std::to_string(classId), status};
    if (status == "Published") {
        // Publishing replaces the published set and clears the
        // draft, so the editor never reloads a stale draft.
        sql += "DELETE FROM dbo.TimetableEntries "
               "WHERE ClassId = CAST(? AS INT) AND Status = 'Draft'; ";
        parameters.push_back(std::to_string(classId));
    }
    for (const TimetableEntry& entry : entries) {
        sql +=
            "INSERT INTO dbo.TimetableEntries (ClassId, DayOfWeek, "
            "PeriodNumber, EntryType, SubjectId, TeacherId, StartTime, "
            "EndTime, Room, Status) VALUES (CAST(? AS INT), "
            "CAST(? AS INT), CAST(? AS INT), ?, "
            "CAST(NULLIF(?, '') AS INT), CAST(NULLIF(?, '') AS INT), "
            "CAST(? AS TIME), CAST(? AS TIME), NULLIF(?, ''), ?); ";
        parameters.push_back(std::to_string(classId));
        parameters.push_back(std::to_string(entry.dayOfWeek));
        parameters.push_back(std::to_string(entry.periodNumber));
        parameters.push_back(entry.entryType);
        parameters.push_back(
            entry.subjectId > 0 ? std::to_string(entry.subjectId) : "");
        parameters.push_back(
            entry.teacherId > 0 ? std::to_string(entry.teacherId) : "");
        parameters.push_back(entry.startTime);
        parameters.push_back(entry.endTime);
        parameters.push_back(entry.room);
        parameters.push_back(status);
    }
    sql += "COMMIT TRANSACTION;";
    if (!runExecute(db, res, "Admin timetable save", sql, parameters,
                    "The timetable was just saved by someone else. "
                    "Please refresh and try again.")) {
        return;
    }

    writeAudit(db, user.userId, "SaveTimetable", "Timetable", classId,
               {{"classId", classId},
                {"classLabel", classLabel},
                {"status", status},
                {"entryCount", static_cast<long long>(entries.size())},
                {"clashCount", static_cast<long long>(clashes.size())},
                {"byAdmin", true}});

    sendJson(res, 200,
             {{"message", status == "Published"
                              ? "Timetable published successfully."
                              : "Timetable draft saved successfully."},
              {"saved", true},
              {"status", status},
              {"classId", classId},
              {"classLabel", classLabel},
              {"entryCount", static_cast<long long>(entries.size())},
              {"warnings", clashes},
              {"clashes", clashes}});
}

constexpr size_t kMaxTimetablePdfBytes = 5 * 1024 * 1024;  // 5 MB

// POST /api/admin/timetable/{classId}/file  (multipart, field "file")
// PDF only: .pdf name (case-insensitive) AND %PDF- magic, max 5 MB
// (413). Stored under a generated name in config.uploadsPath; the
// previous active file is deactivated in the same transaction and
// its physical file removed afterwards, best-effort.
void uploadTimetableFile(const Database& db,
                         const std::string& uploadsPath,
                         const httplib::Request& req,
                         httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long classId = 0;
    if (!parsePathId(req, res, classId)) return;
    bool found = false;
    bool isActive = false;
    std::string classLabel;
    std::string academicYear;
    if (!lookupClass(db, res, classId, found, isActive, classLabel,
                     academicYear)) {
        return;
    }
    if (!found) {
        sendError(res, 404, "Class not found.");
        return;
    }
    if (!isActive) {
        sendError(res, 409,
                  "Class " + classLabel +
                      " is inactive, so its timetable file cannot be "
                      "changed.");
        return;
    }
    if (!req.is_multipart_form_data()) {
        sendError(res, 400,
                  "Please choose a PDF file to upload.");
        return;
    }
    // cpp-httplib 0.72+: uploaded files live in req.form and are
    // read with get_file(), returning FormData (filename/content).
    const httplib::FormData file = req.form.get_file("file");
    if (file.filename.empty() || file.content.empty()) {
        sendError(res, 400, "Please choose a PDF file to upload.");
        return;
    }
    if (file.content.size() > kMaxTimetablePdfBytes) {
        sendError(res, 413,
                  "The timetable PDF is too large. Maximum size is "
                  "5 MB.");
        return;
    }
    // Original name: keep only the plain file name (browsers may
    // send a full path), trimmed, at most 255 characters.
    std::string originalName = file.filename;
    const size_t slash = originalName.find_last_of("/\\");
    if (slash != std::string::npos) {
        originalName = originalName.substr(slash + 1);
    }
    originalName = trim(originalName);
    const std::string lowerName = toLower(originalName);
    if (lowerName.size() < 4 ||
        lowerName.substr(lowerName.size() - 4) != ".pdf") {
        sendError(res, 400,
                  "Only PDF files are allowed. Please choose a .pdf "
                  "file.");
        return;
    }
    if (file.content.size() < 5 ||
        file.content.compare(0, 5, "%PDF-") != 0) {
        sendError(res, 400,
                  "That file is not a valid PDF. Please choose a "
                  "real PDF file.");
        return;
    }
    if (textLength(originalName) > 255) {
        // Truncate by bytes but keep the .pdf ending; the stored
        // name is generated anyway, this is only the display name.
        originalName = originalName.substr(0, 251) + ".pdf";
    }

    OfficialFile previous;
    if (!loadOfficialFile(db, res, classId, previous)) return;

    // Write the new file first; if the database change then fails,
    // the new file is removed again so disk and database agree.
    std::error_code ec;
    std::filesystem::create_directories(
        std::filesystem::path(uploadsPath.empty() ? "uploads" : uploadsPath),
        ec);
    const std::string storedName = "timetable-class-" +
                                   std::to_string(classId) + "-" +
                                   randomTokenHex() + ".pdf";
    const std::string path = uploadsFolder(uploadsPath) + storedName;
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output) {
            std::cerr << "Could not write timetable file to " << path
                      << "\n";
            sendError(res, 500,
                      "The file could not be saved on the server. "
                      "Please try again.");
            return;
        }
        output.write(file.content.data(),
                     static_cast<std::streamsize>(file.content.size()));
        output.close();
        if (!output) {
            removeStoredFile(uploadsPath, storedName);
            std::cerr << "Writing timetable file failed: " << path << "\n";
            sendError(res, 500,
                      "The file could not be saved on the server. "
                      "Please try again.");
            return;
        }
    }

    std::vector<DbRow> rows;
    std::string dbError;
    const bool ok = db.query(
        "SET NOCOUNT ON; SET XACT_ABORT ON; BEGIN TRANSACTION; "
        "UPDATE dbo.TimetableFiles SET IsActive = 0 "
        "WHERE ClassId = CAST(? AS INT) AND IsActive = 1; "
        "INSERT INTO dbo.TimetableFiles (ClassId, OriginalFileName, "
        "StoredFileName, FileSizeBytes, UploadedByUserId, IsActive) "
        "VALUES (CAST(? AS INT), ?, ?, CAST(? AS BIGINT), "
        "CAST(? AS INT), 1); "
        "DECLARE @FileId INT = CAST(SCOPE_IDENTITY() AS INT); "
        "COMMIT TRANSACTION; "
        "SELECT @FileId AS Id;",
        {std::to_string(classId), std::to_string(classId), originalName,
         storedName, std::to_string(file.content.size()),
         std::to_string(user.userId)},
        rows, dbError);
    if (!ok) {
        removeStoredFile(uploadsPath, storedName);
        dbFailure(res, "Admin timetable file upload", dbError,
                  "The timetable file was just changed by someone "
                  "else. Please refresh and try again.");
        return;
    }
    const long long fileId = rows.empty() ? 0 : rows[0].at("Id").asInt();

    // The replaced file is no longer reachable; remove it from disk.
    if (previous.found && previous.storedFileName != storedName) {
        removeStoredFile(uploadsPath, previous.storedFileName);
    }

    writeAudit(db, user.userId, "UploadTimetableFile", "TimetableFile",
               fileId,
               {{"classId", classId},
                {"classLabel", classLabel},
                {"originalFileName", originalName},
                {"fileSizeBytes",
                 static_cast<long long>(file.content.size())},
                {"replacedFileId",
                 previous.found ? json(previous.id) : json(nullptr)}});

    OfficialFile saved;
    if (!loadOfficialFile(db, res, classId, saved)) return;
    sendJson(res, 201,
             {{"message", "Official timetable PDF uploaded successfully."},
              {"officialFile", officialFileJson(saved, classId)}});
}

// GET /api/admin/timetable/{classId}/file
// Serves the active official PDF as an attachment, with the same
// plain-name + %PDF- checks as the student download.
void downloadTimetableFile(const Database& db,
                           const std::string& uploadsPath,
                           const httplib::Request& req,
                           httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;
    long long classId = 0;
    if (!parsePathId(req, res, classId)) return;
    bool found = false;
    bool isActive = false;
    std::string classLabel;
    std::string academicYear;
    if (!lookupClass(db, res, classId, found, isActive, classLabel,
                     academicYear)) {
        return;
    }
    if (!found) {
        sendError(res, 404, "Class not found.");
        return;
    }
    OfficialFile file;
    if (!loadOfficialFile(db, res, classId, file)) return;
    if (!file.found) {
        sendError(res, 404,
                  "No official timetable file is available for class " +
                      classLabel + ".");
        return;
    }
    if (!isPlainFileName(file.storedFileName)) {
        std::cerr << "Timetable file row has an unsafe stored name for "
                     "class "
                  << classId << "\n";
        sendError(res, 500, "Server error. Please try again.");
        return;
    }
    const std::string path =
        uploadsFolder(uploadsPath) + file.storedFileName;
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        sendError(res, 404,
                  "No official timetable file is available for class " +
                      classLabel + ".");
        return;
    }
    const std::string content{std::istreambuf_iterator<char>(input),
                              std::istreambuf_iterator<char>()};
    if (content.size() < 5 || content.compare(0, 5, "%PDF-") != 0) {
        std::cerr << "Stored timetable file is not a PDF for class "
                  << classId << "\n";
        sendError(res, 500, "Server error. Please try again.");
        return;
    }
    res.set_header("Content-Disposition",
                   "attachment; filename=\"" +
                       sanitizedDownloadName(file.originalFileName) + "\"");
    res.set_header("X-Content-Type-Options", "nosniff");
    res.status = 200;
    res.set_content(content, "application/pdf");
}

// DELETE /api/admin/timetable/{classId}/file
// Deactivates the row and removes the physical file if present.
void deleteTimetableFile(const Database& db,
                         const std::string& uploadsPath,
                         const httplib::Request& req,
                         httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long classId = 0;
    if (!parsePathId(req, res, classId)) return;
    bool found = false;
    bool isActive = false;
    std::string classLabel;
    std::string academicYear;
    if (!lookupClass(db, res, classId, found, isActive, classLabel,
                     academicYear)) {
        return;
    }
    if (!found) {
        sendError(res, 404, "Class not found.");
        return;
    }
    OfficialFile file;
    if (!loadOfficialFile(db, res, classId, file)) return;
    if (!file.found) {
        sendError(res, 404,
                  "No official timetable file is available for class " +
                      classLabel + ".");
        return;
    }
    if (!runExecute(db, res, "Admin timetable file delete",
                    "UPDATE dbo.TimetableFiles SET IsActive = 0 "
                    "WHERE Id = CAST(? AS INT) AND IsActive = 1",
                    {std::to_string(file.id)})) {
        return;
    }
    removeStoredFile(uploadsPath, file.storedFileName);
    writeAudit(db, user.userId, "DeleteTimetableFile", "TimetableFile",
               file.id,
               {{"classId", classId},
                {"classLabel", classLabel},
                {"originalFileName", file.originalFileName}});
    sendJson(res, 200,
             {{"message", "Official timetable PDF deleted successfully."}});
}

// ==================================================================
// Holidays (admin: school-wide create, delete any)
// ==================================================================

json holidayJson(const DbRow& row) {
    const bool isSchoolWide = row.at("ClassId").isNull;
    return {{"id", row.at("Id").asInt()},
            {"date", row.at("HolidayDate").value},
            {"title", row.at("Title").value},
            {"classId", intOrNull(row.at("ClassId"))},
            {"classLabel", textOrNull(row.at("ClassLabel"))},
            {"scope", isSchoolWide ? "School-wide" : "Class"},
            {"isSchoolWide", isSchoolWide},
            {"canDelete", true}};
}

const char* kHolidaySelect =
    "SELECT h.Id AS Id, "
    "CONVERT(VARCHAR(10), h.HolidayDate, 23) AS HolidayDate, "
    "h.Title AS Title, h.ClassId AS ClassId, "
    "CASE WHEN h.ClassId IS NULL THEN NULL "
    "ELSE c.Name + '-' + sec.Name END AS ClassLabel "
    "FROM dbo.Holidays h "
    "LEFT JOIN dbo.Classes c ON c.Id = h.ClassId "
    "LEFT JOIN dbo.Sections sec ON sec.Id = c.SectionId ";

// GET /api/admin/holidays?search= - all holidays, upcoming first
// (soonest first), then past holidays newest first. Optional
// search matches title or class label.
void listAdminHolidays(const Database& db, const httplib::Request& req,
                       httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;
    const std::string today = todayPkt();
    const std::string search = trim(req.get_param_value("search"));
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin holidays list",
                  std::string(kHolidaySelect) +
                      "WHERE (? = '' OR h.Title LIKE ? ESCAPE '\\' "
                      "OR (c.Name + '-' + sec.Name) LIKE ? ESCAPE '\\') "
                      "ORDER BY "
                      "CASE WHEN h.HolidayDate >= CAST(? AS DATE) "
                      "THEN 0 ELSE 1 END, "
                      "CASE WHEN h.HolidayDate >= CAST(? AS DATE) "
                      "THEN h.HolidayDate END ASC, "
                      "CASE WHEN h.HolidayDate < CAST(? AS DATE) "
                      "THEN h.HolidayDate END DESC, "
                      "h.Id",
                  {search, likePattern(search), likePattern(search), today, today,
                   today},
                  rows)) {
        return;
    }
    json items = json::array();
    for (const DbRow& row : rows) items.push_back(holidayJson(row));
    sendJson(res, 200, {{"items", items}});
}

// POST /api/admin/holidays {date, title} - school-wide only.
// Weekend dates are refused (same rule as teachers), as is a date
// where attendance is already marked for any class. Class holidays
// on the same date may already exist; the school-wide holiday then
// covers them too.
void createAdminHoliday(const Database& db, const httplib::Request& req,
                        httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    json body;
    if (!parseBody(req, res, body)) return;
    if (body.contains("classId") && !body["classId"].is_null()) {
        sendError(res, 400,
                  "Admin holidays here are school-wide. Class "
                  "holidays are added by teachers for their classes.");
        return;
    }
    std::string date;
    std::string title;
    std::string error;
    if (!requiredText(body, "date", "Date", 10, date, error) ||
        !requiredText(body, "title", "Title", 150, title, error)) {
        sendError(res, 400, error);
        return;
    }
    if (!isValidDate(date)) {
        sendError(res, 400, "Date must be a valid date (YYYY-MM-DD).");
        return;
    }
    if (isWeekendDate(date)) {
        sendError(res, 400,
                  "That date is already a weekend "
                  "(Saturday/Sunday), so a holiday is not needed.");
        return;
    }
    long long count = 0;
    if (!runCount(db, res, "Admin holiday duplicate check",
                  "SELECT COUNT(*) AS Total FROM dbo.Holidays "
                  "WHERE HolidayDate = CAST(? AS DATE) "
                  "AND ClassId IS NULL",
                  {date}, count)) {
        return;
    }
    if (count > 0) {
        sendError(res, 409,
                  "A school-wide holiday already exists on this date.");
        return;
    }
    if (!runCount(db, res, "Admin holiday attendance check",
                  "SELECT COUNT(*) AS Total FROM dbo.Attendance "
                  "WHERE AttendanceDate = CAST(? AS DATE)",
                  {date}, count)) {
        return;
    }
    if (count > 0) {
        sendError(res, 409,
                  "Attendance is already marked on this date, so a "
                  "school-wide holiday cannot be added.");
        return;
    }
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin holiday create",
                  "INSERT INTO dbo.Holidays (HolidayDate, Title, "
                  "ClassId, CreatedByUserId) "
                  "OUTPUT INSERTED.Id AS Id VALUES "
                  "(CAST(? AS DATE), ?, NULL, CAST(? AS INT))",
                  {date, title, std::to_string(user.userId)}, rows,
                  "A school-wide holiday already exists on this date. "
                  "Please refresh and try again.")) {
        return;
    }
    const long long holidayId = rows.empty() ? 0 : rows[0].at("Id").asInt();
    writeAudit(db, user.userId, "CreateHoliday", "Holiday", holidayId,
               {{"classId", nullptr},
                {"scope", "School-wide"},
                {"date", date},
                {"title", title}});
    sendJson(res, 201,
             {{"message", "Holiday added successfully."},
              {"holiday",
               {{"id", holidayId},
                {"date", date},
                {"title", title},
                {"classId", nullptr},
                {"classLabel", nullptr},
                {"scope", "School-wide"},
                {"isSchoolWide", true},
                {"canDelete", true}}}});
}

// DELETE /api/admin/holidays/{id} - admin may delete any holiday.
void deleteAdminHoliday(const Database& db, const httplib::Request& req,
                        httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long holidayId = 0;
    if (!parsePathId(req, res, holidayId)) return;
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin holiday lookup",
                  std::string(kHolidaySelect) +
                      "WHERE h.Id = CAST(? AS INT)",
                  {std::to_string(holidayId)}, rows)) {
        return;
    }
    if (rows.empty()) {
        sendError(res, 404, "Holiday not found.");
        return;
    }
    const json before = holidayJson(rows[0]);
    if (!runExecute(db, res, "Admin holiday delete",
                    "DELETE FROM dbo.Holidays WHERE Id = CAST(? AS INT)",
                    {std::to_string(holidayId)})) {
        return;
    }
    writeAudit(db, user.userId, "DeleteHoliday", "Holiday", holidayId,
               {{"classId", before["classId"]},
                {"classLabel", before["classLabel"]},
                {"scope", before["scope"]},
                {"date", before["date"]},
                {"title", before["title"]}});
    sendJson(res, 200, {{"message", "Holiday deleted successfully."}});
}

// ==================================================================
// Announcements (admin: school-wide create, delete any)
// ==================================================================

json announcementJson(const DbRow& row, long long currentUserId) {
    const bool isSchoolWide = row.at("ClassId").isNull;
    return {{"id", row.at("Id").asInt()},
            {"message", row.at("Message").value},
            {"classId", intOrNull(row.at("ClassId"))},
            {"classLabel", textOrNull(row.at("ClassLabel"))},
            {"scope", isSchoolWide ? "School-wide" : "Class"},
            {"isSchoolWide", isSchoolWide},
            {"authorName", row.at("AuthorName").value},
            {"authorUserId", row.at("AuthorUserId").asInt()},
            {"isOwn", row.at("AuthorUserId").asInt() == currentUserId},
            {"createdAtUtc", row.at("CreatedAtUtc").value},
            {"expiresAtUtc", row.at("ExpiresAtUtc").value},
            {"timeLeftMinutes", row.at("TimeLeftMinutes").asInt()},
            {"canDelete", true}};
}

const char* kAnnouncementSelect =
    "SELECT a.Id AS Id, a.ClassId AS ClassId, "
    "CASE WHEN a.ClassId IS NULL THEN NULL "
    "ELSE c.Name + '-' + sec.Name END AS ClassLabel, "
    "a.Message AS Message, a.AuthorUserId AS AuthorUserId, "
    "COALESCE(t.FullName, st.FullName, "
    "CASE WHEN u.Role = 'Admin' THEN 'Administrator' "
    "ELSE u.LoginId END) AS AuthorName, "
    "CONVERT(VARCHAR(19), a.CreatedAtUtc, 126) + 'Z' AS CreatedAtUtc, "
    "CONVERT(VARCHAR(19), a.ExpiresAtUtc, 126) + 'Z' AS ExpiresAtUtc, "
    "(DATEDIFF(SECOND, SYSUTCDATETIME(), a.ExpiresAtUtc) + 59) / 60 "
    "AS TimeLeftMinutes "
    "FROM dbo.Announcements a "
    "JOIN dbo.Users u ON u.Id = a.AuthorUserId "
    "LEFT JOIN dbo.Teachers t ON t.Id = u.TeacherId "
    "LEFT JOIN dbo.Students st ON st.Id = u.StudentId "
    "LEFT JOIN dbo.Classes c ON c.Id = a.ClassId "
    "LEFT JOIN dbo.Sections sec ON sec.Id = c.SectionId ";

// GET /api/admin/announcements?search= - active only, school-wide
// and class, newest first. Optional search matches the message.
void listAdminAnnouncements(const Database& db,
                            const httplib::Request& req,
                            httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;
    const std::string search = trim(req.get_param_value("search"));
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin announcements list",
                  std::string(kAnnouncementSelect) +
                      "WHERE a.ExpiresAtUtc > SYSUTCDATETIME() "
                      "AND (? = '' OR a.Message LIKE ? ESCAPE '\\') "
                      "ORDER BY a.CreatedAtUtc DESC, a.Id DESC",
                  {search, likePattern(search)}, rows)) {
        return;
    }
    json items = json::array();
    for (const DbRow& row : rows) {
        items.push_back(announcementJson(row, user.userId));
    }
    sendJson(res, 200, {{"items", items}});
}

// POST /api/admin/announcements {message} - school-wide, expires
// exactly 24 hours after creation (database clock).
void createAdminAnnouncement(const Database& db,
                             const httplib::Request& req,
                             httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    json body;
    if (!parseBody(req, res, body)) return;
    if (body.contains("classId") && !body["classId"].is_null()) {
        sendError(res, 400,
                  "Admin announcements here are school-wide. Class "
                  "announcements are posted by teachers for their "
                  "classes.");
        return;
    }
    std::string message;
    std::string error;
    if (!requiredText(body, "message", "Message", 1000, message, error)) {
        sendError(res, 400, error);
        return;
    }
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin announcement create",
                  "INSERT INTO dbo.Announcements (AuthorUserId, "
                  "ClassId, Message, ExpiresAtUtc) "
                  "OUTPUT INSERTED.Id AS Id "
                  "VALUES (CAST(? AS INT), NULL, ?, "
                  "DATEADD(HOUR, 24, SYSUTCDATETIME()))",
                  {std::to_string(user.userId), message}, rows)) {
        return;
    }
    const long long announcementId =
        rows.empty() ? 0 : rows[0].at("Id").asInt();
    writeAudit(db, user.userId, "CreateAnnouncement", "Announcement",
               announcementId,
               {{"classId", nullptr}, {"scope", "School-wide"}});
    if (!runQuery(db, res, "Admin announcement read back",
                  std::string(kAnnouncementSelect) +
                      "WHERE a.Id = CAST(? AS INT)",
                  {std::to_string(announcementId)}, rows)) {
        return;
    }
    json announcement = rows.empty()
                            ? json(nullptr)
                            : announcementJson(rows[0], user.userId);
    sendJson(res, 201,
             {{"message", "Announcement posted successfully."},
              {"announcement", announcement}});
}

// DELETE /api/admin/announcements/{id} - admin may delete any
// announcement, active or already expired.
void deleteAdminAnnouncement(const Database& db,
                             const httplib::Request& req,
                             httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long announcementId = 0;
    if (!parsePathId(req, res, announcementId)) return;
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Admin announcement lookup",
                  "SELECT AuthorUserId AS AuthorUserId, "
                  "ClassId AS ClassId FROM dbo.Announcements "
                  "WHERE Id = CAST(? AS INT)",
                  {std::to_string(announcementId)}, rows)) {
        return;
    }
    if (rows.empty()) {
        sendError(res, 404, "Announcement not found.");
        return;
    }
    const json classId = intOrNull(rows[0].at("ClassId"));
    const long long authorUserId = rows[0].at("AuthorUserId").asInt();
    if (!runExecute(db, res, "Admin announcement delete",
                    "DELETE FROM dbo.Announcements "
                    "WHERE Id = CAST(? AS INT)",
                    {std::to_string(announcementId)})) {
        return;
    }
    writeAudit(db, user.userId, "DeleteAnnouncement", "Announcement",
               announcementId,
               {{"classId", classId}, {"authorUserId", authorUserId}});
    sendJson(res, 200,
             {{"message", "Announcement deleted successfully."}});
}

// ==================================================================
// CSV student import
// Header (exact, case-insensitive, trimmed):
//   FullName,FatherName,ContactNumber,Address,DateOfBirth,Gender,
//   RegistrationNumber,AdmissionDate,ClassLabel,RollNumber
// Quoted fields, commas inside quotes, "" escapes, CRLF and a UTF-8
// BOM are supported. dryRun only previews; a real import is
// all-or-nothing (any row error imports nobody).
// ==================================================================

struct CsvRecord {
    int lineNumber = 0;  // physical line where the record starts
    std::vector<std::string> fields;
};

// Small RFC-4180-style parser. Returns false with a message when the
// text is malformed (unterminated quote, junk after a closing
// quote). Blank lines are skipped but still counted for line
// numbers, so preview row numbers match the file the admin sees.
bool parseCsv(const std::string& rawText, std::vector<CsvRecord>& records,
              std::string& error) {
    std::string text = rawText;
    // Strip a UTF-8 BOM (Excel adds one).
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text = text.substr(3);
    }
    records.clear();
    size_t i = 0;
    int line = 1;
    while (i < text.size()) {
        // Skip blank lines.
        if (text[i] == '\r' || text[i] == '\n') {
            if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') {
                ++i;
            }
            ++i;
            ++line;
            continue;
        }
        CsvRecord record;
        record.lineNumber = line;
        bool recordDone = false;
        while (!recordDone) {
            std::string field;
            if (i < text.size() && text[i] == '"') {
                ++i;  // opening quote
                bool closed = false;
                while (i < text.size()) {
                    if (text[i] == '"') {
                        if (i + 1 < text.size() && text[i + 1] == '"') {
                            field += '"';
                            i += 2;
                        } else {
                            ++i;
                            closed = true;
                            break;
                        }
                    } else {
                        if (text[i] == '\n') ++line;
                        field += text[i];
                        ++i;
                    }
                }
                if (!closed) {
                    error = "The CSV file has an unfinished quoted "
                            "field starting on line " +
                            std::to_string(record.lineNumber) + ".";
                    return false;
                }
                // After a closing quote only spaces, a comma or the
                // end of the line may follow.
                while (i < text.size() &&
                       (text[i] == ' ' || text[i] == '\t')) {
                    ++i;
                }
                if (i < text.size() && text[i] != ',' && text[i] != '\r' &&
                    text[i] != '\n') {
                    error = "The CSV file is malformed on line " +
                            std::to_string(record.lineNumber) +
                            " (unexpected text after a closing quote).";
                    return false;
                }
            } else {
                while (i < text.size() && text[i] != ',' &&
                       text[i] != '\r' && text[i] != '\n') {
                    field += text[i];
                    ++i;
                }
            }
            record.fields.push_back(field);
            if (i < text.size() && text[i] == ',') {
                ++i;
                // A trailing comma means one more (empty) field,
                // handled by the next loop pass.
                if (i >= text.size()) {
                    record.fields.push_back("");
                    recordDone = true;
                }
            } else {
                if (i < text.size() &&
                    (text[i] == '\r' || text[i] == '\n')) {
                    if (text[i] == '\r' && i + 1 < text.size() &&
                        text[i + 1] == '\n') {
                        ++i;
                    }
                    ++i;
                    ++line;
                }
                recordDone = true;
            }
        }
        // A line of only spaces is a blank line, not a data row.
        bool allBlank = true;
        for (const std::string& field : record.fields) {
            if (!trim(field).empty()) allBlank = false;
        }
        if (!allBlank) records.push_back(record);
    }
    return true;
}

// Class label comparison key: case-insensitive, spaces removed, so
// "8-A", "8 - a" and " 8-A " all match the same class.
std::string classLabelKey(const std::string& label) {
    std::string key;
    for (char c : toLower(label)) {
        if (c != ' ' && c != '\t') key += c;
    }
    return key;
}

struct ImportRow {
    int rowNumber = 0;
    std::string fullName;
    std::string fatherName;
    std::string contactNumber;
    std::string address;
    std::string dateOfBirth;
    std::string gender;  // normalized Male/Female/Other or ""
    std::string registrationNumber;
    std::string admissionDate;
    std::string classLabel;
    long long classId = 0;  // 0 = unresolved
    long long rollNumber = 0;
    bool rollValid = false;
    std::vector<std::string> errors;
};

// POST /api/admin/students/import {csvText, dryRun}
// Always 200 for a parseable CSV with the exact header; 400 for a
// malformed file/header or more than 1000 data rows. dryRun
// defaults to true when omitted (preview is the safe default).
void importStudents(const Database& db, const httplib::Request& req,
                    httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    std::string error;
    std::string csvText;
    if (!body.contains("csvText") || !body["csvText"].is_string()) {
        sendError(res, 400, "CSV text is required.");
        return;
    }
    csvText = body["csvText"].get<std::string>();
    if (trim(csvText).empty()) {
        sendError(res, 400, "CSV text is empty.");
        return;
    }
    if (csvText.size() > 5 * 1024 * 1024) {
        sendError(res, 400, "The CSV text is too large (maximum 5 MB).");
        return;
    }
    bool dryRun = true;
    if (!boolField(body, "dryRun", "Dry run", false, true, dryRun, error)) {
        sendError(res, 400, error);
        return;
    }

    std::vector<CsvRecord> records;
    if (!parseCsv(csvText, records, error)) {
        sendError(res, 400, error);
        return;
    }
    static const char* kExpectedHeader[] = {
        "FullName",   "FatherName",       "ContactNumber", "Address",
        "DateOfBirth", "Gender",          "RegistrationNumber",
        "AdmissionDate", "ClassLabel",    "RollNumber"};
    constexpr size_t kColumnCount = 10;
    bool headerOk = !records.empty() &&
                    records[0].fields.size() == kColumnCount;
    if (headerOk) {
        for (size_t i = 0; i < kColumnCount; ++i) {
            if (toLower(trim(records[0].fields[i])) !=
                toLower(kExpectedHeader[i])) {
                headerOk = false;
            }
        }
    }
    if (!headerOk) {
        sendError(res, 400,
                  "The first row must be exactly this header: "
                  "FullName,FatherName,ContactNumber,Address,"
                  "DateOfBirth,Gender,RegistrationNumber,"
                  "AdmissionDate,ClassLabel,RollNumber");
        return;
    }
    const size_t dataCount = records.size() - 1;
    if (dataCount > 1000) {
        sendError(res, 400,
                  "Too many rows. Please import at most 1000 students "
                  "at a time.");
        return;
    }

    // Reference data loaded once: classes (for ClassLabel matching),
    // existing registration numbers, and taken active roll numbers.
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Import classes",
                  "SELECT c.Id AS Id, c.Name + '-' + sec.Name AS Label, "
                  "c.AcademicYear AS AcademicYear, "
                  "c.IsActive AS IsActive "
                  "FROM dbo.Classes c "
                  "JOIN dbo.Sections sec ON sec.Id = c.SectionId",
                  {}, rows)) {
        return;
    }
    struct ClassChoice {
        long long id;
        std::string label;
        std::string academicYear;
        bool isActive;
    };
    std::map<std::string, std::vector<ClassChoice>> classesByLabel;
    for (const DbRow& row : rows) {
        classesByLabel[classLabelKey(row.at("Label").value)].push_back(
            {row.at("Id").asInt(), row.at("Label").value,
             row.at("AcademicYear").value,
             row.at("IsActive").asBool(false)});
    }
    if (!runQuery(db, res, "Import registration numbers",
                  "SELECT RegistrationNumber AS RegistrationNumber "
                  "FROM dbo.Students",
                  {}, rows)) {
        return;
    }
    std::set<std::string> existingRegistrations;
    for (const DbRow& row : rows) {
        existingRegistrations.insert(
            toLower(trim(row.at("RegistrationNumber").value)));
    }
    if (!runQuery(db, res, "Import roll numbers",
                  "SELECT ClassId AS ClassId, RollNumber AS RollNumber "
                  "FROM dbo.Enrollments WHERE Status = 'Active'",
                  {}, rows)) {
        return;
    }
    std::set<std::pair<long long, long long>> takenRolls;
    for (const DbRow& row : rows) {
        takenRolls.emplace(row.at("ClassId").asInt(),
                           row.at("RollNumber").asInt());
    }

    const std::string today = todayPkt();
    std::vector<ImportRow> importRows;
    std::map<std::string, int> registrationFirstRow;
    std::map<std::pair<long long, long long>, int> rollFirstRow;
    for (size_t r = 1; r < records.size(); ++r) {
        ImportRow row;
        row.rowNumber = records[r].lineNumber;
        std::vector<std::string> fields = records[r].fields;
        if (fields.size() != kColumnCount) {
            row.errors.push_back("Expected 10 columns, found " +
                                 std::to_string(fields.size()) + ".");
            fields.resize(kColumnCount);
        }
        for (std::string& field : fields) field = trim(field);
        row.fullName = fields[0];
        row.fatherName = fields[1];
        row.contactNumber = fields[2];
        row.address = fields[3];
        row.dateOfBirth = fields[4];
        const std::string genderText = fields[5];
        row.registrationNumber = fields[6];
        row.admissionDate = fields[7];
        row.classLabel = fields[8];
        const std::string rollText = fields[9];

        if (row.fullName.empty()) {
            row.errors.push_back("FullName is required.");
        } else if (textLength(row.fullName) > 120) {
            row.errors.push_back("FullName must be at most 120 characters.");
        }
        if (row.fatherName.empty()) {
            row.errors.push_back("FatherName is required.");
        } else if (textLength(row.fatherName) > 120) {
            row.errors.push_back(
                "FatherName must be at most 120 characters.");
        }
        if (textLength(row.contactNumber) > 30) {
            row.errors.push_back(
                "ContactNumber must be at most 30 characters.");
        }
        if (textLength(row.address) > 300) {
            row.errors.push_back("Address must be at most 300 characters.");
        }
        if (!row.dateOfBirth.empty()) {
            if (!isValidDate(row.dateOfBirth)) {
                row.errors.push_back(
                    "DateOfBirth must be a valid date (YYYY-MM-DD).");
            } else if (row.dateOfBirth > today) {
                row.errors.push_back("DateOfBirth cannot be in the future.");
            }
        }
        if (!genderText.empty()) {
            const std::string lower = toLower(genderText);
            if (lower == "male") row.gender = "Male";
            else if (lower == "female") row.gender = "Female";
            else if (lower == "other") row.gender = "Other";
            else {
                row.gender = genderText;
                row.errors.push_back(
                    "Gender must be Male, Female or Other.");
            }
        }
        if (row.registrationNumber.empty()) {
            row.errors.push_back("RegistrationNumber is required.");
        } else if (textLength(row.registrationNumber) > 50) {
            row.errors.push_back(
                "RegistrationNumber must be at most 50 characters.");
        } else {
            const std::string key = toLower(row.registrationNumber);
            const auto first = registrationFirstRow.find(key);
            if (first != registrationFirstRow.end()) {
                row.errors.push_back(
                    "Duplicate RegistrationNumber in this file "
                    "(also on row " +
                    std::to_string(first->second) + ").");
            } else {
                registrationFirstRow[key] = row.rowNumber;
                if (existingRegistrations.count(key) > 0) {
                    row.errors.push_back(
                        "A student with this RegistrationNumber "
                        "already exists.");
                }
            }
        }
        if (!row.admissionDate.empty() &&
            !isValidDate(row.admissionDate)) {
            row.errors.push_back(
                "AdmissionDate must be a valid date (YYYY-MM-DD).");
        }

        // ClassLabel -> one active class. The same label in two
        // academic years is ambiguous and must be fixed by the admin
        // (rename/deactivate one class) instead of guessing.
        std::string resolvedLabel;
        if (row.classLabel.empty()) {
            row.errors.push_back("ClassLabel is required.");
        } else {
            const auto match =
                classesByLabel.find(classLabelKey(row.classLabel));
            if (match == classesByLabel.end()) {
                row.errors.push_back("Class " + row.classLabel +
                                     " was not found.");
            } else {
                std::vector<ClassChoice> active;
                for (const ClassChoice& choice : match->second) {
                    if (choice.isActive) active.push_back(choice);
                }
                if (active.empty()) {
                    row.errors.push_back("Class " + row.classLabel +
                                         " is inactive.");
                } else if (active.size() > 1) {
                    std::string years;
                    for (size_t i = 0; i < active.size(); ++i) {
                        if (i > 0) years += ", ";
                        years += active[i].academicYear;
                    }
                    row.errors.push_back(
                        "Class " + row.classLabel +
                        " exists in more than one academic year (" +
                        years +
                        "), so it is not clear which class is meant.");
                } else {
                    row.classId = active[0].id;
                    resolvedLabel = active[0].label;
                }
            }
        }

        if (rollText.empty()) {
            row.errors.push_back("RollNumber is required.");
        } else {
            bool digits = rollText.size() <= 6;
            for (char c : rollText) {
                if (!std::isdigit(static_cast<unsigned char>(c))) {
                    digits = false;
                }
            }
            const long long roll =
                digits ? std::strtoll(rollText.c_str(), nullptr, 10) : 0;
            if (!digits || roll <= 0) {
                row.errors.push_back(
                    "RollNumber must be a positive number.");
            } else {
                row.rollNumber = roll;
                row.rollValid = true;
            }
        }
        if (row.classId > 0 && row.rollValid) {
            const auto key = std::make_pair(row.classId, row.rollNumber);
            const auto first = rollFirstRow.find(key);
            if (first != rollFirstRow.end()) {
                row.errors.push_back(
                    "Duplicate RollNumber " +
                    std::to_string(row.rollNumber) + " for class " +
                    resolvedLabel + " in this file (also on row " +
                    std::to_string(first->second) + ").");
            } else {
                rollFirstRow[key] = row.rowNumber;
                if (takenRolls.count(key) > 0) {
                    row.errors.push_back(
                        "RollNumber " + std::to_string(row.rollNumber) +
                        " is already used in class " + resolvedLabel +
                        ".");
                }
            }
        }
        importRows.push_back(row);
    }

    long long validRows = 0;
    json preview = json::array();
    for (const ImportRow& row : importRows) {
        if (row.errors.empty()) ++validRows;
        json errors = json::array();
        for (const std::string& message : row.errors) {
            errors.push_back(message);
        }
        auto textOrNullValue = [](const std::string& value) {
            return value.empty() ? json(nullptr) : json(value);
        };
        preview.push_back(
            {{"rowNumber", row.rowNumber},
             {"fullName", row.fullName},
             {"fatherName", row.fatherName},
             {"contactNumber", textOrNullValue(row.contactNumber)},
             {"address", textOrNullValue(row.address)},
             {"dateOfBirth", textOrNullValue(row.dateOfBirth)},
             {"gender", textOrNullValue(row.gender)},
             {"registrationNumber", row.registrationNumber},
             {"admissionDate", textOrNullValue(row.admissionDate)},
             {"classLabel", row.classLabel},
             {"classId", row.classId > 0 ? json(row.classId)
                                         : json(nullptr)},
             {"rollNumber", row.rollValid ? json(row.rollNumber)
                                          : json(nullptr)},
             {"errors", errors}});
    }
    const long long totalRows = static_cast<long long>(importRows.size());
    const long long errorRows = totalRows - validRows;

    long long imported = 0;
    std::string message;
    if (dryRun) {
        message = "Preview only: " + std::to_string(validRows) +
                  " of " + std::to_string(totalRows) +
                  " rows are valid. Nothing was imported.";
    } else if (errorRows > 0) {
        message = "No students were imported because " +
                  std::to_string(errorRows) +
                  " row(s) have errors. Please fix them and try again.";
    } else if (validRows == 0) {
        message = "There were no student rows to import.";
    } else {
        // All-or-nothing in one transaction. OPENJSON keeps the
        // whole import to two parameters however many rows there
        // are; enrollments join back on the unique registration
        // number to find each new student id.
        json payload = json::array();
        for (const ImportRow& row : importRows) {
            auto textOrNullValue = [](const std::string& value) {
                return value.empty() ? json(nullptr) : json(value);
            };
            payload.push_back(
                {{"FullName", row.fullName},
                 {"FatherName", row.fatherName},
                 {"ContactNumber", textOrNullValue(row.contactNumber)},
                 {"Address", textOrNullValue(row.address)},
                 {"DateOfBirth", textOrNullValue(row.dateOfBirth)},
                 {"Gender", textOrNullValue(row.gender)},
                 {"RegistrationNumber", row.registrationNumber},
                 {"AdmissionDate", textOrNullValue(row.admissionDate)},
                 {"ClassId", row.classId},
                 {"RollNumber", row.rollNumber}});
        }
        const std::string payloadText = payload.dump();
        long long affected = 0;
        if (!executeAffected(
                db, res, "Import students",
                "SET NOCOUNT ON; SET XACT_ABORT ON; "
                "BEGIN TRANSACTION; "
                "INSERT INTO dbo.Students (FullName, FatherName, "
                "ContactNumber, Address, DateOfBirth, Gender, "
                "RegistrationNumber, AdmissionDate) "
                "SELECT FullName, FatherName, ContactNumber, Address, "
                "CAST(DateOfBirth AS DATE), Gender, "
                "RegistrationNumber, CAST(AdmissionDate AS DATE) "
                "FROM OPENJSON(?) WITH ("
                "FullName NVARCHAR(120), FatherName NVARCHAR(120), "
                "ContactNumber NVARCHAR(30), Address NVARCHAR(300), "
                "DateOfBirth NVARCHAR(10), Gender NVARCHAR(20), "
                "RegistrationNumber NVARCHAR(50), "
                "AdmissionDate NVARCHAR(10)); "
                "INSERT INTO dbo.Enrollments (StudentId, ClassId, "
                "RollNumber, Status, EnrolledOn) "
                "SELECT s.Id, j.ClassId, j.RollNumber, 'Active', "
                "CAST(? AS DATE) "
                "FROM OPENJSON(?) WITH ("
                "RegistrationNumber NVARCHAR(50), ClassId INT, "
                "RollNumber INT) j "
                "JOIN dbo.Students s "
                "ON s.RegistrationNumber = j.RegistrationNumber; "
                "COMMIT TRANSACTION;",
                {payloadText, today, payloadText}, affected,
                "A registration number or roll number was just taken "
                "by someone else, so no students were imported. "
                "Please preview again and retry.")) {
            return;
        }
        imported = validRows;
        writeAudit(db, user.userId, "ImportStudents", "Student", 0,
                   {{"imported", imported}, {"totalRows", totalRows}});
        message = std::to_string(imported) +
                  " student(s) imported successfully.";
    }

    sendJson(res, 200,
             {{"dryRun", dryRun},
              {"totalRows", totalRows},
              {"validRows", validRows},
              {"errorRows", errorRows},
              {"preview", preview},
              {"imported", imported},
              {"message", message}});
}

// ==================================================================
// Student promotion
// ==================================================================

// GET /api/admin/students/promote-candidates?classId=
// Active students of the class, roll order (the frontend checklist).
void promoteCandidates(const Database& db, const httplib::Request& req,
                       httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;
    bool hasClass = false;
    long long classId = 0;
    if (!optionalIdParam(req, "classId", hasClass, classId)) {
        sendError(res, 400, "classId must be a positive number.");
        return;
    }
    if (!hasClass) {
        sendError(res, 400, "classId is required.");
        return;
    }
    bool found = false;
    bool isActive = false;
    std::string classLabel;
    std::string academicYear;
    if (!lookupClass(db, res, classId, found, isActive, classLabel,
                     academicYear)) {
        return;
    }
    if (!found) {
        sendError(res, 404, "Class not found.");
        return;
    }
    if (!isActive) {
        sendError(res, 409,
                  "Class " + classLabel +
                      " is inactive. Please choose an active class.");
        return;
    }
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Promote candidates",
                  "SELECT s.Id AS StudentId, s.FullName AS StudentName, "
                  "s.RegistrationNumber AS RegistrationNumber, "
                  "e.RollNumber AS RollNumber "
                  "FROM dbo.Enrollments e "
                  "JOIN dbo.Students s ON s.Id = e.StudentId "
                  "  AND s.IsActive = 1 "
                  "WHERE e.ClassId = CAST(? AS INT) "
                  "AND e.Status = 'Active' "
                  "ORDER BY e.RollNumber, s.FullName",
                  {std::to_string(classId)}, rows)) {
        return;
    }
    json items = json::array();
    for (const DbRow& row : rows) {
        items.push_back(
            {{"studentId", row.at("StudentId").asInt()},
             {"studentName", row.at("StudentName").value},
             {"registrationNumber", row.at("RegistrationNumber").value},
             {"rollNumber", row.at("RollNumber").asInt()}});
    }
    sendJson(res, 200,
             {{"classId", classId},
              {"classLabel", classLabel},
              {"academicYear", academicYear},
              {"items", items}});
}

// POST /api/admin/students/promote
// {fromClassId, toClassId, studentIds?, rollMode}
// studentIds empty/missing promotes every active student of the
// from-class. rollMode "keep" refuses (409, nothing changed) when a
// kept roll number is already used in the target class;
// "resequence" assigns the next free roll numbers after the target
// class's current maximum, in old-roll order (gaps are not filled).
// Old enrollments close as Promoted; new ones start Active, all in
// one transaction.
void promoteStudents(const Database& db, const httplib::Request& req,
                     httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    std::string error;
    long long fromClassId = 0;
    long long toClassId = 0;
    if (!requiredId(body, "fromClassId", "From class", fromClassId,
                    error) ||
        !requiredId(body, "toClassId", "To class", toClassId, error)) {
        sendError(res, 400, error);
        return;
    }
    if (fromClassId == toClassId) {
        sendError(res, 400,
                  "From class and to class must be different.");
        return;
    }
    std::string rollMode = "keep";
    if (body.contains("rollMode") && !body["rollMode"].is_null()) {
        std::string rollModeText;
        if (!requiredText(body, "rollMode", "Roll mode", 20, rollModeText,
                          error)) {
            sendError(res, 400, error);
            return;
        }
        rollMode = toLower(rollModeText);
        if (rollMode != "keep" && rollMode != "resequence") {
            sendError(res, 400,
                      "Roll mode must be \"keep\" or \"resequence\".");
            return;
        }
    }
    std::vector<long long> requestedIds;
    if (body.contains("studentIds") && !body["studentIds"].is_null()) {
        if (!body["studentIds"].is_array()) {
            sendError(res, 400, "Student ids must be a list.");
            return;
        }
        if (body["studentIds"].size() > 1000) {
            sendError(res, 400, "Too many students (maximum 1000).");
            return;
        }
        std::set<long long> seen;
        for (const json& item : body["studentIds"]) {
            long long studentId = 0;
            json wrapper = {{"studentId", item}};
            if (!jsonInt(wrapper, "studentId", studentId) ||
                studentId <= 0 || studentId > 2147483647LL) {
                sendError(res, 400,
                          "Every student id must be a positive number.");
                return;
            }
            if (seen.insert(studentId).second) {
                requestedIds.push_back(studentId);
            }
        }
    }

    bool fromFound = false;
    bool fromActive = false;
    std::string fromLabel;
    std::string fromYear;
    bool toFound = false;
    bool toActive = false;
    std::string toLabel;
    std::string toYear;
    if (!lookupClass(db, res, fromClassId, fromFound, fromActive,
                     fromLabel, fromYear) ||
        !lookupClass(db, res, toClassId, toFound, toActive, toLabel,
                     toYear)) {
        return;
    }
    if (!fromFound) {
        sendError(res, 404, "From class not found.");
        return;
    }
    if (!toFound) {
        sendError(res, 404, "To class not found.");
        return;
    }
    if (!fromActive) {
        sendError(res, 409,
                  "Class " + fromLabel +
                      " is inactive. Please choose an active class.");
        return;
    }
    if (!toActive) {
        sendError(res, 409,
                  "Class " + toLabel +
                      " is inactive. Please choose an active class.");
        return;
    }

    // Active students of the from-class, old-roll order.
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Promote from-class students",
                  "SELECT s.Id AS StudentId, s.FullName AS StudentName, "
                  "e.RollNumber AS RollNumber "
                  "FROM dbo.Enrollments e "
                  "JOIN dbo.Students s ON s.Id = e.StudentId "
                  "  AND s.IsActive = 1 "
                  "WHERE e.ClassId = CAST(? AS INT) "
                  "AND e.Status = 'Active' "
                  "ORDER BY e.RollNumber, s.FullName",
                  {std::to_string(fromClassId)}, rows)) {
        return;
    }
    struct PromoteStudent {
        long long studentId;
        std::string studentName;
        long long oldRoll;
        long long newRoll = 0;
    };
    std::vector<PromoteStudent> candidates;
    std::set<long long> candidateIds;
    for (const DbRow& row : rows) {
        candidates.push_back({row.at("StudentId").asInt(),
                              row.at("StudentName").value,
                              row.at("RollNumber").asInt(), 0});
        candidateIds.insert(row.at("StudentId").asInt());
    }

    std::vector<PromoteStudent> selected;
    if (requestedIds.empty()) {
        selected = candidates;
    } else {
        json invalidIds = json::array();
        std::set<long long> requestedSet(requestedIds.begin(),
                                         requestedIds.end());
        for (long long studentId : requestedIds) {
            if (candidateIds.count(studentId) == 0) {
                invalidIds.push_back(studentId);
            }
        }
        if (!invalidIds.empty()) {
            sendJson(res, 400,
                     {{"error",
                       "Some students are not active students of "
                       "class " +
                           fromLabel +
                           ", so nobody was promoted. Please refresh "
                           "and try again."},
                      {"invalidStudentIds", invalidIds}});
            return;
        }
        for (const PromoteStudent& candidate : candidates) {
            if (requestedSet.count(candidate.studentId) > 0) {
                selected.push_back(candidate);
            }
        }
    }
    if (selected.empty()) {
        sendJson(res, 200,
                 {{"message",
                   "There are no active students in class " + fromLabel +
                       " to promote."},
                  {"promoted", 0},
                  {"students", json::array()}});
        return;
    }

    // Target class roll numbers already in use.
    if (!runQuery(db, res, "Promote target rolls",
                  "SELECT e.RollNumber AS RollNumber, "
                  "s.Id AS StudentId, s.FullName AS StudentName "
                  "FROM dbo.Enrollments e "
                  "JOIN dbo.Students s ON s.Id = e.StudentId "
                  "WHERE e.ClassId = CAST(? AS INT) "
                  "AND e.Status = 'Active'",
                  {std::to_string(toClassId)}, rows)) {
        return;
    }
    std::map<long long, std::pair<long long, std::string>> targetRolls;
    long long maxTargetRoll = 0;
    for (const DbRow& row : rows) {
        const long long roll = row.at("RollNumber").asInt();
        targetRolls[roll] = {row.at("StudentId").asInt(),
                             row.at("StudentName").value};
        if (roll > maxTargetRoll) maxTargetRoll = roll;
    }

    if (rollMode == "keep") {
        json conflicts = json::array();
        for (PromoteStudent& student : selected) {
            student.newRoll = student.oldRoll;
            const auto clash = targetRolls.find(student.oldRoll);
            if (clash != targetRolls.end()) {
                conflicts.push_back(
                    {{"studentId", student.studentId},
                     {"studentName", student.studentName},
                     {"rollNumber", student.oldRoll},
                     {"conflictingStudentId", clash->second.first},
                     {"conflictingStudentName", clash->second.second}});
            }
        }
        if (!conflicts.empty()) {
            sendJson(res, 409,
                     {{"error",
                       "Some roll numbers are already used in class " +
                           toLabel +
                           ", so nobody was promoted. Use resequence "
                           "mode or fix the roll numbers first."},
                      {"conflicts", conflicts}});
            return;
        }
    } else {
        long long nextRoll = maxTargetRoll + 1;
        for (PromoteStudent& student : selected) {
            student.newRoll = nextRoll++;
        }
    }

    // One transaction via OPENJSON (see the import note). Closing
    // the old enrollments first frees the one-active-per-student
    // index for the new rows.
    json payload = json::array();
    for (const PromoteStudent& student : selected) {
        payload.push_back({{"StudentId", student.studentId},
                           {"RollNumber", student.newRoll}});
    }
    const std::string today = todayPkt();
    long long affected = 0;
    if (!executeAffected(
            db, res, "Promote students",
            "SET NOCOUNT ON; SET XACT_ABORT ON; BEGIN TRANSACTION; "
            "UPDATE e SET e.Status = 'Promoted', "
            "e.EndedOn = CAST(? AS DATE) "
            "FROM dbo.Enrollments e "
            "JOIN OPENJSON(?) WITH (StudentId INT) j "
            "ON j.StudentId = e.StudentId "
            "WHERE e.ClassId = CAST(? AS INT) AND e.Status = 'Active'; "
            "INSERT INTO dbo.Enrollments (StudentId, ClassId, "
            "RollNumber, Status, EnrolledOn) "
            "SELECT j.StudentId, CAST(? AS INT), j.RollNumber, "
            "'Active', CAST(? AS DATE) "
            "FROM OPENJSON(?) WITH (StudentId INT, RollNumber INT) j; "
            "COMMIT TRANSACTION;",
            {today, payload.dump(), std::to_string(fromClassId),
             std::to_string(toClassId), today, payload.dump()},
            affected,
            "A roll number or enrollment was just changed by "
            "someone else, so nobody was promoted. Please refresh "
            "and try again.")) {
        return;
    }

    writeAudit(db, user.userId, "PromoteStudents", "Class", toClassId,
               {{"fromClassId", fromClassId},
                {"fromClassLabel", fromLabel},
                {"toClassId", toClassId},
                {"toClassLabel", toLabel},
                {"rollMode", rollMode},
                {"promoted", static_cast<long long>(selected.size())}});

    json students = json::array();
    for (const PromoteStudent& student : selected) {
        students.push_back({{"studentId", student.studentId},
                            {"studentName", student.studentName},
                            {"oldRollNumber", student.oldRoll},
                            {"newRollNumber", student.newRoll}});
    }
    sendJson(res, 200,
             {{"message",
               std::to_string(selected.size()) +
                   " student(s) promoted from class " + fromLabel +
                   " to class " + toLabel + "."},
              {"promoted", static_cast<long long>(selected.size())},
              {"students", students}});
}

// ==================================================================
// Reports (JSON) and dropdown metadata
// ==================================================================

double percentage1dp(double numerator, double denominator) {
    return std::round(numerator / denominator * 1000.0) / 10.0;
}

// Same grade scale as the student result card.
std::string gradeFor(double percentage) {
    if (percentage >= 90) return "A+";
    if (percentage >= 80) return "A";
    if (percentage >= 70) return "B";
    if (percentage >= 60) return "C";
    if (percentage >= 50) return "D";
    return "F";
}

// GET /api/admin/reports/meta - dropdown data for the report,
// import and promote screens. Classes/subjects are active only;
// exam terms are the fixed Mid Term / Final Term list.
void reportsMeta(const Database& db, const httplib::Request& req,
                 httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Reports meta classes",
                  "SELECT c.Id AS Id, c.Name + '-' + sec.Name AS Label, "
                  "c.Name AS Name, sec.Name AS SectionName, "
                  "c.AcademicYear AS AcademicYear "
                  "FROM dbo.Classes c "
                  "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                  "WHERE c.IsActive = 1 "
                  "ORDER BY c.AcademicYear DESC, c.Name, sec.Name",
                  {}, rows)) {
        return;
    }
    json classes = json::array();
    for (const DbRow& row : rows) {
        classes.push_back({{"id", row.at("Id").asInt()},
                           {"label", row.at("Label").value},
                           {"name", row.at("Name").value},
                           {"sectionName", row.at("SectionName").value},
                           {"academicYear", row.at("AcademicYear").value}});
    }
    if (!runQuery(db, res, "Reports meta subjects",
                  "SELECT Id AS Id, Name AS Name "
                  "FROM dbo.Subjects WHERE IsActive = 1 ORDER BY Name",
                  {}, rows)) {
        return;
    }
    json subjects = json::array();
    for (const DbRow& row : rows) {
        subjects.push_back({{"id", row.at("Id").asInt()},
                            {"name", row.at("Name").value},
});
    }
    // Exam terms are a fixed list stored as text in Results.ExamTerm.
    json terms = json::array();
    terms.push_back({{"name", "Mid Term"}});
    terms.push_back({{"name", "Final Term"}});
    sendJson(res, 200,
             {{"classes", classes},
              {"subjects", subjects},
              {"terms", terms}});
}

// GET /api/admin/reports/attendance?classId=&from=&to=
// Defaults: first of the current PKT month to today. Active
// students (of the class, or all classes) with present/absent counts
// in the range; percentage is null when nothing was marked.
void attendanceReport(const Database& db, const httplib::Request& req,
                      httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;

    bool hasClass = false;
    long long classId = 0;
    if (!optionalIdParam(req, "classId", hasClass, classId)) {
        sendError(res, 400, "classId must be a positive number.");
        return;
    }
    const std::string today = todayPkt();
    std::string from = today.substr(0, 8) + "01";
    std::string to = today;
    const std::string fromText = trim(req.get_param_value("from"));
    const std::string toText = trim(req.get_param_value("to"));
    if (!fromText.empty()) {
        if (!isValidDate(fromText)) {
            sendError(res, 400,
                      "From date must be a valid date (YYYY-MM-DD).");
            return;
        }
        from = fromText;
    }
    if (!toText.empty()) {
        if (!isValidDate(toText)) {
            sendError(res, 400,
                      "To date must be a valid date (YYYY-MM-DD).");
            return;
        }
        to = toText;
    }
    if (from > to) {
        sendError(res, 400, "From date cannot be after to date.");
        return;
    }
    const long long rangeDays =
        daysFromCivil(std::stoi(to.substr(0, 4)),
                      std::stoi(to.substr(5, 2)),
                      std::stoi(to.substr(8, 2))) -
        daysFromCivil(std::stoi(from.substr(0, 4)),
                      std::stoi(from.substr(5, 2)),
                      std::stoi(from.substr(8, 2))) +
        1;
    if (rangeDays > 366) {
        sendError(res, 400,
                  "The date range is too large (maximum 366 days).");
        return;
    }

    json classLabel = nullptr;
    if (hasClass) {
        bool found = false;
        bool isActive = false;
        std::string label;
        std::string academicYear;
        if (!lookupClass(db, res, classId, found, isActive, label,
                         academicYear)) {
            return;
        }
        if (!found) {
            sendError(res, 404, "Class not found.");
            return;
        }
        classLabel = label;
    }

    std::string sql =
        "SELECT s.Id AS StudentId, s.FullName AS StudentName, "
        "s.RegistrationNumber AS RegistrationNumber, "
        "c.Name + '-' + sec.Name AS ClassLabel, "
        "e.RollNumber AS RollNumber, "
        "COALESCE(SUM(CASE WHEN a.Status = 'P' THEN 1 ELSE 0 END), 0) "
        "AS Present, "
        "COALESCE(SUM(CASE WHEN a.Status = 'A' THEN 1 ELSE 0 END), 0) "
        "AS Absent "
        "FROM dbo.Enrollments e "
        "JOIN dbo.Students s ON s.Id = e.StudentId AND s.IsActive = 1 "
        "JOIN dbo.Classes c ON c.Id = e.ClassId "
        "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
        "LEFT JOIN dbo.Attendance a ON a.StudentId = s.Id "
        "  AND a.AttendanceDate >= CAST(? AS DATE) "
        "  AND a.AttendanceDate <= CAST(? AS DATE) "
        "WHERE e.Status = 'Active' ";
    std::vector<std::string> parameters{from, to};
    if (hasClass) {
        sql += "AND e.ClassId = CAST(? AS INT) ";
        parameters.push_back(std::to_string(classId));
    }
    sql +=
        "GROUP BY s.Id, s.FullName, s.RegistrationNumber, c.Name, "
        "sec.Name, e.RollNumber "
        "ORDER BY ClassLabel, e.RollNumber, s.FullName";

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Attendance report", sql, parameters, rows)) {
        return;
    }
    json items = json::array();
    long long totalPresent = 0;
    long long totalAbsent = 0;
    for (const DbRow& row : rows) {
        const long long present = row.at("Present").asInt();
        const long long absent = row.at("Absent").asInt();
        const long long marked = present + absent;
        totalPresent += present;
        totalAbsent += absent;
        items.push_back(
            {{"studentId", row.at("StudentId").asInt()},
             {"studentName", row.at("StudentName").value},
             {"registrationNumber", row.at("RegistrationNumber").value},
             {"classLabel", row.at("ClassLabel").value},
             {"rollNumber", row.at("RollNumber").asInt()},
             {"present", present},
             {"absent", absent},
             {"marked", marked},
             {"percentage",
              marked > 0
                  ? json(percentage1dp(static_cast<double>(present),
                                       static_cast<double>(marked)))
                  : json(nullptr)}});
    }
    const long long totalMarked = totalPresent + totalAbsent;
    sendJson(
        res, 200,
        {{"from", from},
         {"to", to},
         {"classId", hasClass ? json(classId) : json(nullptr)},
         {"classLabel", classLabel},
         {"items", items},
         {"totals",
          {{"students", static_cast<long long>(items.size())},
           {"present", totalPresent},
           {"absent", totalAbsent},
           {"marked", totalMarked},
           {"percentage",
            totalMarked > 0
                ? json(percentage1dp(static_cast<double>(totalPresent),
                                     static_cast<double>(totalMarked)))
                : json(nullptr)}}}});
}

// GET /api/admin/reports/fees?month=&year=&classId=&status=
// Defaults to the current PKT month/year. All matching fees (no
// pagination) plus totals with per-status counts.
void feesReport(const Database& db, const httplib::Request& req,
                httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;

    const std::string today = todayPkt();
    FeeFilter filter;
    filter.hasMonth = true;
    filter.month = std::stoi(today.substr(5, 2));
    filter.hasYear = true;
    filter.year = std::stoi(today.substr(0, 4));
    bool monthGiven = false;
    bool yearGiven = false;
    long long month = 0;
    long long year = 0;
    if (!optionalIntParam(req, "month", monthGiven, month) ||
        (monthGiven && (month < 1 || month > 12))) {
        sendError(res, 400, "Month must be between 1 and 12.");
        return;
    }
    if (!optionalIntParam(req, "year", yearGiven, year) ||
        (yearGiven && (year < 2000 || year > 2100))) {
        sendError(res, 400, "Year must be between 2000 and 2100.");
        return;
    }
    if (monthGiven) filter.month = month;
    if (yearGiven) filter.year = year;
    if (!optionalIdParam(req, "classId", filter.hasClass,
                         filter.classId)) {
        sendError(res, 400, "classId must be a positive number.");
        return;
    }
    if (!parseFeeStatus(req.get_param_value("status"), filter.status)) {
        sendError(res, 400,
                  "Status must be Unpaid, Partially Paid or Paid.");
        return;
    }

    json classLabel = nullptr;
    if (filter.hasClass) {
        bool found = false;
        bool isActive = false;
        std::string label;
        std::string academicYear;
        if (!lookupClass(db, res, filter.classId, found, isActive, label,
                         academicYear)) {
            return;
        }
        if (!found) {
            sendError(res, 404, "Class not found.");
            return;
        }
        classLabel = label;
    }

    std::vector<std::string> parameters;
    const std::string where = feeWhere(filter, parameters);
    json summary;
    long long total = 0;
    if (!feeSummary(db, res, where, parameters, summary, total)) return;

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Fees report",
                  std::string(kFeeSelect) + kFeeFrom + where +
                      "ORDER BY ClassLabel, s.FullName, x.Id",
                  parameters, rows)) {
        return;
    }
    json items = json::array();
    for (const DbRow& row : rows) items.push_back(feeJson(row));
    sendJson(res, 200,
             {{"month", filter.month},
              {"year", filter.year},
              {"monthLabel", monthLabel(static_cast<int>(filter.year),
                                        static_cast<int>(filter.month))},
              {"classId",
               filter.hasClass ? json(filter.classId) : json(nullptr)},
              {"classLabel", classLabel},
              {"items", items},
              {"totals",
               {{"count", summary["count"]},
                {"totalBilled", summary["totalBilled"]},
                {"totalCollected", summary["totalCollected"]},
                {"totalOutstanding", summary["totalOutstanding"]},
                {"paidCount", summary["paidCount"]},
                {"partialCount", summary["partialCount"]},
                {"unpaidCount", summary["unpaidCount"]}}}});
}

// GET /api/admin/reports/results?classId=&examTerm=&subjectId=
// No examTerm means all terms. Unlike the student card this
// admin report includes unpublished results, flagged isPublished.
void resultsReport(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;

    bool hasClass = false;
    bool hasSubject = false;
    long long classId = 0;
    long long subjectId = 0;
    if (!optionalIdParam(req, "classId", hasClass, classId)) {
        sendError(res, 400, "classId must be a positive number.");
        return;
    }
    // No examTerm means all terms (the "All terms" dropdown choice).
    const std::string examTerm = trim(req.get_param_value("examTerm"));
    if (!examTerm.empty() && examTerm != "Mid Term" &&
        examTerm != "Final Term") {
        sendError(res, 404, "Exam term not found.");
        return;
    }
    if (!optionalIdParam(req, "subjectId", hasSubject, subjectId)) {
        sendError(res, 400, "subjectId must be a positive number.");
        return;
    }
    std::vector<DbRow> rows;
    const json termName =
        examTerm.empty() ? json(nullptr) : json(examTerm);

    json items = json::array();
    double percentageSum = 0.0;
    double highest = 0.0;
    double lowest = 0.0;
    long long percentageCount = 0;
    {
        std::string sql =
            "SELECT s.Id AS StudentId, s.FullName AS StudentName, "
            "s.RegistrationNumber AS RegistrationNumber, "
            "CASE WHEN c.Id IS NULL THEN NULL "
            "ELSE c.Name + '-' + sec.Name END AS ClassLabel, "
            "e.RollNumber AS RollNumber, "
            "sub.Id AS SubjectId, sub.Name AS SubjectName, "
            "r.TotalMarks AS TotalMarks, "
            "r.ObtainedMarks AS ObtainedMarks, "
            "r.QuizMarks AS QuizMarks, "
            "r.IsPublished AS IsPublished, r.ExamTerm AS ExamTerm, "
            "r.AcademicYear AS AcademicYear "
            "FROM dbo.Results r "
            "JOIN dbo.Students s ON s.Id = r.StudentId "
            "JOIN dbo.Subjects sub ON sub.Id = r.SubjectId "
            "LEFT JOIN dbo.Enrollments e ON e.StudentId = s.Id "
            "  AND e.Status = 'Active' "
            "LEFT JOIN dbo.Classes c ON c.Id = e.ClassId "
            "LEFT JOIN dbo.Sections sec ON sec.Id = c.SectionId "
            "WHERE 1 = 1 ";
        std::vector<std::string> parameters;
        if (!examTerm.empty()) {
            sql += "AND r.ExamTerm = ? ";
            parameters.push_back(examTerm);
        }
        if (hasClass) {
            sql += "AND e.ClassId = CAST(? AS INT) ";
            parameters.push_back(std::to_string(classId));
        }
        if (hasSubject) {
            sql += "AND r.SubjectId = CAST(? AS INT) ";
            parameters.push_back(std::to_string(subjectId));
        }
        sql +=
            "ORDER BY ClassLabel, e.RollNumber, s.FullName, sub.Name";
        if (!runQuery(db, res, "Results report", sql, parameters, rows)) {
            return;
        }
        for (const DbRow& row : rows) {
            const double totalMarks = decimalValue(row.at("TotalMarks"));
            const double obtainedMarks =
                decimalValue(row.at("ObtainedMarks"));
            const double percentage =
                totalMarks > 0
                    ? percentage1dp(obtainedMarks, totalMarks)
                    : 0.0;
            if (percentageCount == 0 || percentage > highest) {
                highest = percentage;
            }
            if (percentageCount == 0 || percentage < lowest) {
                lowest = percentage;
            }
            percentageSum += percentage;
            ++percentageCount;
            items.push_back(
                {{"studentId", row.at("StudentId").asInt()},
                 {"studentName", row.at("StudentName").value},
                 {"registrationNumber",
                  row.at("RegistrationNumber").value},
                 {"classLabel", textOrNull(row.at("ClassLabel"))},
                 {"rollNumber", intOrNull(row.at("RollNumber"))},
                 {"subjectId", row.at("SubjectId").asInt()},
                 {"subjectName", row.at("SubjectName").value},
                 {"totalMarks", totalMarks},
                 {"obtainedMarks", obtainedMarks},
                 {"quizMarks", decimalOrNull(row.at("QuizMarks"))},
                 {"percentage", percentage},
                 {"grade", gradeFor(percentage)},
                 {"isPublished", row.at("IsPublished").asBool(false)},
                 {"examTerm", row.at("ExamTerm").value},
                 {"academicYear", row.at("AcademicYear").value}});
        }
    }

    sendJson(res, 200,
             {{"examTerm", termName},
              {"termName", termName},
              {"items", items},
              {"averages",
               {{"count", percentageCount},
                {"averagePercentage",
                 percentageCount > 0
                     ? json(std::round(percentageSum / percentageCount *
                                       10.0) /
                            10.0)
                     : json(nullptr)},
                {"highestPercentage",
                 percentageCount > 0 ? json(highest) : json(nullptr)},
                {"lowestPercentage",
                 percentageCount > 0 ? json(lowest) : json(nullptr)}}}});
}

// ==================================================================
// Audit log viewer
// ==================================================================

// GET /api/admin/audit-log?search=&entityType=&action=&userId=
//                          &from=&to=&page=&pageSize=
// Newest first. from/to are PKT dates, inclusive: a PKT day runs
// from 19:00 UTC the previous day, so the UTC bounds shift by the
// 5-hour offset. entityType/action match exactly (case-insensitive);
// search matches login id, display name, action, entity type and
// the details text.
void listAuditLog(const Database& db, const httplib::Request& req,
                  httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;
    const ListParams params = listParams(req);

    bool hasUser = false;
    long long userId = 0;
    if (!optionalIdParam(req, "userId", hasUser, userId)) {
        sendError(res, 400, "userId must be a positive number.");
        return;
    }
    const std::string entityType = trim(req.get_param_value("entityType"));
    const std::string action = trim(req.get_param_value("action"));
    const std::string from = trim(req.get_param_value("from"));
    const std::string to = trim(req.get_param_value("to"));
    if (!from.empty() && !isValidDate(from)) {
        sendError(res, 400, "From date must be a valid date (YYYY-MM-DD).");
        return;
    }
    if (!to.empty() && !isValidDate(to)) {
        sendError(res, 400, "To date must be a valid date (YYYY-MM-DD).");
        return;
    }
    if (!from.empty() && !to.empty() && from > to) {
        sendError(res, 400, "From date cannot be after to date.");
        return;
    }

    const std::string fromSql =
        "FROM dbo.AuditLog a "
        "JOIN dbo.Users u ON u.Id = a.UserId "
        "LEFT JOIN dbo.Teachers t ON t.Id = u.TeacherId "
        "LEFT JOIN dbo.Students st ON st.Id = u.StudentId ";
    std::string where = "WHERE 1 = 1 ";
    std::vector<std::string> parameters;
    if (hasUser) {
        where += "AND a.UserId = CAST(? AS INT) ";
        parameters.push_back(std::to_string(userId));
    }
    if (!entityType.empty()) {
        where += "AND LOWER(a.EntityType) = LOWER(?) ";
        parameters.push_back(entityType);
    }
    if (!action.empty()) {
        where += "AND LOWER(a.Action) = LOWER(?) ";
        parameters.push_back(action);
    }
    if (!from.empty()) {
        where +=
            "AND a.CreatedAtUtc >= DATEADD(HOUR, -5, "
            "CAST(? AS DATETIME2)) ";
        parameters.push_back(from);
    }
    if (!to.empty()) {
        where +=
            "AND a.CreatedAtUtc < DATEADD(HOUR, -5, "
            "DATEADD(DAY, 1, CAST(? AS DATETIME2))) ";
        parameters.push_back(to);
    }
    if (!params.search.empty()) {
        where +=
            "AND (u.LoginId LIKE ? ESCAPE '\\' "
            "OR t.FullName LIKE ? ESCAPE '\\' "
            "OR st.FullName LIKE ? ESCAPE '\\' "
            "OR a.Action LIKE ? ESCAPE '\\' "
            "OR a.EntityType LIKE ? ESCAPE '\\' "
            "OR a.DetailsJson LIKE ? ESCAPE '\\') ";
        parameters.insert(parameters.end(), 6, likePattern(params.search));
    }

    long long total = 0;
    if (!runCount(db, res, "Audit log count",
                  "SELECT COUNT(*) AS Total " + fromSql + where,
                  parameters, total)) {
        return;
    }
    std::vector<std::string> pageParameters = parameters;
    pageParameters.push_back(std::to_string(params.offset()));
    pageParameters.push_back(std::to_string(params.pageSize));
    std::vector<DbRow> rows;
    if (!runQuery(
            db, res, "Audit log list",
            "SELECT a.Id AS Id, a.UserId AS UserId, "
            "u.LoginId AS LoginId, u.Role AS Role, "
            "COALESCE(t.FullName, st.FullName, "
            "CASE WHEN u.Role = 'Admin' THEN 'Administrator' "
            "ELSE u.LoginId END) AS DisplayName, "
            "a.Action AS Action, a.EntityType AS EntityType, "
            "a.EntityId AS EntityId, a.DetailsJson AS DetailsJson, "
            "CONVERT(VARCHAR(19), a.CreatedAtUtc, 126) + 'Z' "
            "AS CreatedAtUtc, "
            "CONVERT(VARCHAR(19), DATEADD(HOUR, 5, a.CreatedAtUtc), "
            "126) + '+05:00' AS CreatedAtPkt " +
                fromSql + where +
                "ORDER BY a.CreatedAtUtc DESC, a.Id DESC "
                "OFFSET CAST(? AS INT) ROWS "
                "FETCH NEXT CAST(? AS INT) ROWS ONLY",
            pageParameters, rows)) {
        return;
    }
    json items = json::array();
    for (const DbRow& row : rows) {
        json details = nullptr;
        json detailsText = nullptr;
        if (!row.at("DetailsJson").isNull) {
            detailsText = row.at("DetailsJson").value;
            try {
                json parsed = json::parse(row.at("DetailsJson").value);
                if (parsed.is_object() || parsed.is_array()) {
                    details = parsed;
                }
            } catch (...) {
                details = nullptr;  // detailsText still carries it
            }
        }
        items.push_back(
            {{"id", row.at("Id").asInt()},
             {"userId", row.at("UserId").asInt()},
             {"loginId", row.at("LoginId").value},
             {"role", row.at("Role").value},
             {"displayName", row.at("DisplayName").value},
             {"action", row.at("Action").value},
             {"entityType", row.at("EntityType").value},
             {"entityId", intOrNull(row.at("EntityId"))},
             {"details", details},
             {"detailsText", detailsText},
             {"createdAtUtc", row.at("CreatedAtUtc").value},
             {"createdAtPkt", row.at("CreatedAtPkt").value}});
    }
    sendList(res, items, total, params);
}

}  // namespace

void registerAdminExtraRoutes(httplib::Server& server, const Database& db,
                               const Config& config) {
    // The uploads folder is copied into the file handlers so the
    // routes never depend on the Config object's lifetime, and
    // created now so the first upload does not depend on it
    // existing (the upload handler also creates it).
    const std::string uploadsPath = config.uploadsPath;
    std::error_code ec;
    std::filesystem::create_directories(
        std::filesystem::path(uploadsPath.empty() ? "uploads" : uploadsPath),
        ec);
    if (ec) {
        std::cerr << "WARNING: uploads folder could not be created: "
                  << uploadsPath << " (" << ec.message() << ")\n";
    }

    // NOTE: main.cpp registers these routes BEFORE the main admin
    // admin routes, so GET /students/promote-candidates is not
    // captured by GET /students/{id}. Within this file,
    // /fees/unpaid is likewise registered before /fees/{id}.

    // ---- Fees ------------------------------------------------------
    server.Get("/api/admin/fees",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listFees(db, req, res, /*unpaidOnly=*/false);
               });
    server.Post("/api/admin/fees",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createFee(db, req, res);
                });
    server.Get("/api/admin/fees/unpaid",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listFees(db, req, res, /*unpaidOnly=*/true);
               });
    server.Get(R"(/api/admin/fees/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   getFee(db, req, res);
               });
    server.Put(R"(/api/admin/fees/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   updateFee(db, req, res);
               });
    server.Delete(R"(/api/admin/fees/([^/]+))",
                  [&db](const httplib::Request& req,
                        httplib::Response& res) {
                      deleteFee(db, req, res);
                  });
    server.Post(R"(/api/admin/fees/([^/]+)/payments)",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createPayment(db, req, res);
                });

    // ---- Timetable ---------------------------------------------------
    server.Get(R"(/api/admin/timetable/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   getAdminTimetable(db, req, res);
               });
    server.Put(R"(/api/admin/timetable/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   saveAdminTimetable(db, req, res);
               });
    server.Post(R"(/api/admin/timetable/([^/]+)/file)",
                [&db, uploadsPath](const httplib::Request& req,
                                   httplib::Response& res) {
                    uploadTimetableFile(db, uploadsPath, req, res);
                });
    server.Get(R"(/api/admin/timetable/([^/]+)/file)",
               [&db, uploadsPath](const httplib::Request& req,
                                  httplib::Response& res) {
                   downloadTimetableFile(db, uploadsPath, req, res);
               });
    server.Delete(R"(/api/admin/timetable/([^/]+)/file)",
                  [&db, uploadsPath](const httplib::Request& req,
                                     httplib::Response& res) {
                      deleteTimetableFile(db, uploadsPath, req, res);
                  });

    // ---- Holidays ----------------------------------------------------
    server.Get("/api/admin/holidays",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listAdminHolidays(db, req, res);
               });
    server.Post("/api/admin/holidays",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createAdminHoliday(db, req, res);
                });
    server.Delete(R"(/api/admin/holidays/([^/]+))",
                  [&db](const httplib::Request& req,
                        httplib::Response& res) {
                      deleteAdminHoliday(db, req, res);
                  });

    // ---- Announcements ------------------------------------------------
    server.Get("/api/admin/announcements",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listAdminAnnouncements(db, req, res);
               });
    server.Post("/api/admin/announcements",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createAdminAnnouncement(db, req, res);
                });
    server.Delete(R"(/api/admin/announcements/([^/]+))",
                  [&db](const httplib::Request& req,
                        httplib::Response& res) {
                      deleteAdminAnnouncement(db, req, res);
                  });

    // ---- Import / promote ----------------------------------------------
    server.Post("/api/admin/students/import",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    importStudents(db, req, res);
                });
    server.Get("/api/admin/students/promote-candidates",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   promoteCandidates(db, req, res);
               });
    server.Post("/api/admin/students/promote",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    promoteStudents(db, req, res);
                });

    // ---- Reports -------------------------------------------------------
    server.Get("/api/admin/reports/meta",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   reportsMeta(db, req, res);
               });
    server.Get("/api/admin/reports/attendance",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   attendanceReport(db, req, res);
               });
    server.Get("/api/admin/reports/fees",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   feesReport(db, req, res);
               });
    server.Get("/api/admin/reports/results",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   resultsReport(db, req, res);
               });

    // ---- Audit log ------------------------------------------------------
    server.Get("/api/admin/audit-log",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listAuditLog(db, req, res);
               });
}
