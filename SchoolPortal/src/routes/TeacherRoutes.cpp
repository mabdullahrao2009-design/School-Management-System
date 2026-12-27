// Teacher routes (home, attendance): teacher home, assigned classes, attendance,
// holidays and class student lists. (Contract in routes/TeacherRoutes.h;
// shared helpers reused from AdminCommon.h.)
//
// Rules followed by every handler below:
//   - guardTeacher first: Teacher role always, CSRF header on writes,
//     Cache-Control: no-store, and the teacher identity comes only
//     from the session (CurrentUser.teacherId), never from the request.
//   - All SQL is parameterized; user input is only ever a ? parameter.
//   - Attendance is saved as one SQL batch inside BEGIN TRANSACTION /
//     COMMIT (SET XACT_ABORT ON rolls the whole sheet back if any row
//     fails), because each Database call opens a new connection.
//   - Attendance saves and holiday create/delete write an AuditLog row.

#include "routes/TeacherRoutes.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "AdminCommon.h"

namespace {

using namespace admin;

// ==================================================================
// Guard and date helpers
// ==================================================================

// Every teacher route starts here. Mirrors guardAdmin, plus: a Teacher
// login that is not linked to a teacher record cannot do anything.
bool guardTeacher(const Database& db, const httplib::Request& req,
                  httplib::Response& res, CurrentUser& user,
                  bool needsCsrf) {
    noStore(res);
    if (!requireRole(db, req, res, user, {"Teacher"})) return false;
    if (needsCsrf && !requireCsrf(req, res, user)) return false;
    if (user.teacherId <= 0) {
        sendError(res, 403,
                  "This account is not linked to a teacher record. "
                  "Please contact the school office.");
        return false;
    }
    return true;
}

// Day of week for a valid YYYY-MM-DD date, 0 = Sunday .. 6 = Saturday.
// Uses the days-from-civil algorithm (Howard Hinnant): it counts days
// since 1970-01-01 (a Thursday) with pure integer arithmetic, so no
// timezone or locale can shift the result.
int weekdayOf(const std::string& date) {
    int year = std::stoi(date.substr(0, 4));
    const int month = std::stoi(date.substr(5, 2));
    const int day = std::stoi(date.substr(8, 2));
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

bool isWeekendDate(const std::string& date) {
    const int weekday = weekdayOf(date);
    return weekday == 0 || weekday == 6;  // Sunday / Saturday
}

// ==================================================================
// Assigned classes (shared by home, classes and holidays)
// ==================================================================

struct AssignedClass {
    long long id = 0;
    std::string label;         // e.g. "8-A"
    std::string name;          // e.g. "8"
    std::string section;       // e.g. "A"
    std::string academicYear;  // e.g. "2026-27"
    bool isClassTeacher = false;
    std::vector<std::string> subjects;  // distinct, alphabetical
    long long studentCount = 0;         // active enrollments
};

// One row per assignment (a teacher can teach several subjects in the
// same class); rows are grouped into distinct classes here in C++.
// Only active classes and an active teacher record count.
bool loadAssignedClasses(const Database& db, httplib::Response& res,
                         long long teacherId,
                         std::vector<AssignedClass>& classes) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher assigned classes",
                  "SELECT c.Id AS Id, c.Name AS Name, sec.Name AS Section, "
                  "c.Name + '-' + sec.Name AS Label, "
                  "c.AcademicYear AS AcademicYear, "
                  "ta.IsClassTeacher AS IsClassTeacher, "
                  "sub.Name AS SubjectName, "
                  "(SELECT COUNT(*) FROM dbo.Enrollments e "
                  " JOIN dbo.Students s ON s.Id = e.StudentId "
                  "   AND s.IsActive = 1 "
                  " WHERE e.ClassId = c.Id AND e.Status = 'Active') "
                  "AS StudentCount "
                  "FROM dbo.TeacherAssignments ta "
                  "JOIN dbo.Teachers t ON t.Id = ta.TeacherId "
                  "  AND t.IsActive = 1 "
                  "JOIN dbo.Classes c ON c.Id = ta.ClassId "
                  "  AND c.IsActive = 1 "
                  "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                  "LEFT JOIN dbo.Subjects sub ON sub.Id = ta.SubjectId "
                  "WHERE ta.TeacherId = CAST(? AS INT) "
                  "ORDER BY c.AcademicYear, c.Name, sec.Name, sub.Name",
                  {std::to_string(teacherId)}, rows)) {
        return false;
    }

    classes.clear();
    std::map<long long, size_t> indexByClassId;
    for (const DbRow& row : rows) {
        const long long classId = row.at("Id").asInt();
        auto found = indexByClassId.find(classId);
        if (found == indexByClassId.end()) {
            AssignedClass item;
            item.id = classId;
            item.label = row.at("Label").value;
            item.name = row.at("Name").value;
            item.section = row.at("Section").value;
            item.academicYear = row.at("AcademicYear").value;
            item.studentCount = row.at("StudentCount").asInt();
            indexByClassId[classId] = classes.size();
            classes.push_back(std::move(item));
            found = indexByClassId.find(classId);
        }
        AssignedClass& item = classes[found->second];
        if (row.at("IsClassTeacher").asBool(false)) {
            item.isClassTeacher = true;
        }
        const DbValue& subject = row.at("SubjectName");
        if (!subject.isNull && !subject.value.empty() &&
            std::find(item.subjects.begin(), item.subjects.end(),
                      subject.value) == item.subjects.end()) {
            item.subjects.push_back(subject.value);
        }
    }
    return true;
}

json assignedClassJson(const AssignedClass& item) {
    json subjects = json::array();
    for (const std::string& subject : item.subjects) {
        subjects.push_back(subject);
    }
    return {{"id", item.id},
            {"label", item.label},
            {"name", item.name},
            {"section", item.section},
            {"academicYear", item.academicYear},
            {"isClassTeacher", item.isClassTeacher},
            {"subjects", subjects},
            {"studentCount", item.studentCount}};
}

json assignedClassesJson(const std::vector<AssignedClass>& classes) {
    json items = json::array();
    for (const AssignedClass& item : classes) {
        items.push_back(assignedClassJson(item));
    }
    return items;
}

// Same count as loadAssignedClasses().size(), for responses that do
// not include the class list itself.
bool loadAssignedClassCount(const Database& db, httplib::Response& res,
                            long long teacherId, long long& count) {
    return runCount(db, res, "Teacher assigned class count",
                    "SELECT COUNT(DISTINCT ta.ClassId) AS Total "
                    "FROM dbo.TeacherAssignments ta "
                    "JOIN dbo.Teachers t ON t.Id = ta.TeacherId "
                    "  AND t.IsActive = 1 "
                    "JOIN dbo.Classes c ON c.Id = ta.ClassId "
                    "  AND c.IsActive = 1 "
                    "WHERE ta.TeacherId = CAST(? AS INT)",
                    {std::to_string(teacherId)}, count);
}

json teacherJson(const CurrentUser& user) {
    return {{"id", user.teacherId}, {"name", user.displayName}};
}

// ==================================================================
// Class access check (attendance, holidays, student list)
// ==================================================================

struct ClassAccess {
    long long classId = 0;
    std::string label;
    bool isClassTeacher = false;
};

// Checks that the class exists and this teacher may use it.
// requireClassTeacher=true is the attendance rule; false means any
// assignment to the class is enough. Sends the error itself:
// 404 unknown class, 403 inactive teacher/class, not assigned, or
// assigned but not the class teacher (see TeacherRoutes.h).
bool checkClassAccess(const Database& db, httplib::Response& res,
                      const CurrentUser& user, long long classId,
                      bool requireClassTeacher, ClassAccess& access) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher class access",
                  "SELECT c.Id AS Id, c.IsActive AS ClassIsActive, "
                  "c.Name + '-' + sec.Name AS Label, "
                  "t.IsActive AS TeacherIsActive, "
                  "(SELECT COUNT(*) FROM dbo.TeacherAssignments ta "
                  " WHERE ta.TeacherId = CAST(? AS INT) "
                  "   AND ta.ClassId = c.Id) AS AssignmentCount, "
                  "(SELECT COALESCE(MAX(CAST(ta.IsClassTeacher AS INT)), 0) "
                  " FROM dbo.TeacherAssignments ta "
                  " WHERE ta.TeacherId = CAST(? AS INT) "
                  "   AND ta.ClassId = c.Id) AS IsClassTeacher "
                  "FROM dbo.Classes c "
                  "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                  "LEFT JOIN dbo.Teachers t ON t.Id = CAST(? AS INT) "
                  "WHERE c.Id = CAST(? AS INT)",
                  {std::to_string(user.teacherId),
                   std::to_string(user.teacherId),
                   std::to_string(user.teacherId),
                   std::to_string(classId)},
                  rows)) {
        return false;
    }
    if (rows.empty()) {
        sendError(res, 404, "Class not found.");
        return false;
    }
    const DbRow& row = rows[0];
    if (!row.at("TeacherIsActive").asBool(false)) {
        sendError(res, 403,
                  "Your teacher record is not active. "
                  "Please contact the school office.");
        return false;
    }
    if (row.at("AssignmentCount").asInt() == 0) {
        sendError(res, 403, "You are not assigned to this class.");
        return false;
    }
    if (!row.at("ClassIsActive").asBool(false)) {
        sendError(res, 403, "This class is not active.");
        return false;
    }
    access.classId = classId;
    access.label = row.at("Label").value;
    access.isClassTeacher = row.at("IsClassTeacher").asBool(false);
    if (requireClassTeacher && !access.isClassTeacher) {
        sendError(res, 403,
                  "Only the class teacher of class " + access.label +
                      " can view or mark its attendance.");
        return false;
    }
    return true;
}

// Holiday covering one class on one date: a class holiday wins over a
// school-wide one for the title (it is the more specific reason).
// found=false when there is no holiday that day.
bool findHoliday(const Database& db, httplib::Response& res,
                 const std::string& date, long long classId, bool& found,
                 std::string& title) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher holiday lookup",
                  "SELECT TOP (1) Title AS Title FROM dbo.Holidays "
                  "WHERE HolidayDate = CAST(? AS DATE) "
                  "AND (ClassId IS NULL OR ClassId = CAST(? AS INT)) "
                  "ORDER BY CASE WHEN ClassId IS NULL THEN 1 ELSE 0 END",
                  {date, std::to_string(classId)}, rows)) {
        return false;
    }
    found = !rows.empty();
    title = found ? rows[0].at("Title").value : "";
    return true;
}

// ==================================================================
// Home and classes
// ==================================================================

// GET /api/teacher/classes
void listClasses(const Database& db, const httplib::Request& req,
                 httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/false)) return;

    std::vector<AssignedClass> classes;
    if (!loadAssignedClasses(db, res, user.teacherId, classes)) return;

    sendJson(res, 200,
             {{"teacher", teacherJson(user)},
              {"assignedClassCount", static_cast<long long>(classes.size())},
              {"classes", assignedClassesJson(classes)}});
}

// GET /api/teacher/home
// Assigned classes, quizzes in the next 7 days (today included) in
// assigned classes, and today's attendance state for the classes
// where this teacher is the class teacher.
void home(const Database& db, const httplib::Request& req,
          httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/false)) return;

    std::vector<AssignedClass> classes;
    if (!loadAssignedClasses(db, res, user.teacherId, classes)) return;

    const std::string today = todayPkt();

    // Upcoming quizzes (today .. today + 7 days) in assigned classes.
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher upcoming quizzes",
                  "SELECT q.Id AS Id, q.ClassId AS ClassId, "
                  "c.Name + '-' + sec.Name AS ClassLabel, "
                  "sub.Name AS SubjectName, "
                  "CONVERT(VARCHAR(10), q.QuizDate, 23) AS QuizDate, "
                  "q.Topic AS Topic, q.TotalMarks AS TotalMarks "
                  "FROM dbo.Quizzes q "
                  "JOIN dbo.Classes c ON c.Id = q.ClassId "
                  "  AND c.IsActive = 1 "
                  "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                  "JOIN dbo.Subjects sub ON sub.Id = q.SubjectId "
                  "WHERE EXISTS ("
                  "  SELECT 1 FROM dbo.TeacherAssignments ta "
                  "  JOIN dbo.Teachers t ON t.Id = ta.TeacherId "
                  "    AND t.IsActive = 1 "
                  "  WHERE ta.TeacherId = CAST(? AS INT) "
                  "    AND ta.ClassId = q.ClassId) "
                  "AND q.QuizDate >= CAST(? AS DATE) "
                  "AND q.QuizDate <= DATEADD(DAY, 7, CAST(? AS DATE)) "
                  "ORDER BY q.QuizDate, q.Id",
                  {std::to_string(user.teacherId), today, today}, rows)) {
        return;
    }
    json quizzes = json::array();
    for (const DbRow& row : rows) {
        quizzes.push_back(
            {{"id", row.at("Id").asInt()},
             {"classId", row.at("ClassId").asInt()},
             {"classLabel", row.at("ClassLabel").value},
             {"subjectName", row.at("SubjectName").value},
             {"quizDate", row.at("QuizDate").value},
             {"topic", row.at("Topic").value},
             // DECIMAL comes back as text; the API returns a number.
             {"totalMarks",
              std::strtod(row.at("TotalMarks").value.c_str(), nullptr)}});
    }

    // Today's attendance, only for classes this teacher is class
    // teacher of. Status precedence: holiday, then weekend, then
    // done (rows exist), otherwise pending. Counts are always sent
    // so the UI can still show them on a holiday/weekend sheet that
    // was marked before the holiday was declared.
    const bool weekend = isWeekendDate(today);
    std::map<long long, std::pair<long long, long long>> countsByClass;
    std::map<long long, std::string> holidayByClass;
    std::string schoolWideHoliday;
    bool hasClassTeacherClass = false;
    for (const AssignedClass& item : classes) {
        if (item.isClassTeacher) hasClassTeacherClass = true;
    }
    if (hasClassTeacherClass) {
        if (!runQuery(db, res, "Teacher today attendance",
                      "SELECT a.ClassId AS ClassId, "
                      "COALESCE(SUM(CASE WHEN a.Status = 'P' "
                      "THEN 1 ELSE 0 END), 0) AS PresentCount, "
                      "COALESCE(SUM(CASE WHEN a.Status = 'A' "
                      "THEN 1 ELSE 0 END), 0) AS AbsentCount "
                      "FROM dbo.Attendance a "
                      "WHERE a.AttendanceDate = CAST(? AS DATE) "
                      "AND EXISTS ("
                      "  SELECT 1 FROM dbo.TeacherAssignments ta "
                      "  WHERE ta.TeacherId = CAST(? AS INT) "
                      "    AND ta.ClassId = a.ClassId "
                      "    AND ta.IsClassTeacher = 1) "
                      "GROUP BY a.ClassId",
                      {today, std::to_string(user.teacherId)}, rows)) {
            return;
        }
        for (const DbRow& row : rows) {
            countsByClass[row.at("ClassId").asInt()] = {
                row.at("PresentCount").asInt(),
                row.at("AbsentCount").asInt()};
        }

        if (!runQuery(db, res, "Teacher today holidays",
                      "SELECT h.Title AS Title, h.ClassId AS ClassId "
                      "FROM dbo.Holidays h "
                      "WHERE h.HolidayDate = CAST(? AS DATE) "
                      "AND (h.ClassId IS NULL OR EXISTS ("
                      "  SELECT 1 FROM dbo.TeacherAssignments ta "
                      "  WHERE ta.TeacherId = CAST(? AS INT) "
                      "    AND ta.ClassId = h.ClassId "
                      "    AND ta.IsClassTeacher = 1))",
                      {today, std::to_string(user.teacherId)}, rows)) {
            return;
        }
        for (const DbRow& row : rows) {
            if (row.at("ClassId").isNull) {
                schoolWideHoliday = row.at("Title").value;
            } else {
                holidayByClass[row.at("ClassId").asInt()] =
                    row.at("Title").value;
            }
        }
    }

    json attendance = json::array();
    for (const AssignedClass& item : classes) {
        if (!item.isClassTeacher) continue;
        const auto counts = countsByClass.find(item.id);
        const long long present =
            counts == countsByClass.end() ? 0 : counts->second.first;
        const long long absent =
            counts == countsByClass.end() ? 0 : counts->second.second;

        std::string holidayTitle;
        const auto classHoliday = holidayByClass.find(item.id);
        if (classHoliday != holidayByClass.end()) {
            holidayTitle = classHoliday->second;
        } else {
            holidayTitle = schoolWideHoliday;
        }

        std::string status;
        if (!holidayTitle.empty()) {
            status = "holiday";
        } else if (weekend) {
            status = "weekend";
        } else if (counts != countsByClass.end()) {
            status = "done";
        } else {
            status = "pending";
        }

        attendance.push_back(
            {{"classId", item.id},
             {"classLabel", item.label},
             {"status", status},
             {"presentCount", present},
             {"absentCount", absent},
             {"totalStudents", item.studentCount},
             {"holidayTitle", status == "holiday"
                                  ? json(holidayTitle)
                                  : json(nullptr)}});
    }

    sendJson(res, 200,
             {{"teacher", teacherJson(user)},
              {"assignedClassCount", static_cast<long long>(classes.size())},
              {"classes", assignedClassesJson(classes)},
              {"upcomingQuizzes", quizzes},
              {"today",
               {{"date", today},
                {"isWeekend", weekend},
                {"attendance", attendance}}}});
}

// ==================================================================
// Attendance
// ==================================================================

// GET /api/teacher/attendance?classId=&date=YYYY-MM-DD
// Class teacher only. Weekend / future / holiday dates still return
// 200 with flags (and any saved marks) so the UI can show the blocked
// state instead of an error page.
void getAttendance(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/false)) return;

    bool classIdPresent = false;
    long long classId = 0;
    if (!optionalIdParam(req, "classId", classIdPresent, classId)) {
        sendError(res, 400, "classId must be a positive number.");
        return;
    }
    if (!classIdPresent) {
        sendError(res, 400, "classId is required.");
        return;
    }
    const std::string date = trim(req.get_param_value("date"));
    if (date.empty()) {
        sendError(res, 400, "date is required (YYYY-MM-DD).");
        return;
    }
    if (!isValidDate(date)) {
        sendError(res, 400, "date must be a valid date (YYYY-MM-DD).");
        return;
    }

    ClassAccess access;
    if (!checkClassAccess(db, res, user, classId,
                          /*requireClassTeacher=*/true, access)) {
        return;
    }

    bool isHoliday = false;
    std::string holidayTitle;
    if (!findHoliday(db, res, date, classId, isHoliday, holidayTitle)) {
        return;
    }

    // Active students in roll order, with their saved mark (if any).
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher attendance sheet",
                  "SELECT s.Id AS StudentId, e.RollNumber AS RollNumber, "
                  "s.FullName AS Name, a.Status AS Status "
                  "FROM dbo.Enrollments e "
                  "JOIN dbo.Students s ON s.Id = e.StudentId "
                  "  AND s.IsActive = 1 "
                  "LEFT JOIN dbo.Attendance a "
                  "  ON a.StudentId = s.Id "
                  "  AND a.AttendanceDate = CAST(? AS DATE) "
                  "WHERE e.ClassId = CAST(? AS INT) "
                  "AND e.Status = 'Active' "
                  "ORDER BY e.RollNumber, s.FullName",
                  {date, std::to_string(classId)}, rows)) {
        return;
    }
    json students = json::array();
    long long presentCount = 0;
    long long absentCount = 0;
    for (const DbRow& row : rows) {
        const DbValue& status = row.at("Status");
        if (!status.isNull && status.value == "P") ++presentCount;
        if (!status.isNull && status.value == "A") ++absentCount;
        students.push_back({{"studentId", row.at("StudentId").asInt()},
                            {"rollNumber", row.at("RollNumber").asInt()},
                            {"name", row.at("Name").value},
                            {"status", textOrNull(status)}});
    }

    // alreadyMarked = a sheet exists for this class + date, even if
    // every student on it has since left the class.
    long long markedRows = 0;
    if (!runCount(db, res, "Teacher attendance marked check",
                  "SELECT COUNT(*) AS Total FROM dbo.Attendance "
                  "WHERE ClassId = CAST(? AS INT) "
                  "AND AttendanceDate = CAST(? AS DATE)",
                  {std::to_string(classId), date}, markedRows)) {
        return;
    }

    long long assignedClassCount = 0;
    if (!loadAssignedClassCount(db, res, user.teacherId,
                                assignedClassCount)) {
        return;
    }

    sendJson(res, 200,
             {{"assignedClassCount", assignedClassCount},
              {"class", {{"id", classId}, {"label", access.label}}},
              {"date", date},
              {"isWeekend", isWeekendDate(date)},
              {"isFuture", date > todayPkt()},
              {"isHoliday", isHoliday},
              {"holidayTitle",
               isHoliday ? json(holidayTitle) : json(nullptr)},
              {"alreadyMarked", markedRows > 0},
              {"presentCount", presentCount},
              {"absentCount", absentCount},
              {"students", students}});
}

// POST /api/teacher/attendance {classId, date, marks:[{studentId,status}]}
// Class teacher only. The sheet must be complete: exactly the active
// students of the class, each once, status P or A. Saving again for
// the same date updates the existing rows (updated=true).
void saveAttendance(const Database& db, const httplib::Request& req,
                    httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;

    json body;
    if (!parseBody(req, res, body)) return;

    long long classId = 0;
    std::string date;
    std::string error;
    if (!requiredId(body, "classId", "Class", classId, error) ||
        !requiredText(body, "date", "Date", 10, date, error)) {
        sendError(res, 400, error);
        return;
    }
    if (!isValidDate(date)) {
        sendError(res, 400, "Date must be a valid date (YYYY-MM-DD).");
        return;
    }

    ClassAccess access;
    if (!checkClassAccess(db, res, user, classId,
                          /*requireClassTeacher=*/true, access)) {
        return;
    }

    // Blocked dates get a clear reason, not a silent save.
    if (date > todayPkt()) {
        sendError(res, 400,
                  "Attendance cannot be marked for a future date.");
        return;
    }
    if (isWeekendDate(date)) {
        sendError(res, 400,
                  "That date is a weekend (Saturday/Sunday), "
                  "so attendance cannot be marked.");
        return;
    }
    bool isHoliday = false;
    std::string holidayTitle;
    if (!findHoliday(db, res, date, classId, isHoliday, holidayTitle)) {
        return;
    }
    if (isHoliday) {
        sendError(res, 400,
                  "That date is a holiday (" + holidayTitle +
                      "), so attendance cannot be marked.");
        return;
    }

    // Validate the marks array itself.
    if (!body.contains("marks") || !body["marks"].is_array()) {
        sendError(res, 400, "Marks are required for every student.");
        return;
    }
    std::map<long long, std::string> markByStudentId;
    long long presentCount = 0;
    long long absentCount = 0;
    for (const json& mark : body["marks"]) {
        long long studentId = 0;
        if (!mark.is_object() ||
            !jsonInt(mark, "studentId", studentId) || studentId <= 0 ||
            studentId > 2147483647LL || !mark.contains("status") ||
            !mark["status"].is_string()) {
            sendError(res, 400,
                      "Every mark needs a studentId and a status "
                      "of P or A.");
            return;
        }
        const std::string status =
            toUpper(trim(mark["status"].get<std::string>()));
        if (status != "P" && status != "A") {
            sendError(res, 400, "Every status must be P or A.");
            return;
        }
        if (!markByStudentId.emplace(studentId, status).second) {
            sendError(res, 400,
                      "A student appears more than once in the marks. "
                      "Please refresh and try again.");
            return;
        }
        if (status == "P") {
            ++presentCount;
        } else {
            ++absentCount;
        }
    }

    // The sheet must cover exactly the active students of the class:
    // nobody missing, nobody from another class.
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher attendance class students",
                  "SELECT s.Id AS StudentId FROM dbo.Enrollments e "
                  "JOIN dbo.Students s ON s.Id = e.StudentId "
                  "  AND s.IsActive = 1 "
                  "WHERE e.ClassId = CAST(? AS INT) "
                  "AND e.Status = 'Active'",
                  {std::to_string(classId)}, rows)) {
        return;
    }
    std::set<long long> enrolledIds;
    for (const DbRow& row : rows) {
        enrolledIds.insert(row.at("StudentId").asInt());
    }
    bool completeSheet = markByStudentId.size() == enrolledIds.size();
    if (completeSheet) {
        for (const auto& mark : markByStudentId) {
            if (enrolledIds.count(mark.first) == 0) completeSheet = false;
        }
    }
    if (!completeSheet) {
        sendError(res, 400,
                  "Attendance must include every active student of "
                  "class " +
                      access.label +
                      " exactly once. Please refresh the sheet and "
                      "try again.");
        return;
    }

    long long markedRows = 0;
    if (!runCount(db, res, "Teacher attendance existing check",
                  "SELECT COUNT(*) AS Total FROM dbo.Attendance "
                  "WHERE ClassId = CAST(? AS INT) "
                  "AND AttendanceDate = CAST(? AS DATE)",
                  {std::to_string(classId), date}, markedRows)) {
        return;
    }
    const bool updated = markedRows > 0;

    // One transaction batch: a MERGE per student on the unique
    // (StudentId, AttendanceDate) key. Every value is a ? parameter;
    // only the number of MERGE statements depends on the class size.
    std::string sql =
        "SET NOCOUNT ON; SET XACT_ABORT ON; BEGIN TRANSACTION; ";
    std::vector<std::string> parameters;
    for (const auto& mark : markByStudentId) {
        sql +=
            "MERGE dbo.Attendance WITH (HOLDLOCK) AS target "
            "USING (SELECT CAST(? AS INT) AS StudentId, "
            "CAST(? AS DATE) AS AttendanceDate) AS source "
            "ON target.StudentId = source.StudentId "
            "AND target.AttendanceDate = source.AttendanceDate "
            "WHEN MATCHED THEN UPDATE SET Status = ?, "
            "ClassId = CAST(? AS INT), "
            "MarkedByTeacherId = CAST(? AS INT), "
            "UpdatedAtUtc = SYSUTCDATETIME() "
            "WHEN NOT MATCHED THEN INSERT "
            "(StudentId, ClassId, AttendanceDate, Status, "
            "MarkedByTeacherId, UpdatedAtUtc) VALUES "
            "(source.StudentId, CAST(? AS INT), source.AttendanceDate, "
            "?, CAST(? AS INT), SYSUTCDATETIME()); ";
        parameters.push_back(std::to_string(mark.first));   // studentId
        parameters.push_back(date);                         // date
        parameters.push_back(mark.second);                  // status
        parameters.push_back(std::to_string(classId));      // classId
        parameters.push_back(std::to_string(user.teacherId));
        parameters.push_back(std::to_string(classId));      // classId
        parameters.push_back(mark.second);                  // status
        parameters.push_back(std::to_string(user.teacherId));
    }
    sql += "COMMIT TRANSACTION;";

    if (!runExecute(db, res, "Teacher attendance save", sql, parameters,
                    "Attendance for this date was just saved by "
                    "someone else. Please refresh and try again.")) {
        return;
    }

    const long long totalStudents =
        static_cast<long long>(enrolledIds.size());
    writeAudit(db, user.userId, "AttendanceSaved", "Attendance", classId,
               {{"classId", classId},
                {"classLabel", access.label},
                {"date", date},
                {"present", presentCount},
                {"absent", absentCount}});

    sendJson(res, 200,
             {{"message", updated
                              ? "Attendance updated successfully."
                              : "Attendance saved successfully."},
              {"classId", classId},
              {"date", date},
              {"presentCount", presentCount},
              {"absentCount", absentCount},
              {"totalStudents", totalStudents},
              {"updated", updated}});
}

// ==================================================================
// Holidays
// ==================================================================

// GET /api/teacher/holidays
// School-wide holidays plus holidays of assigned classes, upcoming
// first (today onwards, soonest first), then past ones newest first.
void listHolidays(const Database& db, const httplib::Request& req,
                  httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/false)) return;

    std::vector<AssignedClass> classes;
    if (!loadAssignedClasses(db, res, user.teacherId, classes)) return;
    json classItems = json::array();
    for (const AssignedClass& item : classes) {
        classItems.push_back({{"id", item.id},
                              {"label", item.label},
                              {"isClassTeacher", item.isClassTeacher}});
    }

    const std::string today = todayPkt();
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher holidays",
                  "SELECT h.Id AS Id, "
                  "CONVERT(VARCHAR(10), h.HolidayDate, 23) AS HolidayDate, "
                  "h.Title AS Title, h.ClassId AS ClassId, "
                  "CASE WHEN h.ClassId IS NULL THEN NULL "
                  "ELSE c.Name + '-' + sec.Name END AS ClassLabel, "
                  "CASE WHEN h.ClassId IS NULL THEN 1 ELSE 0 END "
                  "AS IsSchoolWide, "
                  "CASE WHEN h.ClassId IS NOT NULL AND EXISTS ("
                  "  SELECT 1 FROM dbo.TeacherAssignments ta "
                  "  JOIN dbo.Teachers t ON t.Id = ta.TeacherId "
                  "    AND t.IsActive = 1 "
                  "  JOIN dbo.Classes ac ON ac.Id = ta.ClassId "
                  "    AND ac.IsActive = 1 "
                  "  WHERE ta.TeacherId = CAST(? AS INT) "
                  "    AND ta.ClassId = h.ClassId) "
                  "THEN 1 ELSE 0 END AS CanDelete "
                  "FROM dbo.Holidays h "
                  "LEFT JOIN dbo.Classes c ON c.Id = h.ClassId "
                  "LEFT JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                  "WHERE h.ClassId IS NULL OR EXISTS ("
                  "  SELECT 1 FROM dbo.TeacherAssignments ta "
                  "  JOIN dbo.Teachers t ON t.Id = ta.TeacherId "
                  "    AND t.IsActive = 1 "
                  "  JOIN dbo.Classes ac ON ac.Id = ta.ClassId "
                  "    AND ac.IsActive = 1 "
                  "  WHERE ta.TeacherId = CAST(? AS INT) "
                  "    AND ta.ClassId = h.ClassId) "
                  "ORDER BY "
                  "CASE WHEN h.HolidayDate >= CAST(? AS DATE) "
                  "THEN 0 ELSE 1 END, "
                  "CASE WHEN h.HolidayDate >= CAST(? AS DATE) "
                  "THEN h.HolidayDate END ASC, "
                  "CASE WHEN h.HolidayDate < CAST(? AS DATE) "
                  "THEN h.HolidayDate END DESC, "
                  "h.Id",
                  {std::to_string(user.teacherId),
                   std::to_string(user.teacherId), today, today, today},
                  rows)) {
        return;
    }
    json items = json::array();
    for (const DbRow& row : rows) {
        items.push_back(
            {{"id", row.at("Id").asInt()},
             {"date", row.at("HolidayDate").value},
             {"title", row.at("Title").value},
             {"classId", intOrNull(row.at("ClassId"))},
             {"classLabel", textOrNull(row.at("ClassLabel"))},
             {"isSchoolWide", row.at("IsSchoolWide").asBool(false)},
             {"canDelete", row.at("CanDelete").asBool(false)}});
    }

    sendJson(res, 200,
             {{"assignedClassCount", static_cast<long long>(classes.size())},
              {"classes", classItems},
              {"items", items}});
}

// POST /api/teacher/holidays {classId, date, title}
// Any assigned class (not only class teacher); never school-wide.
void createHoliday(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;

    json body;
    if (!parseBody(req, res, body)) return;

    long long classId = 0;
    std::string date;
    std::string title;
    std::string error;
    if (!requiredId(body, "classId", "Class", classId, error) ||
        !requiredText(body, "date", "Date", 10, date, error) ||
        !requiredText(body, "title", "Title", 150, title, error)) {
        sendError(res, 400, error);
        return;
    }
    if (!isValidDate(date)) {
        sendError(res, 400, "Date must be a valid date (YYYY-MM-DD).");
        return;
    }

    ClassAccess access;
    if (!checkClassAccess(db, res, user, classId,
                          /*requireClassTeacher=*/false, access)) {
        return;
    }

    if (isWeekendDate(date)) {
        sendError(res, 400,
                  "That date is already a weekend "
                  "(Saturday/Sunday), so a holiday is not needed.");
        return;
    }

    // One holiday per class per date, and a school-wide holiday on
    // that date already covers this class.
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher holiday duplicate check",
                  "SELECT ClassId AS ClassId FROM dbo.Holidays "
                  "WHERE HolidayDate = CAST(? AS DATE) "
                  "AND (ClassId IS NULL OR ClassId = CAST(? AS INT))",
                  {date, std::to_string(classId)}, rows)) {
        return;
    }
    for (const DbRow& row : rows) {
        if (row.at("ClassId").isNull) {
            sendError(res, 409,
                      "A school-wide holiday already exists on "
                      "this date.");
            return;
        }
    }
    if (!rows.empty()) {
        sendError(res, 409,
                  "A holiday already exists for class " + access.label +
                      " on this date.");
        return;
    }

    // Attendance already marked that day would contradict a holiday.
    long long markedRows = 0;
    if (!runCount(db, res, "Teacher holiday attendance check",
                  "SELECT COUNT(*) AS Total FROM dbo.Attendance "
                  "WHERE ClassId = CAST(? AS INT) "
                  "AND AttendanceDate = CAST(? AS DATE)",
                  {std::to_string(classId), date}, markedRows)) {
        return;
    }
    if (markedRows > 0) {
        sendError(res, 409,
                  "Attendance is already marked for class " +
                      access.label +
                      " on this date, so a holiday cannot be added.");
        return;
    }

    if (!runQuery(db, res, "Teacher holiday create",
                  "INSERT INTO dbo.Holidays "
                  "(HolidayDate, Title, ClassId, CreatedByUserId) "
                  "OUTPUT INSERTED.Id AS Id VALUES "
                  "(CAST(? AS DATE), ?, CAST(? AS INT), CAST(? AS INT))",
                  {date, title, std::to_string(classId),
                   std::to_string(user.userId)},
                  rows,
                  "A holiday already exists on this date. "
                  "Please refresh and try again.")) {
        return;
    }
    const long long holidayId = rows.empty() ? 0 : rows[0].at("Id").asInt();

    writeAudit(db, user.userId, "CreateHoliday", "Holiday", holidayId,
               {{"classId", classId},
                {"classLabel", access.label},
                {"date", date},
                {"title", title}});

    sendJson(res, 201,
             {{"message", "Holiday added successfully."},
              {"holiday",
               {{"id", holidayId},
                {"date", date},
                {"title", title},
                {"classId", classId},
                {"classLabel", access.label},
                {"isSchoolWide", false},
                {"canDelete", true}}}});
}

// DELETE /api/teacher/holidays/{id}
// Only the teacher's own assigned-class holidays; school-wide
// holidays belong to the admin.
void deleteHoliday(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;

    long long holidayId = 0;
    if (!parsePathId(req, res, holidayId)) return;

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher holiday lookup",
                  "SELECT h.Id AS Id, "
                  "CONVERT(VARCHAR(10), h.HolidayDate, 23) AS HolidayDate, "
                  "h.Title AS Title, h.ClassId AS ClassId, "
                  "CASE WHEN h.ClassId IS NULL THEN NULL "
                  "ELSE c.Name + '-' + sec.Name END AS ClassLabel, "
                  "CASE WHEN h.ClassId IS NOT NULL AND EXISTS ("
                  "  SELECT 1 FROM dbo.TeacherAssignments ta "
                  "  JOIN dbo.Teachers t ON t.Id = ta.TeacherId "
                  "    AND t.IsActive = 1 "
                  "  JOIN dbo.Classes ac ON ac.Id = ta.ClassId "
                  "    AND ac.IsActive = 1 "
                  "  WHERE ta.TeacherId = CAST(? AS INT) "
                  "    AND ta.ClassId = h.ClassId) "
                  "THEN 1 ELSE 0 END AS IsAssigned "
                  "FROM dbo.Holidays h "
                  "LEFT JOIN dbo.Classes c ON c.Id = h.ClassId "
                  "LEFT JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                  "WHERE h.Id = CAST(? AS INT)",
                  {std::to_string(user.teacherId),
                   std::to_string(holidayId)},
                  rows)) {
        return;
    }
    if (rows.empty()) {
        sendError(res, 404, "Holiday not found.");
        return;
    }
    const DbRow& row = rows[0];
    if (row.at("ClassId").isNull) {
        sendError(res, 403,
                  "School-wide holidays can only be removed "
                  "by the admin.");
        return;
    }
    if (!row.at("IsAssigned").asBool(false)) {
        sendError(res, 403,
                  "You can only delete holidays of classes "
                  "assigned to you.");
        return;
    }

    const long long classId = row.at("ClassId").asInt();
    const std::string classLabel = row.at("ClassLabel").value;
    const std::string date = row.at("HolidayDate").value;
    const std::string title = row.at("Title").value;

    if (!runExecute(db, res, "Teacher holiday delete",
                    "DELETE FROM dbo.Holidays "
                    "WHERE Id = CAST(? AS INT) AND ClassId IS NOT NULL",
                    {std::to_string(holidayId)})) {
        return;
    }

    writeAudit(db, user.userId, "DeleteHoliday", "Holiday", holidayId,
               {{"classId", classId},
                {"classLabel", classLabel},
                {"date", date},
                {"title", title}});

    sendJson(res, 200, {{"message", "Holiday deleted successfully."}});
}

// ==================================================================
// Class student list
// ==================================================================

// GET /api/teacher/classes/{classId}/students?search=
// Assigned class only; active students in roll order. Search matches
// name, father name, registration number or roll number.
void listClassStudents(const Database& db, const httplib::Request& req,
                       httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/false)) return;

    long long classId = 0;
    if (!parsePathId(req, res, classId)) return;

    ClassAccess access;
    if (!checkClassAccess(db, res, user, classId,
                          /*requireClassTeacher=*/false, access)) {
        return;
    }

    const std::string search = trim(req.get_param_value("search"));
    std::string sql =
        "SELECT s.Id AS StudentId, e.RollNumber AS RollNumber, "
        "s.FullName AS Name, s.FatherName AS FatherName, "
        "s.ContactNumber AS ContactNumber, "
        "s.RegistrationNumber AS RegistrationNumber "
        "FROM dbo.Enrollments e "
        "JOIN dbo.Students s ON s.Id = e.StudentId AND s.IsActive = 1 "
        "WHERE e.ClassId = CAST(? AS INT) AND e.Status = 'Active' ";
    std::vector<std::string> parameters{std::to_string(classId)};
    if (!search.empty()) {
        sql +=
            "AND (s.FullName LIKE ? ESCAPE '\\' "
            "OR s.FatherName LIKE ? ESCAPE '\\' "
            "OR s.RegistrationNumber LIKE ? ESCAPE '\\' "
            "OR CAST(e.RollNumber AS NVARCHAR(20)) LIKE ? ESCAPE '\\') ";
        parameters.insert(parameters.end(), 4, likePattern(search));
    }
    sql += "ORDER BY e.RollNumber, s.FullName";

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher class students", sql, parameters,
                  rows)) {
        return;
    }
    json items = json::array();
    long long serialNo = 0;
    for (const DbRow& row : rows) {
        ++serialNo;
        items.push_back(
            {{"serialNo", serialNo},
             {"studentId", row.at("StudentId").asInt()},
             {"rollNumber", row.at("RollNumber").asInt()},
             {"name", row.at("Name").value},
             {"fatherName", row.at("FatherName").value},
             {"contactNumber", textOrNull(row.at("ContactNumber"))},
             {"registrationNumber", row.at("RegistrationNumber").value}});
    }

    long long assignedClassCount = 0;
    if (!loadAssignedClassCount(db, res, user.teacherId,
                                assignedClassCount)) {
        return;
    }

    sendJson(res, 200,
             {{"assignedClassCount", assignedClassCount},
              {"class", {{"id", classId}, {"label", access.label}}},
              {"total", static_cast<long long>(items.size())},
              {"items", items}});
}

}  // namespace

void registerTeacherRoutes(httplib::Server& server, const Database& db) {
    server.Get("/api/teacher/home",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   home(db, req, res);
               });
    server.Get("/api/teacher/classes",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listClasses(db, req, res);
               });
    server.Get("/api/teacher/attendance",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   getAttendance(db, req, res);
               });
    server.Post("/api/teacher/attendance",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    saveAttendance(db, req, res);
                });
    server.Get("/api/teacher/holidays",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listHolidays(db, req, res);
               });
    server.Post("/api/teacher/holidays",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createHoliday(db, req, res);
                });
    server.Delete(R"(/api/teacher/holidays/([^/]+))",
                  [&db](const httplib::Request& req,
                        httplib::Response& res) {
                      deleteHoliday(db, req, res);
                  });
    server.Get(R"(/api/teacher/classes/([^/]+)/students)",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listClassStudents(db, req, res);
               });
}
