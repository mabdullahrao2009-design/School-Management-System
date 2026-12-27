// Student routes: home, published result, timetable (+ PDF
// download), attendance calendar, announcements, homework and fees.
// (Contract and decisions in routes/StudentRoutes.h; shared helpers
// reused from AdminCommon.h, same patterns as the teacher routes.)
//
// Rules followed by every handler below:
//   - guardStudent first: Student role, Cache-Control: no-store, the
//     student identity comes only from the session
//     (CurrentUser.studentId) and the student record must be active.
//     A studentId in the query string is never read.
//   - Every query is filtered by that session student id or by the
//     class of the student's active enrollment, and all SQL is
//     parameterized; user input is only ever a ? parameter.
//   - Read-only portal: no writes, so no CSRF header and no audit log.

#include "routes/StudentRoutes.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "AdminCommon.h"

namespace {

using namespace admin;

// ==================================================================
// Student context: profile + own class from the active enrollment
// ==================================================================

struct StudentContext {
    long long studentId = 0;
    std::string fullName;
    std::string fatherName;
    std::string registrationNumber;
    bool hasClass = false;  // active enrollment in an active class
    long long classId = 0;
    std::string className;
    std::string sectionName;
    std::string classLabel;  // e.g. "8-A"
    long long rollNumber = 0;
    std::string academicYear;
};

// Loads the session student's profile and own class. Sends the error
// itself: 403 when the account is not linked to a student record,
// the record is missing, or the student is inactive. No active
// enrollment is NOT an error (hasClass stays false; see the header).
bool loadStudentContext(const Database& db, httplib::Response& res,
                        const CurrentUser& user, StudentContext& ctx) {
    if (user.studentId <= 0) {
        sendError(res, 403,
                  "This account is not linked to a student record. "
                  "Please contact the school office.");
        return false;
    }
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Student context",
                  "SELECT s.Id AS Id, s.FullName AS FullName, "
                  "s.FatherName AS FatherName, "
                  "s.RegistrationNumber AS RegistrationNumber, "
                  "s.IsActive AS IsActive, "
                  "c.Id AS ClassId, c.Name AS ClassName, "
                  "sec.Name AS SectionName, "
                  "CASE WHEN c.Id IS NULL THEN NULL "
                  "ELSE c.Name + '-' + sec.Name END AS ClassLabel, "
                  "e.RollNumber AS RollNumber, "
                  "c.AcademicYear AS AcademicYear "
                  "FROM dbo.Students s "
                  "LEFT JOIN dbo.Enrollments e ON e.StudentId = s.Id "
                  "  AND e.Status = 'Active' "
                  "LEFT JOIN dbo.Classes c ON c.Id = e.ClassId "
                  "  AND c.IsActive = 1 "
                  "LEFT JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                  "WHERE s.Id = CAST(? AS INT)",
                  {std::to_string(user.studentId)}, rows)) {
        return false;
    }
    if (rows.empty()) {
        sendError(res, 403,
                  "This account is not linked to a student record. "
                  "Please contact the school office.");
        return false;
    }
    const DbRow& row = rows[0];
    if (!row.at("IsActive").asBool(false)) {
        sendError(res, 403,
                  "Your student record is not active. "
                  "Please contact the school office.");
        return false;
    }
    ctx.studentId = row.at("Id").asInt();
    ctx.fullName = row.at("FullName").value;
    ctx.fatherName = row.at("FatherName").value;
    ctx.registrationNumber = row.at("RegistrationNumber").value;
    ctx.hasClass = !row.at("ClassId").isNull;
    if (ctx.hasClass) {
        ctx.classId = row.at("ClassId").asInt();
        ctx.className = row.at("ClassName").value;
        ctx.sectionName = row.at("SectionName").value;
        ctx.classLabel = row.at("ClassLabel").value;
        ctx.rollNumber = row.at("RollNumber").asInt();
        ctx.academicYear = row.at("AcademicYear").value;
    }
    return true;
}

// Every student route starts here. All routes are GET (read-only),
// so there is no CSRF check; requireRole still blocks a student who
// has not changed their temporary password yet.
bool guardStudent(const Database& db, const httplib::Request& req,
                  httplib::Response& res, CurrentUser& user,
                  StudentContext& ctx) {
    noStore(res);
    if (!requireRole(db, req, res, user, {"Student"})) return false;
    return loadStudentContext(db, res, user, ctx);
}

// ==================================================================
// Small helpers: numbers, dates, labels
// ==================================================================

// DECIMAL columns come back as text; the API returns JSON numbers
// rounded to 2 decimals (marks are DECIMAL(8,2), money (12,2)).
double round2(double value) { return std::round(value * 100.0) / 100.0; }

double decimalValue(const DbValue& value) {
    if (value.isNull) return 0.0;
    return round2(std::strtod(value.value.c_str(), nullptr));
}

json decimalOrNull(const DbValue& value) {
    if (value.isNull) return json(nullptr);
    return json(decimalValue(value));
}

// Percentage rounded to 1 decimal, or JSON null when there is
// nothing to divide by (no marked days / no total marks).
json percentageOrNull(double numerator, double denominator) {
    if (denominator <= 0) return json(nullptr);
    return json(std::round(numerator / denominator * 1000.0) / 10.0);
}

int daysInMonth(int year, int month) {
    static const int kDays[] = {31, 28, 31, 30, 31, 30,
                                31, 31, 30, 31, 30, 31};
    int days = kDays[month - 1];
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    if (month == 2 && leap) days = 29;
    return days;
}

// Day of week, 0 = Sunday .. 6 = Saturday. Days-from-civil integer
// arithmetic (Howard Hinnant), so no timezone can shift the result.
int weekdayOf(int year, int month, int day) {
    year -= month <= 2 ? 1 : 0;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const int yearOfEra = year - era * 400;                    // [0, 399]
    const int dayOfYear =
        (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int dayOfEra =
        yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    const long long days =
        static_cast<long long>(era) * 146097 + dayOfEra - 719468;
    // 1970-01-01 was a Thursday (= 4 when Sunday is 0).
    long long weekday = (days + 4) % 7;
    if (weekday < 0) weekday += 7;
    return static_cast<int>(weekday);
}

bool isWeekendDay(int year, int month, int day) {
    const int weekday = weekdayOf(year, month, day);
    return weekday == 0 || weekday == 6;  // Sunday / Saturday
}

std::string dateText(int year, int month, int day) {
    char buffer[16] = {};
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d", year, month,
                  day);
    return buffer;
}

// First day of the month after (year, month), for "< next month"
// range filters that work for every month length.
std::string nextMonthText(int year, int month) {
    if (month == 12) return dateText(year + 1, 1, 1);
    return dateText(year, month + 1, 1);
}

std::string monthLabel(int year, int month) {
    static const char* kNames[] = {"January",   "February", "March",
                                   "April",     "May",      "June",
                                   "July",      "August",   "September",
                                   "October",   "November", "December"};
    return std::string(kNames[month - 1]) + " " + std::to_string(year);
}

// Optional ?year= / ?month= style parameter. Absent or empty means
// "not given" (present=false); anything that is not plain digits is
// invalid (returns false, caller sends 400).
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

// ==================================================================
// Shared loaders: class subjects, holidays, fee status
// ==================================================================

// Active subjects linked to the class, alphabetical. An empty array
// when the student has no class.
bool loadClassSubjects(const Database& db, httplib::Response& res,
                       const StudentContext& ctx, json& subjects) {
    subjects = json::array();
    if (!ctx.hasClass) return true;
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Student class subjects",
                  "SELECT sub.Id AS Id, sub.Name AS Name, "
                  
                  "FROM dbo.ClassSubjects cs "
                  "JOIN dbo.Subjects sub ON sub.Id = cs.SubjectId "
                  "  AND sub.IsActive = 1 "
                  "WHERE cs.ClassId = CAST(? AS INT) "
                  "ORDER BY sub.Name",
                  {std::to_string(ctx.classId)}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        subjects.push_back({{"id", row.at("Id").asInt()},
                            {"name", row.at("Name").value},
});
    }
    return true;
}

// Holidays in [firstDate, nextDate): school-wide plus own class,
// as date -> title. A class holiday's title wins over a school-wide
// one on the same date (ordered last, so it overwrites the map).
bool loadHolidays(const Database& db, httplib::Response& res,
                  const StudentContext& ctx, const std::string& firstDate,
                  const std::string& nextDate,
                  std::map<std::string, std::string>& holidays) {
    holidays.clear();
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Student holidays",
                  "SELECT CONVERT(VARCHAR(10), h.HolidayDate, 23) "
                  "AS HolidayDate, h.Title AS Title "
                  "FROM dbo.Holidays h "
                  "WHERE h.HolidayDate >= CAST(? AS DATE) "
                  "AND h.HolidayDate < CAST(? AS DATE) "
                  "AND (h.ClassId IS NULL OR h.ClassId = CAST(? AS INT)) "
                  "ORDER BY CASE WHEN h.ClassId IS NULL THEN 0 ELSE 1 END",
                  {firstDate, nextDate, std::to_string(ctx.classId)},
                  rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        holidays[row.at("HolidayDate").value] = row.at("Title").value;
    }
    return true;
}

// Working days of a month: Mon-Fri days minus weekday holidays.
// Also counts those weekday holidays for the attendance totals.
void monthWorkingDays(int year, int month,
                      const std::map<std::string, std::string>& holidays,
                      long long& workingDays, long long& weekdayHolidays) {
    workingDays = 0;
    weekdayHolidays = 0;
    const int totalDays = daysInMonth(year, month);
    for (int day = 1; day <= totalDays; ++day) {
        if (isWeekendDay(year, month, day)) continue;
        if (holidays.count(dateText(year, month, day)) > 0) {
            ++weekdayHolidays;
        } else {
            ++workingDays;
        }
    }
}

// Fee status is calculated from payments, never stored. An amount of
// 0 counts as Paid; overpayment also ends as Paid with remaining 0.
struct FeeCalc {
    double amount = 0.0;
    double paid = 0.0;
    double remaining = 0.0;
    std::string status = "Unpaid";
};

FeeCalc calcFee(const DbRow& row) {
    FeeCalc fee;
    fee.amount = decimalValue(row.at("Amount"));
    fee.paid = decimalValue(row.at("PaidAmount"));
    fee.remaining = fee.amount > fee.paid ? round2(fee.amount - fee.paid)
                                          : 0.0;
    if (fee.amount <= 0 || fee.paid >= fee.amount) {
        fee.status = "Paid";
    } else if (fee.paid > 0) {
        fee.status = "Partially Paid";
    } else {
        fee.status = "Unpaid";
    }
    return fee;
}

// SELECT fragment shared by home/fees: one fee row with the total
// paid so far. The caller adds WHERE / ORDER BY.
const char* kFeeSelect =
    "SELECT f.Id AS Id, f.FeeMonth AS FeeMonth, f.FeeYear AS FeeYear, "
    "f.Amount AS Amount, "
    "CONVERT(VARCHAR(10), f.DueDate, 23) AS DueDate, "
    "COALESCE((SELECT SUM(p.AmountPaid) FROM dbo.Payments p "
    "          WHERE p.FeeId = f.Id), 0) AS PaidAmount "
    "FROM dbo.Fees f ";

// Profile object for home (full) - class fields are null when the
// student has no active enrollment.
json studentProfileJson(const StudentContext& ctx) {
    json student = {{"id", ctx.studentId},
                    {"fullName", ctx.fullName},
                    {"fatherName", ctx.fatherName},
                    {"registrationNumber", ctx.registrationNumber}};
    if (ctx.hasClass) {
        student["classId"] = ctx.classId;
        student["className"] = ctx.className;
        student["sectionName"] = ctx.sectionName;
        student["classLabel"] = ctx.classLabel;
        student["rollNumber"] = ctx.rollNumber;
        student["academicYear"] = ctx.academicYear;
    } else {
        student["classId"] = nullptr;
        student["className"] = nullptr;
        student["sectionName"] = nullptr;
        student["classLabel"] = nullptr;
        student["rollNumber"] = nullptr;
        student["academicYear"] = nullptr;
    }
    return student;
}

// ==================================================================
// GET /api/student/home
// ==================================================================

void studentHome(const Database& db, const httplib::Request& req,
                 httplib::Response& res) {
    CurrentUser user;
    StudentContext ctx;
    if (!guardStudent(db, req, res, user, ctx)) return;

    const std::string today = todayPkt();
    const int year = std::stoi(today.substr(0, 4));
    const int month = std::stoi(today.substr(5, 2));
    const std::string firstDate = dateText(year, month, 1);
    const std::string nextDate = nextMonthText(year, month);

    // Current-month attendance counts for this student only.
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Student home attendance",
                  "SELECT "
                  "COALESCE(SUM(CASE WHEN Status = 'P' THEN 1 ELSE 0 END), "
                  "0) AS PresentDays, "
                  "COALESCE(SUM(CASE WHEN Status = 'A' THEN 1 ELSE 0 END), "
                  "0) AS AbsentDays "
                  "FROM dbo.Attendance "
                  "WHERE StudentId = CAST(? AS INT) "
                  "AND AttendanceDate >= CAST(? AS DATE) "
                  "AND AttendanceDate < CAST(? AS DATE)",
                  {std::to_string(ctx.studentId), firstDate, nextDate},
                  rows)) {
        return;
    }
    const long long presentDays =
        rows.empty() ? 0 : rows[0].at("PresentDays").asInt();
    const long long absentDays =
        rows.empty() ? 0 : rows[0].at("AbsentDays").asInt();
    const long long markedDays = presentDays + absentDays;

    std::map<std::string, std::string> holidays;
    if (!loadHolidays(db, res, ctx, firstDate, nextDate, holidays)) return;
    long long workingDays = 0;
    long long weekdayHolidays = 0;
    monthWorkingDays(year, month, holidays, workingDays, weekdayHolidays);

    json subjects;
    if (!loadClassSubjects(db, res, ctx, subjects)) return;

    // Upcoming quizzes of the own class: today .. today+14 days.
    json upcomingQuizzes = json::array();
    if (ctx.hasClass) {
        if (!runQuery(db, res, "Student home quizzes",
                      "SELECT q.Id AS Id, sub.Name AS SubjectName, "
                      "CONVERT(VARCHAR(10), q.QuizDate, 23) AS QuizDate, "
                      "q.Topic AS Topic, q.TotalMarks AS TotalMarks "
                      "FROM dbo.Quizzes q "
                      "JOIN dbo.Subjects sub ON sub.Id = q.SubjectId "
                      "WHERE q.ClassId = CAST(? AS INT) "
                      "AND q.QuizDate >= CAST(? AS DATE) "
                      "AND q.QuizDate <= DATEADD(DAY, 14, CAST(? AS DATE)) "
                      "ORDER BY q.QuizDate, q.Id",
                      {std::to_string(ctx.classId), today, today}, rows)) {
            return;
        }
        for (const DbRow& row : rows) {
            upcomingQuizzes.push_back(
                {{"id", row.at("Id").asInt()},
                 {"subjectName", row.at("SubjectName").value},
                 {"quizDate", row.at("QuizDate").value},
                 {"topic", row.at("Topic").value},
                 {"totalMarks", decimalValue(row.at("TotalMarks"))}});
        }
    }

    // Latest fee period (simply FeeYear/FeeMonth descending).
    json fee;
    if (!runQuery(db, res, "Student home fee",
                  std::string(kFeeSelect) +
                      "WHERE f.StudentId = CAST(? AS INT) "
                      "ORDER BY f.FeeYear DESC, f.FeeMonth DESC, f.Id DESC "
                      "OFFSET 0 ROWS FETCH NEXT 1 ROWS ONLY",
                  {std::to_string(ctx.studentId)}, rows)) {
        return;
    }
    if (rows.empty()) {
        fee = {{"status", "No Fee Record"},
               {"feeId", nullptr},
               {"feeMonth", nullptr},
               {"feeYear", nullptr},
               {"monthLabel", nullptr},
               {"amount", 0.0},
               {"paid", 0.0},
               {"remaining", 0.0},
               {"dueDate", nullptr}};
    } else {
        const DbRow& row = rows[0];
        const FeeCalc calc = calcFee(row);
        const long long feeMonth = row.at("FeeMonth").asInt();
        const long long feeYear = row.at("FeeYear").asInt();
        fee = {{"status", calc.status},
               {"feeId", row.at("Id").asInt()},
               {"feeMonth", feeMonth},
               {"feeYear", feeYear},
               {"monthLabel", monthLabel(static_cast<int>(feeYear),
                                         static_cast<int>(feeMonth))},
               {"amount", calc.amount},
               {"paid", calc.paid},
               {"remaining", calc.remaining},
               {"dueDate", row.at("DueDate").value}};
    }

    // Latest exam term with a published result for this student.
    json latestPublishedTerm = nullptr;
    if (!runQuery(db, res, "Student home published term",
                  "SELECT TOP 1 ExamTerm AS Name FROM dbo.Results "
                  "WHERE StudentId = CAST(? AS INT) "
                  "AND IsPublished = 1 "
                  "ORDER BY PublishedAtUtc DESC, Id DESC",
                  {std::to_string(ctx.studentId)}, rows)) {
        return;
    }
    if (!rows.empty()) {
        latestPublishedTerm = {{"name", rows[0].at("Name").value}};
    }

    sendJson(res, 200,
             {{"student", studentProfileJson(ctx)},
              {"attendance",
               {{"year", year},
                {"month", month},
                {"presentDays", presentDays},
                {"absentDays", absentDays},
                {"markedDays", markedDays},
                {"workingDaysInMonth", workingDays},
                {"percentage", percentageOrNull(
                                   static_cast<double>(presentDays),
                                   static_cast<double>(markedDays))}}},
              {"subjects", subjects},
              {"subjectCount", static_cast<long long>(subjects.size())},
              {"upcomingQuizzes", upcomingQuizzes},
              {"fee", fee},
              {"resultAvailable", !latestPublishedTerm.is_null()},
              {"latestPublishedTerm", latestPublishedTerm}});
}

// ==================================================================
// GET /api/student/result?examTerm=Mid Term
// ==================================================================

// Grade from the rounded percentage (see header). Null when there is
// no percentage (nothing published).
json gradeFor(const json& percentage) {
    if (percentage.is_null()) return json(nullptr);
    const double value = percentage.get<double>();
    if (value >= 90) return json("A+");
    if (value >= 80) return json("A");
    if (value >= 70) return json("B");
    if (value >= 60) return json("C");
    if (value >= 50) return json("D");
    return json("F");
}

void studentResult(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    StudentContext ctx;
    if (!guardStudent(db, req, res, user, ctx)) return;

    // Exam terms are a fixed list stored as text in Results.ExamTerm.
    const std::vector<std::string> termNames = {"Mid Term", "Final Term"};
    const std::string requestedTerm = trim(req.get_param_value("examTerm"));
    if (!requestedTerm.empty() &&
        requestedTerm != termNames[0] && requestedTerm != termNames[1]) {
        sendError(res, 404, "Exam term not found.");
        return;
    }
    json terms = json::array();
    for (const std::string& name : termNames) {
        terms.push_back({{"name", name}});
    }

    // Pick the term and academic year: the requested term (its
    // latest published year for this student), else the latest
    // published term, else Mid Term of the current class year.
    std::string selectedExamTerm = requestedTerm;
    std::string selectedAcademicYear = ctx.academicYear;
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Student result default term",
                  "SELECT TOP 1 ExamTerm AS Name, "
                  "AcademicYear AS AcademicYear FROM dbo.Results "
                  "WHERE StudentId = CAST(? AS INT) "
                  "AND IsPublished = 1 "
                  "AND (? = '' OR ExamTerm = ?) "
                  "ORDER BY PublishedAtUtc DESC, Id DESC",
                  {std::to_string(ctx.studentId), requestedTerm,
                   requestedTerm},
                  rows)) {
        return;
    }
    if (!rows.empty()) {
        if (selectedExamTerm.empty()) {
            selectedExamTerm = rows[0].at("Name").value;
        }
        selectedAcademicYear = rows[0].at("AcademicYear").value;
    }
    if (selectedExamTerm.empty()) selectedExamTerm = termNames[0];
    const json term = {{"name", selectedExamTerm},
                       {"academicYear", selectedAcademicYear}};

    // Published rows only - unpublished marks never leave the server.
    json subjects = json::array();
    double totalMarks = 0.0;
    double obtainedMarks = 0.0;
    double quizMarks = 0.0;
    {
        if (!runQuery(db, res, "Student result subjects",
                      "SELECT sub.Id AS SubjectId, sub.Name AS SubjectName, "
                      
                      "r.TotalMarks AS TotalMarks, "
                      "r.ObtainedMarks AS ObtainedMarks, "
                      "r.QuizMarks AS QuizMarks "
                      "FROM dbo.Results r "
                      "JOIN dbo.Subjects sub ON sub.Id = r.SubjectId "
                      "WHERE r.StudentId = CAST(? AS INT) "
                      "AND r.ExamTerm = ? AND r.AcademicYear = ? "
                      "AND r.IsPublished = 1 "
                      "ORDER BY sub.Name",
                      {std::to_string(ctx.studentId), selectedExamTerm,
                       selectedAcademicYear},
                      rows)) {
            return;
        }
        for (const DbRow& row : rows) {
            const double subjectTotal = decimalValue(row.at("TotalMarks"));
            const double subjectObtained =
                decimalValue(row.at("ObtainedMarks"));
            totalMarks += subjectTotal;
            obtainedMarks += subjectObtained;
            if (!row.at("QuizMarks").isNull) {
                quizMarks += decimalValue(row.at("QuizMarks"));
            }
            subjects.push_back(
                {{"subjectId", row.at("SubjectId").asInt()},
                 {"subjectName", row.at("SubjectName").value},
                 {"totalMarks", subjectTotal},
                 {"obtainedMarks", subjectObtained},
                 {"quizMarks", decimalOrNull(row.at("QuizMarks"))}});
        }
    }

    // How many subjects the class has in total, so the page can
    // say when only some subjects are published so far.
    long long classSubjectCount = 0;
    if (ctx.hasClass &&
        !runCount(db, res, "Student result subject count",
                  "SELECT COUNT(*) AS Total FROM dbo.ClassSubjects cs "
                  "JOIN dbo.Subjects sub ON sub.Id = cs.SubjectId "
                  "  AND sub.IsActive = 1 "
                  "WHERE cs.ClassId = CAST(? AS INT)",
                  {std::to_string(ctx.classId)}, classSubjectCount)) {
        return;
    }

    const bool available = !subjects.empty();
    // Quiz marks are displayed separately and are NOT added into the
    // percentage: percentage = obtained / total only.
    const json percentage =
        available ? percentageOrNull(obtainedMarks, totalMarks)
                  : json(nullptr);

    json student = {{"fullName", ctx.fullName},
                    {"fatherName", ctx.fatherName},
                    {"registrationNumber", ctx.registrationNumber}};
    if (ctx.hasClass) {
        student["classLabel"] = ctx.classLabel;
        student["rollNumber"] = ctx.rollNumber;
    } else {
        student["classLabel"] = nullptr;
        student["rollNumber"] = nullptr;
    }

    sendJson(res, 200,
             {{"available", available},
              {"terms", terms},
              {"selectedExamTerm", selectedExamTerm},
              {"selectedAcademicYear", selectedAcademicYear},
              {"publishedSubjectCount",
               static_cast<long long>(subjects.size())},
              {"classSubjectCount", classSubjectCount},
              {"student", student},
              {"term", term},
              {"subjects", subjects},
              {"totals",
               {{"totalMarks", round2(totalMarks)},
                {"obtainedMarks", round2(obtainedMarks)},
                {"quizMarks", round2(quizMarks)}}},
              {"percentage", percentage},
              {"grade", gradeFor(percentage)}});
}

// ==================================================================
// GET /api/student/timetable and /api/student/timetable/file
// ==================================================================

struct OfficialFile {
    bool found = false;
    std::string originalFileName;
    std::string storedFileName;
    long long fileSizeBytes = 0;
};

// The one active official timetable PDF of the own class, if any.
bool loadOfficialFile(const Database& db, httplib::Response& res,
                      const StudentContext& ctx, OfficialFile& file) {
    file = OfficialFile{};
    if (!ctx.hasClass) return true;
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Student timetable file row",
                  "SELECT OriginalFileName AS OriginalFileName, "
                  "StoredFileName AS StoredFileName, "
                  "FileSizeBytes AS FileSizeBytes "
                  "FROM dbo.TimetableFiles "
                  "WHERE ClassId = CAST(? AS INT) AND IsActive = 1",
                  {std::to_string(ctx.classId)}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        file.found = true;
        file.originalFileName = rows[0].at("OriginalFileName").value;
        file.storedFileName = rows[0].at("StoredFileName").value;
        file.fileSizeBytes = rows[0].at("FileSizeBytes").asInt();
    }
    return true;
}

void studentTimetable(const Database& db, const httplib::Request& req,
                      httplib::Response& res) {
    CurrentUser user;
    StudentContext ctx;
    if (!guardStudent(db, req, res, user, ctx)) return;

    json entries = json::array();
    if (ctx.hasClass) {
        std::vector<DbRow> rows;
        if (!runQuery(db, res, "Student timetable entries",
                      "SELECT te.DayOfWeek AS DayOfWeek, "
                      "te.PeriodNumber AS PeriodNumber, "
                      "te.EntryType AS EntryType, "
                      "sub.Name AS SubjectName, "
                      "t.FullName AS TeacherName, "
                      "CONVERT(VARCHAR(5), te.StartTime, 108) AS StartTime, "
                      "CONVERT(VARCHAR(5), te.EndTime, 108) AS EndTime, "
                      "te.Room AS Room "
                      "FROM dbo.TimetableEntries te "
                      "LEFT JOIN dbo.Subjects sub ON sub.Id = te.SubjectId "
                      "LEFT JOIN dbo.Teachers t ON t.Id = te.TeacherId "
                      "WHERE te.ClassId = CAST(? AS INT) "
                      "AND te.Status = 'Published' "
                      "ORDER BY te.DayOfWeek, te.PeriodNumber",
                      {std::to_string(ctx.classId)}, rows)) {
            return;
        }
        for (const DbRow& row : rows) {
            entries.push_back(
                {{"dayOfWeek", row.at("DayOfWeek").asInt()},
                 {"periodNumber", row.at("PeriodNumber").asInt()},
                 {"entryType", row.at("EntryType").value},
                 {"subjectName", textOrNull(row.at("SubjectName"))},
                 {"teacherName", textOrNull(row.at("TeacherName"))},
                 {"startTime", row.at("StartTime").value},
                 {"endTime", row.at("EndTime").value},
                 {"room", textOrNull(row.at("Room"))}});
        }
    }

    OfficialFile file;
    if (!loadOfficialFile(db, res, ctx, file)) return;
    json officialFile = nullptr;
    if (file.found) {
        officialFile = {{"originalFileName", file.originalFileName},
                        {"downloadUrl", "/api/student/timetable/file"},
                        {"fileSizeBytes", file.fileSizeBytes}};
    }

    sendJson(res, 200,
             {{"classLabel",
               ctx.hasClass ? json(ctx.classLabel) : json(nullptr)},
              {"entries", entries},
              {"officialFile", officialFile}});
}

// The stored name comes from the database, but it is still checked
// before it touches the filesystem: it must be one plain file name,
// never a path. This blocks "../", absolute paths and drive tricks
// even if a bad row was inserted by hand.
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

// A safe name for the Content-Disposition header: letters, digits,
// dot, underscore and hyphen survive; everything else (quotes, line
// breaks, non-ASCII bytes) becomes "_". Always ends in .pdf.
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

void studentTimetableFile(const Database& db, const std::string& uploadsPath,
                          const httplib::Request& req,
                          httplib::Response& res) {
    CurrentUser user;
    StudentContext ctx;
    if (!guardStudent(db, req, res, user, ctx)) return;

    OfficialFile file;
    if (!loadOfficialFile(db, res, ctx, file)) return;
    if (!file.found) {
        sendError(res, 404,
                  "No official timetable file is available for your class.");
        return;
    }
    if (!isPlainFileName(file.storedFileName)) {
        std::cerr << "Timetable file row has an unsafe stored name for "
                     "class "
                  << ctx.classId << "\n";
        sendError(res, 500, "Server error. Please try again.");
        return;
    }

    // Join uploadsPath + stored name with exactly one separator. The
    // stored name has no separators of its own (checked above), so
    // the result can never escape the uploads folder.
    std::string folder = uploadsPath.empty() ? "uploads" : uploadsPath;
    const char last = folder.back();
    if (last != '/' && last != '\\') folder += '/';
    const std::string path = folder + file.storedFileName;

    std::ifstream input(path, std::ios::binary);
    if (!input) {
        sendError(res, 404,
                  "No official timetable file is available for your class.");
        return;
    }
    const std::string content{std::istreambuf_iterator<char>(input),
                              std::istreambuf_iterator<char>()};
    // Never serve a non-PDF under a PDF name: a stored file that does
    // not start with %PDF- is a server data problem (500), and its
    // bytes are not sent to the student.
    if (content.size() < 5 || content.compare(0, 5, "%PDF-") != 0) {
        std::cerr << "Stored timetable file is not a PDF for class "
                  << ctx.classId << "\n";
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

// ==================================================================
// GET /api/student/attendance?year=&month=
// ==================================================================

void studentAttendance(const Database& db, const httplib::Request& req,
                       httplib::Response& res) {
    CurrentUser user;
    StudentContext ctx;
    if (!guardStudent(db, req, res, user, ctx)) return;

    const std::string today = todayPkt();
    int year = std::stoi(today.substr(0, 4));
    int month = std::stoi(today.substr(5, 2));

    bool yearGiven = false;
    bool monthGiven = false;
    long long yearValue = 0;
    long long monthValue = 0;
    if (!optionalIntParam(req, "year", yearGiven, yearValue) ||
        (yearGiven && (yearValue < 2000 || yearValue > 2100))) {
        sendError(res, 400, "Year must be between 2000 and 2100.");
        return;
    }
    if (!optionalIntParam(req, "month", monthGiven, monthValue) ||
        (monthGiven && (monthValue < 1 || monthValue > 12))) {
        sendError(res, 400, "Month must be between 1 and 12.");
        return;
    }
    if (yearGiven) year = static_cast<int>(yearValue);
    if (monthGiven) month = static_cast<int>(monthValue);

    const std::string firstDate = dateText(year, month, 1);
    const std::string nextDate = nextMonthText(year, month);

    // Saved P/A marks of this student in the month, date -> status.
    std::map<std::string, std::string> marks;
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Student attendance marks",
                  "SELECT CONVERT(VARCHAR(10), AttendanceDate, 23) AS "
                  "AttendanceDate, Status AS Status "
                  "FROM dbo.Attendance "
                  "WHERE StudentId = CAST(? AS INT) "
                  "AND AttendanceDate >= CAST(? AS DATE) "
                  "AND AttendanceDate < CAST(? AS DATE)",
                  {std::to_string(ctx.studentId), firstDate, nextDate},
                  rows)) {
        return;
    }
    for (const DbRow& row : rows) {
        marks[row.at("AttendanceDate").value] = row.at("Status").value;
    }

    std::map<std::string, std::string> holidays;
    if (!loadHolidays(db, res, ctx, firstDate, nextDate, holidays)) return;

    long long workingDays = 0;
    long long weekdayHolidays = 0;
    monthWorkingDays(year, month, holidays, workingDays, weekdayHolidays);

    // Status precedence (see header): saved P/A first, then WEEKEND,
    // then H (also for future holidays), then FUTURE, else UNMARKED.
    json days = json::array();
    long long present = 0;
    long long absent = 0;
    const int totalDays = daysInMonth(year, month);
    for (int day = 1; day <= totalDays; ++day) {
        const std::string date = dateText(year, month, day);
        const auto mark = marks.find(date);
        const auto holiday = holidays.find(date);
        std::string status;
        std::string label;
        if (mark != marks.end() && (mark->second == "P" ||
                                    mark->second == "A")) {
            status = mark->second;
            label = status == "P" ? "Present" : "Absent";
            if (status == "P") {
                ++present;
            } else {
                ++absent;
            }
        } else if (isWeekendDay(year, month, day)) {
            status = "WEEKEND";
            label = "Weekend";
        } else if (holiday != holidays.end()) {
            status = "H";
            label = "Holiday";
        } else if (date > today) {
            status = "FUTURE";
            label = "Future";
        } else {
            status = "UNMARKED";
            label = "Not marked";
        }
        days.push_back(
            {{"date", date},
             {"day", day},
             {"status", status},
             {"label", label},
             {"holidayTitle", holiday == holidays.end()
                                  ? json(nullptr)
                                  : json(holiday->second)}});
    }
    const long long marked = present + absent;

    sendJson(res, 200,
             {{"year", year},
              {"month", month},
              {"today", today},
              {"days", days},
              {"totals",
               {{"present", present},
                {"absent", absent},
                {"holidays", weekdayHolidays},
                {"workingDays", workingDays},
                {"marked", marked},
                {"percentage", percentageOrNull(
                                   static_cast<double>(present),
                                   static_cast<double>(marked))}}}});
}

// ==================================================================
// GET /api/student/announcements
// ==================================================================

void studentAnnouncements(const Database& db, const httplib::Request& req,
                          httplib::Response& res) {
    CurrentUser user;
    StudentContext ctx;
    if (!guardStudent(db, req, res, user, ctx)) return;

    // Active only, enforced in SQL: an expired notice never reaches
    // the student. School-wide (ClassId NULL) plus the own class;
    // classId 0 (no enrollment) matches no class announcement.
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Student announcements",
                  "SELECT a.Id AS Id, a.ClassId AS ClassId, "
                  "CASE WHEN a.ClassId IS NULL THEN NULL "
                  "ELSE c.Name + '-' + sec.Name END AS ClassLabel, "
                  "a.Message AS Message, "
                  "COALESCE(t.FullName, s.FullName, "
                  "CASE WHEN u.Role = 'Admin' THEN 'Administrator' "
                  "ELSE u.LoginId END) AS AuthorName, "
                  "CONVERT(VARCHAR(19), a.CreatedAtUtc, 126) + 'Z' "
                  "AS CreatedAtUtc, "
                  "CONVERT(VARCHAR(19), a.ExpiresAtUtc, 126) + 'Z' "
                  "AS ExpiresAtUtc, "
                  "CASE WHEN (DATEDIFF(SECOND, SYSUTCDATETIME(), "
                  "a.ExpiresAtUtc) + 59) / 60 < 1 THEN 1 "
                  "ELSE (DATEDIFF(SECOND, SYSUTCDATETIME(), "
                  "a.ExpiresAtUtc) + 59) / 60 END AS TimeLeftMinutes "
                  "FROM dbo.Announcements a "
                  "JOIN dbo.Users u ON u.Id = a.AuthorUserId "
                  "LEFT JOIN dbo.Teachers t ON t.Id = u.TeacherId "
                  "LEFT JOIN dbo.Students s ON s.Id = u.StudentId "
                  "LEFT JOIN dbo.Classes c ON c.Id = a.ClassId "
                  "LEFT JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                  "WHERE a.ExpiresAtUtc > SYSUTCDATETIME() "
                  "AND (a.ClassId IS NULL OR a.ClassId = CAST(? AS INT)) "
                  "ORDER BY a.CreatedAtUtc DESC, a.Id DESC",
                  {std::to_string(ctx.classId)}, rows)) {
        return;
    }

    json announcements = json::array();
    for (const DbRow& row : rows) {
        const bool schoolWide = row.at("ClassId").isNull;
        announcements.push_back(
            {{"id", row.at("Id").asInt()},
             {"authorName", row.at("AuthorName").value},
             {"message", row.at("Message").value},
             {"scope", schoolWide ? "School-wide" : "Class"},
             {"classLabel", textOrNull(row.at("ClassLabel"))},
             {"createdAtUtc", row.at("CreatedAtUtc").value},
             {"expiresAtUtc", row.at("ExpiresAtUtc").value},
             {"timeLeftMinutes", row.at("TimeLeftMinutes").asInt()}});
    }
    sendJson(res, 200, {{"announcements", announcements}});
}

// ==================================================================
// GET /api/student/homework?date=&subjectId=
// ==================================================================

void studentHomework(const Database& db, const httplib::Request& req,
                     httplib::Response& res) {
    CurrentUser user;
    StudentContext ctx;
    if (!guardStudent(db, req, res, user, ctx)) return;

    // `date` filters the due date; empty means no filter.
    const std::string date = trim(req.get_param_value("date"));
    if (!date.empty() && !isValidDate(date)) {
        sendError(res, 400, "Date must be a valid date (YYYY-MM-DD).");
        return;
    }
    bool subjectGiven = false;
    long long subjectId = 0;
    if (!optionalIdParam(req, "subjectId", subjectGiven, subjectId)) {
        sendError(res, 400, "Subject must be a positive number.");
        return;
    }

    json subjects;
    if (!loadClassSubjects(db, res, ctx, subjects)) return;

    json homework = json::array();
    // No class, or a subject filter that is not linked to the own
    // class: an empty list, not an error (see header).
    bool subjectLinked = !subjectGiven;
    if (subjectGiven) {
        for (const json& subject : subjects) {
            if (subject["id"].get<long long>() == subjectId) {
                subjectLinked = true;
            }
        }
    }
    if (ctx.hasClass && subjectLinked) {
        // Only fixed SQL fragments are joined here; the filter values
        // themselves are always ? parameters.
        std::string sql =
            "SELECT h.Id AS Id, h.SubjectId AS SubjectId, "
            "sub.Name AS SubjectName, t.FullName AS TeacherName, "
            "h.Description AS Description, "
            "CONVERT(VARCHAR(10), h.AssignedDate, 23) AS AssignedDate, "
            "CONVERT(VARCHAR(10), h.DueDate, 23) AS DueDate "
            "FROM dbo.Homework h "
            "JOIN dbo.Subjects sub ON sub.Id = h.SubjectId "
            "JOIN dbo.Teachers t ON t.Id = h.TeacherId "
            "WHERE h.ClassId = CAST(? AS INT) ";
        std::vector<std::string> parameters{std::to_string(ctx.classId)};
        if (!date.empty()) {
            sql += "AND h.DueDate = CAST(? AS DATE) ";
            parameters.push_back(date);
        }
        if (subjectGiven) {
            sql += "AND h.SubjectId = CAST(? AS INT) ";
            parameters.push_back(std::to_string(subjectId));
        }
        sql += "ORDER BY h.DueDate ASC, h.Id ASC";

        std::vector<DbRow> rows;
        if (!runQuery(db, res, "Student homework", sql, parameters, rows)) {
            return;
        }
        const std::string today = todayPkt();
        for (const DbRow& row : rows) {
            const std::string dueDate = row.at("DueDate").value;
            homework.push_back(
                {{"id", row.at("Id").asInt()},
                 {"subjectId", row.at("SubjectId").asInt()},
                 {"subjectName", row.at("SubjectName").value},
                 {"teacherName", row.at("TeacherName").value},
                 {"description", row.at("Description").value},
                 {"assignedDate", row.at("AssignedDate").value},
                 {"dueDate", dueDate},
                 {"isOverdue", dueDate < today},
                 {"isUpcoming", dueDate >= today}});
        }
    }

    sendJson(res, 200, {{"homework", homework}, {"subjects", subjects}});
}

// ==================================================================
// GET /api/student/fees
// ==================================================================

void studentFees(const Database& db, const httplib::Request& req,
                 httplib::Response& res) {
    CurrentUser user;
    StudentContext ctx;
    if (!guardStudent(db, req, res, user, ctx)) return;

    std::vector<DbRow> feeRows;
    if (!runQuery(db, res, "Student fees",
                  std::string(kFeeSelect) +
                      "WHERE f.StudentId = CAST(? AS INT) "
                      "ORDER BY f.FeeYear DESC, f.FeeMonth DESC, f.Id DESC",
                  {std::to_string(ctx.studentId)}, feeRows)) {
        return;
    }

    // All payments of this student's fees in one query, grouped by
    // fee id below; chronological inside each fee.
    std::map<long long, json> paymentsByFee;
    std::vector<DbRow> paymentRows;
    if (!runQuery(db, res, "Student fee payments",
                  "SELECT p.Id AS Id, p.FeeId AS FeeId, "
                  "p.AmountPaid AS AmountPaid, "
                  "CONVERT(VARCHAR(10), p.PaidOn, 23) AS PaidOn, "
                  "p.Method AS Method, p.Note AS Note "
                  "FROM dbo.Payments p "
                  "JOIN dbo.Fees f ON f.Id = p.FeeId "
                  "WHERE f.StudentId = CAST(? AS INT) "
                  "ORDER BY p.FeeId, p.PaidOn, p.Id",
                  {std::to_string(ctx.studentId)}, paymentRows)) {
        return;
    }
    for (const DbRow& row : paymentRows) {
        const long long feeId = row.at("FeeId").asInt();
        if (paymentsByFee.count(feeId) == 0) {
            paymentsByFee[feeId] = json::array();
        }
        paymentsByFee[feeId].push_back(
            {{"id", row.at("Id").asInt()},
             {"amountPaid", decimalValue(row.at("AmountPaid"))},
             {"paidOn", row.at("PaidOn").value},
             {"method", textOrNull(row.at("Method"))},
             {"note", textOrNull(row.at("Note"))}});
    }

    json fees = json::array();
    for (const DbRow& row : feeRows) {
        const FeeCalc calc = calcFee(row);
        const long long feeId = row.at("Id").asInt();
        const long long feeMonth = row.at("FeeMonth").asInt();
        const long long feeYear = row.at("FeeYear").asInt();
        const auto payments = paymentsByFee.find(feeId);
        fees.push_back(
            {{"id", feeId},
             {"feeMonth", feeMonth},
             {"feeYear", feeYear},
             {"monthLabel", monthLabel(static_cast<int>(feeYear),
                                       static_cast<int>(feeMonth))},
             {"amount", calc.amount},
             {"paid", calc.paid},
             {"remaining", calc.remaining},
             {"status", calc.status},
             {"dueDate", row.at("DueDate").value},
             {"payments", payments == paymentsByFee.end()
                              ? json::array()
                              : payments->second}});
    }
    sendJson(res, 200, {{"fees", fees}});
}

}  // namespace

void registerStudentRoutes(httplib::Server& server, const Database& db,
                           const Config& config) {
    // The uploads folder is copied into the download handler so the
    // route never depends on the Config object's lifetime.
    const std::string uploadsPath = config.uploadsPath;

    server.Get("/api/student/home",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   studentHome(db, req, res);
               });
    server.Get("/api/student/result",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   studentResult(db, req, res);
               });
    server.Get("/api/student/timetable",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   studentTimetable(db, req, res);
               });
    server.Get("/api/student/timetable/file",
               [&db, uploadsPath](const httplib::Request& req,
                                  httplib::Response& res) {
                   studentTimetableFile(db, uploadsPath, req, res);
               });
    server.Get("/api/student/attendance",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   studentAttendance(db, req, res);
               });
    server.Get("/api/student/announcements",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   studentAnnouncements(db, req, res);
               });
    server.Get("/api/student/homework",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   studentHomework(db, req, res);
               });
    server.Get("/api/student/fees",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   studentFees(db, req, res);
               });
}
