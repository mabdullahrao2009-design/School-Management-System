// Admin routes (people and structure): dashboard, students, teachers, accounts.
// (Classes, sections, subjects and assignments live in
// AdminStructureRoutes.cpp; shared helpers in AdminCommon.h.)
//
// Rules followed by every handler below:
//   - guardAdmin first: Admin role always, CSRF header on writes.
//   - All SQL is parameterized; user input is only ever a ? parameter.
//   - Writes that touch several tables run as one SQL batch inside
//     BEGIN TRANSACTION / COMMIT, because each Database call opens a
//     new connection (SET XACT_ABORT ON rolls the batch back if any
//     statement fails, so half-saved records cannot happen).
//   - Duplicates are pre-checked for friendly 409 messages, and a
//     unique-constraint error from SQL Server is also mapped to 409.
//   - Every create/update/deactivate/reactivate/delete/account action
//     writes an AuditLog row (never containing passwords or hashes).

#include "routes/AdminRoutes.h"

#include <cmath>
#include <string>
#include <vector>

#include "AdminCommon.h"
#include "auth/Password.h"

namespace {

using namespace admin;

// ==================================================================
// Dashboard
// ==================================================================

// GET /api/admin/dashboard
// Active-only totals, today's (Pakistan date) attendance, and fees
// that still have money outstanding.
void dashboard(const Database& db, const httplib::Request& req,
               httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Dashboard totals",
                  "SELECT "
                  "(SELECT COUNT(*) FROM dbo.Students WHERE IsActive = 1) "
                  "AS TotalStudents, "
                  "(SELECT COUNT(*) FROM dbo.Teachers WHERE IsActive = 1) "
                  "AS TotalTeachers, "
                  "(SELECT COUNT(*) FROM dbo.Classes WHERE IsActive = 1) "
                  "AS TotalClasses",
                  {}, rows)) {
        return;
    }
    const long long totalStudents = rows[0].at("TotalStudents").asInt();
    const long long totalTeachers = rows[0].at("TotalTeachers").asInt();
    const long long totalClasses = rows[0].at("TotalClasses").asInt();

    // Attendance marked for today, Pakistan Standard Time date.
    if (!runQuery(db, res, "Dashboard attendance",
                  "SELECT COUNT(*) AS Marked, "
                  "COALESCE(SUM(CASE WHEN Status = 'P' THEN 1 ELSE 0 END), 0) "
                  "AS Present, "
                  "COALESCE(SUM(CASE WHEN Status = 'A' THEN 1 ELSE 0 END), 0) "
                  "AS Absent "
                  "FROM dbo.Attendance "
                  "WHERE AttendanceDate = CAST(? AS DATE)",
                  {todayPkt()}, rows)) {
        return;
    }
    const long long marked = rows[0].at("Marked").asInt();
    const long long present = rows[0].at("Present").asInt();
    const long long absent = rows[0].at("Absent").asInt();
    // Percentage is null until somebody is marked, so the frontend can
    // show "not marked yet" instead of a misleading 0%.
    json percentage = nullptr;
    if (marked > 0) {
        percentage = std::round(present * 1000.0 / marked) / 10.0;
    }

    // A fee is unpaid/partial when its amount is more than the sum of
    // its payments; outstanding is the sum of what is still owed.
    if (!runQuery(db, res, "Dashboard unpaid fees",
                  "SELECT COUNT(*) AS FeeCount, "
                  "COALESCE(SUM(Remaining), 0) AS TotalOutstanding FROM ("
                  "  SELECT f.Amount - COALESCE(SUM(p.AmountPaid), 0) "
                  "  AS Remaining "
                  "  FROM dbo.Fees f "
                  "  LEFT JOIN dbo.Payments p ON p.FeeId = f.Id "
                  "  GROUP BY f.Id, f.Amount "
                  "  HAVING f.Amount > COALESCE(SUM(p.AmountPaid), 0)"
                  ") AS Unpaid",
                  {}, rows)) {
        return;
    }

    sendJson(res, 200,
             {{"totalStudents", totalStudents},
              {"totalTeachers", totalTeachers},
              {"totalClasses", totalClasses},
              {"attendanceToday",
               {{"marked", marked},
                {"present", present},
                {"absent", absent},
                {"percentage", percentage}}},
              {"unpaidFees",
               {{"count", rows[0].at("FeeCount").asInt()},
                {"totalOutstanding",
                 moneyNumber(rows[0].at("TotalOutstanding"))}}}});
}

// ==================================================================
// Students
// ==================================================================

// One SELECT shape for the student list, single view and the response
// after create/update, so the item JSON is identical everywhere.
// classId/className/academicYear/rollNumber come from the student's
// ACTIVE enrollment (null when there is none); loginId/userId/
// accountIsActive from their login account (null when none exists).
const char* kStudentSelect =
    "SELECT s.Id AS Id, s.FullName AS FullName, "
    "s.FatherName AS FatherName, s.ContactNumber AS ContactNumber, "
    "s.Address AS Address, "
    "CONVERT(VARCHAR(10), s.DateOfBirth, 23) AS DateOfBirth, "
    "s.Gender AS Gender, s.RegistrationNumber AS RegistrationNumber, "
    "CONVERT(VARCHAR(10), s.AdmissionDate, 23) AS AdmissionDate, "
    "s.IsActive AS IsActive, "
    "e.ClassId AS ClassId, "
    "CASE WHEN c.Id IS NULL THEN NULL ELSE c.Name + '-' + sec.Name END "
    "AS ClassName, "
    "c.AcademicYear AS AcademicYear, e.RollNumber AS RollNumber, "
    "u.LoginId AS LoginId, u.Id AS UserId, u.IsActive AS AccountIsActive "
    "FROM dbo.Students s "
    "LEFT JOIN dbo.Enrollments e "
    "  ON e.StudentId = s.Id AND e.Status = 'Active' "
    "LEFT JOIN dbo.Classes c ON c.Id = e.ClassId "
    "LEFT JOIN dbo.Sections sec ON sec.Id = c.SectionId "
    "LEFT JOIN dbo.Users u ON u.StudentId = s.Id ";

json studentJson(const DbRow& row) {
    return {{"id", row.at("Id").asInt()},
            {"fullName", row.at("FullName").value},
            {"fatherName", row.at("FatherName").value},
            {"contactNumber", textOrNull(row.at("ContactNumber"))},
            {"address", textOrNull(row.at("Address"))},
            {"dateOfBirth", textOrNull(row.at("DateOfBirth"))},
            {"gender", textOrNull(row.at("Gender"))},
            {"registrationNumber", row.at("RegistrationNumber").value},
            {"admissionDate", textOrNull(row.at("AdmissionDate"))},
            {"isActive", row.at("IsActive").asBool(false)},
            {"classId", intOrNull(row.at("ClassId"))},
            {"className", textOrNull(row.at("ClassName"))},
            {"academicYear", textOrNull(row.at("AcademicYear"))},
            {"rollNumber", intOrNull(row.at("RollNumber"))},
            {"loginId", textOrNull(row.at("LoginId"))},
            {"userId", intOrNull(row.at("UserId"))},
            {"accountIsActive", boolOrNull(row.at("AccountIsActive"))}};
}

// Loads one student item. Returns false after sending 500; found=false
// (with no response sent) when the id does not exist.
bool fetchStudent(const Database& db, httplib::Response& res, long long id,
                  json& item, bool& found) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Student lookup",
                  std::string(kStudentSelect) +
                      "WHERE s.Id = CAST(? AS INT)",
                  {std::to_string(id)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) item = studentJson(rows[0]);
    return true;
}

struct StudentInput {
    std::string fullName;
    std::string fatherName;
    std::string contactNumber;   // "" = store NULL
    std::string address;
    std::string dateOfBirth;
    std::string gender;
    std::string registrationNumber;
    std::string admissionDate;
    long long classId = 0;
    long long rollNumber = 0;
};

// Validates the create/update body. Lengths match database/schema.sql.
bool readStudentInput(const json& body, StudentInput& input,
                      std::string& error) {
    if (!requiredText(body, "fullName", "Full name", 120, input.fullName,
                      error) ||
        !requiredText(body, "fatherName", "Father name", 120,
                      input.fatherName, error) ||
        !optionalText(body, "contactNumber", "Contact number", 30,
                      input.contactNumber, error) ||
        !optionalText(body, "address", "Address", 300, input.address,
                      error) ||
        !optionalDate(body, "dateOfBirth", "Date of birth",
                      input.dateOfBirth, error) ||
        !optionalText(body, "gender", "Gender", 20, input.gender, error) ||
        !requiredText(body, "registrationNumber", "Registration number", 50,
                      input.registrationNumber, error) ||
        !optionalDate(body, "admissionDate", "Admission date",
                      input.admissionDate, error) ||
        !requiredId(body, "classId", "Class", input.classId, error) ||
        !requiredId(body, "rollNumber", "Roll number", input.rollNumber,
                    error)) {
        return false;
    }
    if (!input.dateOfBirth.empty() && input.dateOfBirth > todayPkt()) {
        error = "Date of birth cannot be in the future.";
        return false;
    }
    // Accept any casing, store the exact values the schema allows.
    if (!input.gender.empty()) {
        const std::string lower = toLower(input.gender);
        if (lower == "male") input.gender = "Male";
        else if (lower == "female") input.gender = "Female";
        else if (lower == "other") input.gender = "Other";
        else {
            error = "Gender must be Male, Female or Other.";
            return false;
        }
    }
    return true;
}

// Looks up a class for student create/update. found=false means the
// class id does not exist; label is the display name like "8-A".
bool lookupClass(const Database& db, httplib::Response& res, long long classId,
                 bool& found, bool& isActive, std::string& label) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Class lookup",
                  "SELECT c.IsActive AS IsActive, "
                  "c.Name + '-' + sec.Name AS ClassName "
                  "FROM dbo.Classes c "
                  "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                  "WHERE c.Id = CAST(? AS INT)",
                  {std::to_string(classId)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) {
        isActive = rows[0].at("IsActive").asBool(false);
        label = rows[0].at("ClassName").value;
    }
    return true;
}

// GET /api/admin/students?search=&classId=&includeInactive=&page=&pageSize=
void listStudents(const Database& db, const httplib::Request& req,
                  httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;

    const ListParams params = listParams(req);
    bool hasClassFilter = false;
    long long classFilter = 0;
    if (!optionalIdParam(req, "classId", hasClassFilter, classFilter)) {
        sendError(res, 400, "classId must be a positive number.");
        return;
    }

    // Fixed SQL fragments + bound parameters only; the WHERE clause is
    // assembled from these constant pieces, never from user text.
    std::string where = "WHERE 1 = 1 ";
    std::vector<std::string> parameters;
    if (!params.includeInactive) where += "AND s.IsActive = 1 ";
    if (hasClassFilter) {
        where += "AND e.ClassId = CAST(? AS INT) ";
        parameters.push_back(std::to_string(classFilter));
    }
    if (!params.search.empty()) {
        where +=
            "AND (s.FullName LIKE ? ESCAPE '\\' "
            "OR s.FatherName LIKE ? ESCAPE '\\' "
            "OR s.RegistrationNumber LIKE ? ESCAPE '\\' "
            "OR s.ContactNumber LIKE ? ESCAPE '\\' "
            "OR u.LoginId LIKE ? ESCAPE '\\') ";
        const std::string pattern = likePattern(params.search);
        parameters.insert(parameters.end(), 5, pattern);
    }

    const std::string from =
        "FROM dbo.Students s "
        "LEFT JOIN dbo.Enrollments e "
        "  ON e.StudentId = s.Id AND e.Status = 'Active' "
        "LEFT JOIN dbo.Users u ON u.StudentId = s.Id ";

    long long total = 0;
    if (!runCount(db, res, "Student list count",
                  "SELECT COUNT(*) AS Total " + from + where, parameters,
                  total)) {
        return;
    }

    std::vector<std::string> pageParameters = parameters;
    pageParameters.push_back(std::to_string(params.offset()));
    pageParameters.push_back(std::to_string(params.pageSize));
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Student list",
                  std::string(kStudentSelect) + where +
                      "ORDER BY s.FullName, s.Id "
                      "OFFSET CAST(? AS INT) ROWS "
                      "FETCH NEXT CAST(? AS INT) ROWS ONLY",
                  pageParameters, rows)) {
        return;
    }

    json items = json::array();
    for (const DbRow& row : rows) items.push_back(studentJson(row));
    sendList(res, items, total, params);
}

// POST /api/admin/students
// Creates the student and their active enrollment in one transaction.
void createStudent(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    StudentInput input;
    std::string error;
    if (!readStudentInput(body, input, error)) {
        sendError(res, 400, error);
        return;
    }

    bool classFound = false, classActive = false;
    std::string classLabel;
    if (!lookupClass(db, res, input.classId, classFound, classActive,
                     classLabel)) {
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

    long long count = 0;
    if (!runCount(db, res, "Student registration check",
                  "SELECT COUNT(*) AS Total FROM dbo.Students "
                  "WHERE RegistrationNumber = ?",
                  {input.registrationNumber}, count)) {
        return;
    }
    if (count > 0) {
        sendError(res, 409,
                  "A student with this registration number already exists.");
        return;
    }
    if (!runCount(db, res, "Student roll check",
                  "SELECT COUNT(*) AS Total FROM dbo.Enrollments "
                  "WHERE ClassId = CAST(? AS INT) "
                  "AND RollNumber = CAST(? AS INT) AND Status = 'Active'",
                  {std::to_string(input.classId),
                   std::to_string(input.rollNumber)},
                  count)) {
        return;
    }
    if (count > 0) {
        sendError(res, 409,
                  "Roll number " + std::to_string(input.rollNumber) +
                      " is already used in class " + classLabel + ".");
        return;
    }

    // Student + enrollment atomically; the final SELECT returns the
    // new student id (SET NOCOUNT ON keeps earlier statements from
    // producing extra result sets).
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Student create",
                  "SET NOCOUNT ON; SET XACT_ABORT ON; "
                  "BEGIN TRANSACTION; "
                  "INSERT INTO dbo.Students (FullName, FatherName, "
                  "ContactNumber, Address, DateOfBirth, Gender, "
                  "RegistrationNumber, AdmissionDate) VALUES "
                  "(?, ?, NULLIF(?, ''), NULLIF(?, ''), "
                  "CAST(NULLIF(?, '') AS DATE), NULLIF(?, ''), ?, "
                  "CAST(NULLIF(?, '') AS DATE)); "
                  "DECLARE @StudentId INT = CAST(SCOPE_IDENTITY() AS INT); "
                  "INSERT INTO dbo.Enrollments (StudentId, ClassId, "
                  "RollNumber, Status, EnrolledOn) VALUES "
                  "(@StudentId, CAST(? AS INT), CAST(? AS INT), 'Active', "
                  "CAST(? AS DATE)); "
                  "COMMIT TRANSACTION; "
                  "SELECT @StudentId AS Id;",
                  {input.fullName, input.fatherName, input.contactNumber,
                   input.address, input.dateOfBirth, input.gender,
                   input.registrationNumber, input.admissionDate,
                   std::to_string(input.classId),
                   std::to_string(input.rollNumber), todayPkt()},
                  rows,
                  "A student with this registration number, or this roll "
                  "number in the class, already exists.")) {
        return;
    }
    const long long studentId = rows.empty() ? 0 : rows[0].at("Id").asInt();

    writeAudit(db, user.userId, "CreateStudent", "Student", studentId,
               {{"fullName", input.fullName},
                {"registrationNumber", input.registrationNumber},
                {"classId", input.classId},
                {"className", classLabel},
                {"rollNumber", input.rollNumber}});

    json item;
    bool found = false;
    if (!fetchStudent(db, res, studentId, item, found)) return;
    sendJson(res, 201,
             {{"message", "Student added successfully."}, {"student", item}});
}

// GET /api/admin/students/{id}
void getStudent(const Database& db, const httplib::Request& req,
                httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json item;
    bool found = false;
    if (!fetchStudent(db, res, id, item, found)) return;
    if (!found) {
        sendError(res, 404, "Student not found.");
        return;
    }
    sendJson(res, 200, {{"student", item}});
}

// PUT /api/admin/students/{id}
// Same body as create. Changing classId closes the old active
// enrollment (Status 'Left', EndedOn today) and opens a new one, so
// the student's class history is kept. Changing only the roll number
// updates the active enrollment in place.
void updateStudent(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    StudentInput input;
    std::string error;
    if (!readStudentInput(body, input, error)) {
        sendError(res, 400, error);
        return;
    }

    json existing;
    bool found = false;
    if (!fetchStudent(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Student not found.");
        return;
    }

    // Current active enrollment, if any.
    std::vector<DbRow> enrollmentRows;
    if (!runQuery(db, res, "Student enrollment lookup",
                  "SELECT Id AS Id, ClassId AS ClassId FROM dbo.Enrollments "
                  "WHERE StudentId = CAST(? AS INT) AND Status = 'Active'",
                  {std::to_string(id)}, enrollmentRows)) {
        return;
    }
    const bool hasEnrollment = !enrollmentRows.empty();
    const long long enrollmentId =
        hasEnrollment ? enrollmentRows[0].at("Id").asInt() : 0;
    const long long currentClassId =
        hasEnrollment ? enrollmentRows[0].at("ClassId").asInt() : 0;
    const bool classChanged = !hasEnrollment || currentClassId != input.classId;

    bool classFound = false, classActive = false;
    std::string classLabel;
    if (!lookupClass(db, res, input.classId, classFound, classActive,
                     classLabel)) {
        return;
    }
    if (!classFound) {
        sendError(res, 404, "Class not found.");
        return;
    }
    // Moving INTO an inactive class is not allowed, but editing a
    // student who is already in a class that later became inactive
    // (same classId) must keep working.
    if (classChanged && !classActive) {
        sendError(res, 409,
                  "Class " + classLabel +
                      " is inactive. A student cannot be moved into an "
                      "inactive class.");
        return;
    }

    long long count = 0;
    if (!runCount(db, res, "Student registration check",
                  "SELECT COUNT(*) AS Total FROM dbo.Students "
                  "WHERE RegistrationNumber = ? AND Id <> CAST(? AS INT)",
                  {input.registrationNumber, std::to_string(id)}, count)) {
        return;
    }
    if (count > 0) {
        sendError(res, 409,
                  "A student with this registration number already exists.");
        return;
    }
    if (!runCount(db, res, "Student roll check",
                  "SELECT COUNT(*) AS Total FROM dbo.Enrollments "
                  "WHERE ClassId = CAST(? AS INT) "
                  "AND RollNumber = CAST(? AS INT) AND Status = 'Active' "
                  "AND StudentId <> CAST(? AS INT)",
                  {std::to_string(input.classId),
                   std::to_string(input.rollNumber), std::to_string(id)},
                  count)) {
        return;
    }
    if (count > 0) {
        sendError(res, 409,
                  "Roll number " + std::to_string(input.rollNumber) +
                      " is already used in class " + classLabel + ".");
        return;
    }

    // One atomic batch: student row + enrollment change together.
    std::string sql =
        "SET NOCOUNT ON; SET XACT_ABORT ON; BEGIN TRANSACTION; "
        "UPDATE dbo.Students SET FullName = ?, FatherName = ?, "
        "ContactNumber = NULLIF(?, ''), Address = NULLIF(?, ''), "
        "DateOfBirth = CAST(NULLIF(?, '') AS DATE), "
        "Gender = NULLIF(?, ''), RegistrationNumber = ?, "
        "AdmissionDate = CAST(NULLIF(?, '') AS DATE) "
        "WHERE Id = CAST(? AS INT); ";
    std::vector<std::string> parameters = {
        input.fullName, input.fatherName, input.contactNumber, input.address,
        input.dateOfBirth, input.gender, input.registrationNumber,
        input.admissionDate, std::to_string(id)};

    if (!hasEnrollment) {
        // No active enrollment (e.g. it was closed earlier): open one.
        sql +=
            "INSERT INTO dbo.Enrollments (StudentId, ClassId, RollNumber, "
            "Status, EnrolledOn) VALUES (CAST(? AS INT), CAST(? AS INT), "
            "CAST(? AS INT), 'Active', CAST(? AS DATE)); ";
        parameters.insert(parameters.end(),
                          {std::to_string(id), std::to_string(input.classId),
                           std::to_string(input.rollNumber), todayPkt()});
    } else if (classChanged) {
        sql +=
            "UPDATE dbo.Enrollments SET Status = 'Left', "
            "EndedOn = CAST(? AS DATE) WHERE Id = CAST(? AS INT); "
            "INSERT INTO dbo.Enrollments (StudentId, ClassId, RollNumber, "
            "Status, EnrolledOn) VALUES (CAST(? AS INT), CAST(? AS INT), "
            "CAST(? AS INT), 'Active', CAST(? AS DATE)); ";
        parameters.insert(parameters.end(),
                          {todayPkt(), std::to_string(enrollmentId),
                           std::to_string(id), std::to_string(input.classId),
                           std::to_string(input.rollNumber), todayPkt()});
    } else {
        sql +=
            "UPDATE dbo.Enrollments SET RollNumber = CAST(? AS INT) "
            "WHERE Id = CAST(? AS INT); ";
        parameters.insert(parameters.end(),
                          {std::to_string(input.rollNumber),
                           std::to_string(enrollmentId)});
    }
    sql += "COMMIT TRANSACTION;";

    if (!runExecute(db, res, "Student update", sql, parameters,
                    "A student with this registration number, or this roll "
                    "number in the class, already exists.")) {
        return;
    }

    writeAudit(db, user.userId, "UpdateStudent", "Student", id,
               {{"fullName", input.fullName},
                {"registrationNumber", input.registrationNumber},
                {"classId", input.classId},
                {"className", classLabel},
                {"rollNumber", input.rollNumber},
                {"classChanged", classChanged && hasEnrollment}});

    json item;
    if (!fetchStudent(db, res, id, item, found)) return;
    sendJson(res, 200,
             {{"message", "Student updated successfully."}, {"student", item}});
}

// PUT /api/admin/students/{id}/status  {isActive: bool}
// Deactivating also disables the login account and revokes its
// sessions, so the student is logged out everywhere immediately.
// Reactivating only re-enables the student record: the login account
// stays disabled until the admin enables it separately in Accounts,
// so a reactivated student never silently regains access.
void setStudentStatus(const Database& db, const httplib::Request& req,
                      httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    bool isActive = false;
    std::string error;
    if (!boolField(body, "isActive", "isActive", /*required=*/true, false,
                   isActive, error)) {
        sendError(res, 400, error);
        return;
    }

    json existing;
    bool found = false;
    if (!fetchStudent(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Student not found.");
        return;
    }

    const std::string idText = std::to_string(id);
    if (isActive) {
        if (!runExecute(db, res, "Student reactivate",
                        "UPDATE dbo.Students SET IsActive = 1 "
                        "WHERE Id = CAST(? AS INT)",
                        {idText})) {
            return;
        }
    } else {
        // Person + login + sessions off, atomically.
        if (!runExecute(db, res, "Student deactivate",
                        "SET NOCOUNT ON; SET XACT_ABORT ON; "
                        "BEGIN TRANSACTION; "
                        "UPDATE dbo.Students SET IsActive = 0 "
                        "WHERE Id = CAST(? AS INT); "
                        "UPDATE dbo.Sessions SET RevokedAtUtc = "
                        "SYSUTCDATETIME() WHERE RevokedAtUtc IS NULL "
                        "AND UserId IN (SELECT Id FROM dbo.Users "
                        "WHERE StudentId = CAST(? AS INT)); "
                        "UPDATE dbo.Users SET IsActive = 0 "
                        "WHERE StudentId = CAST(? AS INT); "
                        "COMMIT TRANSACTION;",
                        {idText, idText, idText})) {
            return;
        }
    }

    writeAudit(db, user.userId,
               isActive ? "ReactivateStudent" : "DeactivateStudent",
               "Student", id,
               {{"fullName", existing["fullName"]},
                {"registrationNumber", existing["registrationNumber"]}});
    sendJson(res, 200,
             {{"message",
               isActive ? "Student reactivated. Their login account stays "
                          "disabled until you enable it in Accounts."
                        : "Student deactivated. Their login account has "
                          "also been disabled."}});
}

// DELETE /api/admin/students/{id}
// Hard delete only when nothing historical references the student.
// Otherwise 409: deactivate instead, so attendance/results/fees
// history is never destroyed.
void deleteStudent(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json existing;
    bool found = false;
    if (!fetchStudent(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Student not found.");
        return;
    }

    // History = attendance, results, fees, closed (non-active)
    // enrollments, and anything the student's login account created.
    const std::string idText = std::to_string(id);
    bool anyHistory = false;
    if (!hasHistory(db, res, "Student delete history check",
                    "SELECT "
                    "(SELECT COUNT(*) FROM dbo.Attendance "
                    " WHERE StudentId = CAST(? AS INT)) AS AttendanceCount, "
                    "(SELECT COUNT(*) FROM dbo.Results "
                    " WHERE StudentId = CAST(? AS INT)) AS ResultsCount, "
                    "(SELECT COUNT(*) FROM dbo.Fees "
                    " WHERE StudentId = CAST(? AS INT)) AS FeesCount, "
                    "(SELECT COUNT(*) FROM dbo.Enrollments "
                    " WHERE StudentId = CAST(? AS INT) "
                    " AND Status <> 'Active') AS OldEnrollments, "
                    "(SELECT COUNT(*) FROM dbo.Announcements "
                    " WHERE AuthorUserId IN (SELECT Id FROM dbo.Users "
                    "  WHERE StudentId = CAST(? AS INT))) AS Announcements, "
                    "(SELECT COUNT(*) FROM dbo.Holidays "
                    " WHERE CreatedByUserId IN (SELECT Id FROM dbo.Users "
                    "  WHERE StudentId = CAST(? AS INT))) AS Holidays, "
                    "(SELECT COUNT(*) FROM dbo.Payments "
                    " WHERE ReceivedByUserId IN (SELECT Id FROM dbo.Users "
                    "  WHERE StudentId = CAST(? AS INT))) AS Payments, "
                    "(SELECT COUNT(*) FROM dbo.TimetableFiles "
                    " WHERE UploadedByUserId IN (SELECT Id FROM dbo.Users "
                    "  WHERE StudentId = CAST(? AS INT))) AS TimetableFiles, "
                    "(SELECT COUNT(*) FROM dbo.AuditLog "
                    " WHERE UserId IN (SELECT Id FROM dbo.Users "
                    "  WHERE StudentId = CAST(? AS INT))) AS AuditRows",
                    {idText, idText, idText, idText, idText,
                     idText, idText, idText, idText},
                    anyHistory)) {
        return;
    }
    if (anyHistory) {
        sendError(res, 409,
                  "This student has history (attendance, results, fees or "
                  "past enrollments) and cannot be deleted. Deactivate "
                  "the student instead.");
        return;
    }

    // Clean delete: sessions, login account, enrollments, student.
    if (!runExecute(db, res, "Student delete",
                    "SET NOCOUNT ON; SET XACT_ABORT ON; "
                    "BEGIN TRANSACTION; "
                    "DELETE FROM dbo.Sessions WHERE UserId IN "
                    "(SELECT Id FROM dbo.Users "
                    " WHERE StudentId = CAST(? AS INT)); "
                    "DELETE FROM dbo.Users "
                    "WHERE StudentId = CAST(? AS INT); "
                    "DELETE FROM dbo.Enrollments "
                    "WHERE StudentId = CAST(? AS INT); "
                    "DELETE FROM dbo.Students WHERE Id = CAST(? AS INT); "
                    "COMMIT TRANSACTION;",
                    {idText, idText, idText, idText})) {
        return;
    }

    writeAudit(db, user.userId, "DeleteStudent", "Student", id,
               {{"fullName", existing["fullName"]},
                {"registrationNumber", existing["registrationNumber"]}});
    sendJson(res, 200, {{"message", "Student deleted successfully."}});
}

// ==================================================================
// Teachers
// ==================================================================

// assignmentCount and classNames are subqueries so the list needs no
// GROUP BY. classNames is the distinct class labels ("8-A, 9-A") the
// teacher is assigned to, or null when they have no assignment yet.
const char* kTeacherSelect =
    "SELECT t.Id AS Id, t.FullName AS FullName, "
    "t.ContactNumber AS ContactNumber, t.Email AS Email, "
    "t.Qualification AS Qualification, "
    "CONVERT(VARCHAR(10), t.JoiningDate, 23) AS JoiningDate, "
    "t.IsActive AS IsActive, "
    "u.LoginId AS LoginId, u.Id AS UserId, u.IsActive AS AccountIsActive, "
    "(SELECT COUNT(*) FROM dbo.TeacherAssignments ta "
    " WHERE ta.TeacherId = t.Id) AS AssignmentCount, "
    "(SELECT STRING_AGG(x.ClassName, ', ') FROM ("
    "   SELECT DISTINCT c.Name + '-' + sec.Name AS ClassName "
    "   FROM dbo.TeacherAssignments ta "
    "   JOIN dbo.Classes c ON c.Id = ta.ClassId "
    "   JOIN dbo.Sections sec ON sec.Id = c.SectionId "
    "   WHERE ta.TeacherId = t.Id) AS x) AS ClassNames "
    "FROM dbo.Teachers t "
    "LEFT JOIN dbo.Users u ON u.TeacherId = t.Id ";

json teacherJson(const DbRow& row) {
    return {{"id", row.at("Id").asInt()},
            {"fullName", row.at("FullName").value},
            {"contactNumber", textOrNull(row.at("ContactNumber"))},
            {"email", textOrNull(row.at("Email"))},
            {"qualification", textOrNull(row.at("Qualification"))},
            {"joiningDate", textOrNull(row.at("JoiningDate"))},
            {"isActive", row.at("IsActive").asBool(false)},
            {"loginId", textOrNull(row.at("LoginId"))},
            {"userId", intOrNull(row.at("UserId"))},
            {"accountIsActive", boolOrNull(row.at("AccountIsActive"))},
            {"assignmentCount", row.at("AssignmentCount").asInt()},
            {"classNames", textOrNull(row.at("ClassNames"))}};
}

bool fetchTeacher(const Database& db, httplib::Response& res, long long id,
                  json& item, bool& found) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher lookup",
                  std::string(kTeacherSelect) +
                      "WHERE t.Id = CAST(? AS INT)",
                  {std::to_string(id)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) item = teacherJson(rows[0]);
    return true;
}

struct TeacherInput {
    std::string fullName;
    std::string contactNumber;   // "" = store NULL
    std::string email;
    std::string qualification;
    std::string joiningDate;
};

// Simple email shape check: one @, something before it, and a dot in
// the domain part. Full RFC validation is not needed for a school
// contact field; this catches typos like a missing @ or domain.
bool looksLikeEmail(const std::string& email) {
    const size_t at = email.find('@');
    if (at == std::string::npos || at == 0 || at + 1 >= email.size()) {
        return false;
    }
    if (email.find('@', at + 1) != std::string::npos) return false;
    if (email.find(' ') != std::string::npos) return false;
    const size_t dot = email.find('.', at + 1);
    return dot != std::string::npos && dot + 1 < email.size();
}

bool readTeacherInput(const json& body, TeacherInput& input,
                      std::string& error) {
    if (!requiredText(body, "fullName", "Full name", 120, input.fullName,
                      error) ||
        !optionalText(body, "contactNumber", "Contact number", 30,
                      input.contactNumber, error) ||
        !optionalText(body, "email", "Email", 150, input.email, error) ||
        !optionalText(body, "qualification", "Qualification", 150,
                      input.qualification, error) ||
        !optionalDate(body, "joiningDate", "Joining date", input.joiningDate,
                      error)) {
        return false;
    }
    if (!input.email.empty() && !looksLikeEmail(input.email)) {
        error = "Email address is not valid.";
        return false;
    }
    return true;
}

// Duplicate email check (excluding the teacher being edited). SQL
// Server's default collation compares text case-insensitively, and
// UPPER() makes that explicit whatever the database collation is.
bool emailTaken(const Database& db, httplib::Response& res,
                const std::string& email, long long excludeTeacherId,
                bool& taken) {
    taken = false;
    if (email.empty()) return true;
    long long count = 0;
    if (!runCount(db, res, "Teacher email check",
                  "SELECT COUNT(*) AS Total FROM dbo.Teachers "
                  "WHERE Email IS NOT NULL AND UPPER(Email) = UPPER(?) "
                  "AND Id <> CAST(? AS INT)",
                  {email, std::to_string(excludeTeacherId)}, count)) {
        return false;
    }
    taken = count > 0;
    return true;
}

// GET /api/admin/teachers?search=&includeInactive=&page=&pageSize=
void listTeachers(const Database& db, const httplib::Request& req,
                  httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;

    const ListParams params = listParams(req);
    std::string where = "WHERE 1 = 1 ";
    std::vector<std::string> parameters;
    if (!params.includeInactive) where += "AND t.IsActive = 1 ";
    if (!params.search.empty()) {
        where +=
            "AND (t.FullName LIKE ? ESCAPE '\\' "
            "OR t.Email LIKE ? ESCAPE '\\' "
            "OR t.ContactNumber LIKE ? ESCAPE '\\' "
            "OR u.LoginId LIKE ? ESCAPE '\\') ";
        parameters.insert(parameters.end(), 4, likePattern(params.search));
    }

    long long total = 0;
    if (!runCount(db, res, "Teacher list count",
                  "SELECT COUNT(*) AS Total FROM dbo.Teachers t "
                  "LEFT JOIN dbo.Users u ON u.TeacherId = t.Id " +
                      where,
                  parameters, total)) {
        return;
    }

    std::vector<std::string> pageParameters = parameters;
    pageParameters.push_back(std::to_string(params.offset()));
    pageParameters.push_back(std::to_string(params.pageSize));
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher list",
                  std::string(kTeacherSelect) + where +
                      "ORDER BY t.FullName, t.Id "
                      "OFFSET CAST(? AS INT) ROWS "
                      "FETCH NEXT CAST(? AS INT) ROWS ONLY",
                  pageParameters, rows)) {
        return;
    }

    json items = json::array();
    for (const DbRow& row : rows) items.push_back(teacherJson(row));
    sendList(res, items, total, params);
}

// POST /api/admin/teachers
void createTeacher(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    TeacherInput input;
    std::string error;
    if (!readTeacherInput(body, input, error)) {
        sendError(res, 400, error);
        return;
    }

    bool taken = false;
    if (!emailTaken(db, res, input.email, 0, taken)) return;
    if (taken) {
        sendError(res, 409, "A teacher with this email already exists.");
        return;
    }

    // OUTPUT INSERTED.Id returns the new id in the same statement.
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher create",
                  "INSERT INTO dbo.Teachers (FullName, ContactNumber, "
                  "Email, Qualification, JoiningDate) "
                  "OUTPUT INSERTED.Id AS Id VALUES "
                  "(?, NULLIF(?, ''), NULLIF(?, ''), NULLIF(?, ''), "
                  "CAST(NULLIF(?, '') AS DATE))",
                  {input.fullName, input.contactNumber, input.email,
                   input.qualification, input.joiningDate},
                  rows, "A teacher with this email already exists.")) {
        return;
    }
    const long long teacherId = rows.empty() ? 0 : rows[0].at("Id").asInt();

    writeAudit(db, user.userId, "CreateTeacher", "Teacher", teacherId,
               {{"fullName", input.fullName},
                {"email", input.email.empty() ? json(nullptr)
                                              : json(input.email)}});

    json item;
    bool found = false;
    if (!fetchTeacher(db, res, teacherId, item, found)) return;
    sendJson(res, 201,
             {{"message", "Teacher added successfully."}, {"teacher", item}});
}

// GET /api/admin/teachers/{id}
void getTeacher(const Database& db, const httplib::Request& req,
                httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json item;
    bool found = false;
    if (!fetchTeacher(db, res, id, item, found)) return;
    if (!found) {
        sendError(res, 404, "Teacher not found.");
        return;
    }
    sendJson(res, 200, {{"teacher", item}});
}

// PUT /api/admin/teachers/{id}
void updateTeacher(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    TeacherInput input;
    std::string error;
    if (!readTeacherInput(body, input, error)) {
        sendError(res, 400, error);
        return;
    }

    json existing;
    bool found = false;
    if (!fetchTeacher(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Teacher not found.");
        return;
    }

    bool taken = false;
    if (!emailTaken(db, res, input.email, id, taken)) return;
    if (taken) {
        sendError(res, 409, "A teacher with this email already exists.");
        return;
    }

    if (!runExecute(db, res, "Teacher update",
                    "UPDATE dbo.Teachers SET FullName = ?, "
                    "ContactNumber = NULLIF(?, ''), Email = NULLIF(?, ''), "
                    "Qualification = NULLIF(?, ''), "
                    "JoiningDate = CAST(NULLIF(?, '') AS DATE) "
                    "WHERE Id = CAST(? AS INT)",
                    {input.fullName, input.contactNumber, input.email,
                     input.qualification, input.joiningDate,
                     std::to_string(id)},
                    "A teacher with this email already exists.")) {
        return;
    }

    writeAudit(db, user.userId, "UpdateTeacher", "Teacher", id,
               {{"fullName", input.fullName},
                {"email", input.email.empty() ? json(nullptr)
                                              : json(input.email)}});

    json item;
    if (!fetchTeacher(db, res, id, item, found)) return;
    sendJson(res, 200,
             {{"message", "Teacher updated successfully."}, {"teacher", item}});
}

// PUT /api/admin/teachers/{id}/status  {isActive: bool}
// Same login behaviour as students: deactivating disables the login
// account and revokes its sessions; reactivating re-enables only the
// teacher record (the account stays disabled until enabled in
// Accounts).
void setTeacherStatus(const Database& db, const httplib::Request& req,
                      httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    bool isActive = false;
    std::string error;
    if (!boolField(body, "isActive", "isActive", /*required=*/true, false,
                   isActive, error)) {
        sendError(res, 400, error);
        return;
    }

    json existing;
    bool found = false;
    if (!fetchTeacher(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Teacher not found.");
        return;
    }

    const std::string idText = std::to_string(id);
    if (isActive) {
        if (!runExecute(db, res, "Teacher reactivate",
                        "UPDATE dbo.Teachers SET IsActive = 1 "
                        "WHERE Id = CAST(? AS INT)",
                        {idText})) {
            return;
        }
    } else {
        if (!runExecute(db, res, "Teacher deactivate",
                        "SET NOCOUNT ON; SET XACT_ABORT ON; "
                        "BEGIN TRANSACTION; "
                        "UPDATE dbo.Teachers SET IsActive = 0 "
                        "WHERE Id = CAST(? AS INT); "
                        "UPDATE dbo.Sessions SET RevokedAtUtc = "
                        "SYSUTCDATETIME() WHERE RevokedAtUtc IS NULL "
                        "AND UserId IN (SELECT Id FROM dbo.Users "
                        "WHERE TeacherId = CAST(? AS INT)); "
                        "UPDATE dbo.Users SET IsActive = 0 "
                        "WHERE TeacherId = CAST(? AS INT); "
                        "COMMIT TRANSACTION;",
                        {idText, idText, idText})) {
            return;
        }
    }

    writeAudit(db, user.userId,
               isActive ? "ReactivateTeacher" : "DeactivateTeacher",
               "Teacher", id, {{"fullName", existing["fullName"]}});
    sendJson(res, 200,
             {{"message",
               isActive ? "Teacher reactivated. Their login account stays "
                          "disabled until you enable it in Accounts."
                        : "Teacher deactivated. Their login account has "
                          "also been disabled."}});
}

// DELETE /api/admin/teachers/{id}
// Hard delete only when the teacher has no assignments and no
// history; otherwise 409: deactivate instead.
void deleteTeacher(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json existing;
    bool found = false;
    if (!fetchTeacher(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Teacher not found.");
        return;
    }

    const std::string idText = std::to_string(id);
    bool anyHistory = false;
    if (!hasHistory(db, res, "Teacher delete history check",
                    "SELECT "
                    "(SELECT COUNT(*) FROM dbo.TeacherAssignments "
                    " WHERE TeacherId = CAST(? AS INT)) AS Assignments, "
                    "(SELECT COUNT(*) FROM dbo.Attendance "
                    " WHERE MarkedByTeacherId = CAST(? AS INT)) AS Attendance, "
                    "(SELECT COUNT(*) FROM dbo.Results "
                    " WHERE TeacherId = CAST(? AS INT)) AS Results, "
                    "(SELECT COUNT(*) FROM dbo.Quizzes "
                    " WHERE TeacherId = CAST(? AS INT)) AS Quizzes, "
                    "(SELECT COUNT(*) FROM dbo.Homework "
                    " WHERE TeacherId = CAST(? AS INT)) AS Homework, "
                    "(SELECT COUNT(*) FROM dbo.TimetableEntries "
                    " WHERE TeacherId = CAST(? AS INT)) AS Timetable, "
                    "(SELECT COUNT(*) FROM dbo.Announcements "
                    " WHERE AuthorUserId IN (SELECT Id FROM dbo.Users "
                    "  WHERE TeacherId = CAST(? AS INT))) AS Announcements, "
                    "(SELECT COUNT(*) FROM dbo.Holidays "
                    " WHERE CreatedByUserId IN (SELECT Id FROM dbo.Users "
                    "  WHERE TeacherId = CAST(? AS INT))) AS Holidays, "
                    "(SELECT COUNT(*) FROM dbo.Payments "
                    " WHERE ReceivedByUserId IN (SELECT Id FROM dbo.Users "
                    "  WHERE TeacherId = CAST(? AS INT))) AS Payments, "
                    "(SELECT COUNT(*) FROM dbo.TimetableFiles "
                    " WHERE UploadedByUserId IN (SELECT Id FROM dbo.Users "
                    "  WHERE TeacherId = CAST(? AS INT))) AS TimetableFiles, "
                    "(SELECT COUNT(*) FROM dbo.AuditLog "
                    " WHERE UserId IN (SELECT Id FROM dbo.Users "
                    "  WHERE TeacherId = CAST(? AS INT))) AS AuditRows",
                    {idText, idText, idText, idText, idText, idText,
                     idText, idText, idText, idText, idText},
                    anyHistory)) {
        return;
    }
    if (anyHistory) {
        sendError(res, 409,
                  "This teacher has assignments or history (attendance, "
                  "results, quizzes, homework or timetable) and cannot be "
                  "deleted. Deactivate the teacher instead.");
        return;
    }

    if (!runExecute(db, res, "Teacher delete",
                    "SET NOCOUNT ON; SET XACT_ABORT ON; "
                    "BEGIN TRANSACTION; "
                    "DELETE FROM dbo.Sessions WHERE UserId IN "
                    "(SELECT Id FROM dbo.Users "
                    " WHERE TeacherId = CAST(? AS INT)); "
                    "DELETE FROM dbo.Users "
                    "WHERE TeacherId = CAST(? AS INT); "
                    "DELETE FROM dbo.Teachers WHERE Id = CAST(? AS INT); "
                    "COMMIT TRANSACTION;",
                    {idText, idText, idText})) {
        return;
    }

    writeAudit(db, user.userId, "DeleteTeacher", "Teacher", id,
               {{"fullName", existing["fullName"]}});
    sendJson(res, 200, {{"message", "Teacher deleted successfully."}});
}

// ==================================================================
// Accounts (login IDs for students and teachers)
// ==================================================================

const char* kAccountSelect =
    "SELECT u.Id AS UserId, u.LoginId AS LoginId, u.Role AS Role, "
    "COALESCE(u.StudentId, u.TeacherId) AS PersonId, "
    "COALESCE(st.FullName, t.FullName, 'Administrator') AS PersonName, "
    "u.IsActive AS IsActive, "
    "u.MustChangePassword AS MustChangePassword, "
    "CONVERT(VARCHAR(19), u.CreatedAtUtc, 126) + 'Z' AS CreatedAtUtc "
    "FROM dbo.Users u "
    "LEFT JOIN dbo.Students st ON st.Id = u.StudentId "
    "LEFT JOIN dbo.Teachers t ON t.Id = u.TeacherId ";

json accountJson(const DbRow& row) {
    return {{"userId", row.at("UserId").asInt()},
            {"loginId", row.at("LoginId").value},
            {"role", row.at("Role").value},
            {"personId", intOrNull(row.at("PersonId"))},
            {"personName", row.at("PersonName").value},
            {"isActive", row.at("IsActive").asBool(false)},
            {"mustChangePassword", row.at("MustChangePassword").asBool(false)},
            {"createdAtUtc", row.at("CreatedAtUtc").value}};
}

bool fetchAccount(const Database& db, httplib::Response& res, long long userId,
                  json& item, bool& found) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Account lookup",
                  std::string(kAccountSelect) +
                      "WHERE u.Id = CAST(? AS INT)",
                  {std::to_string(userId)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) item = accountJson(rows[0]);
    return true;
}

// Login IDs: 3-80 characters of letters, digits, dot, underscore or
// hyphen (e.g. STU-001, teacher.ayesha). No spaces, so they are easy
// to type and to read out.
bool isValidLoginId(const std::string& loginId) {
    if (loginId.size() < 3 || loginId.size() > 80) return false;
    for (unsigned char c : loginId) {
        if (!std::isalnum(c) && c != '.' && c != '_' && c != '-') {
            return false;
        }
    }
    return true;
}

// Reads the optional temporaryPassword field. Absent/null/empty means
// "generate one for me" (supplied=false). A supplied password is used
// exactly as typed (never trimmed) and must pass the normal password
// rule. Returns false after filling error (caller sends 400).
bool readTemporaryPassword(const json& body, bool& supplied,
                           std::string& password, std::string& error) {
    supplied = false;
    password = "";
    const char* field = body.contains("password") ? "password"
                                                  : "temporaryPassword";
    if (!body.contains(field) || body[field].is_null()) {
        return true;
    }
    if (!body[field].is_string()) {
        error = "Password must be text.";
        return false;
    }
    password = body[field].get<std::string>();
    if (password.empty()) return true;  // empty = generate one
    const std::string ruleError = validateNewPassword(password);
    if (!ruleError.empty()) {
        error = ruleError;
        return false;
    }
    supplied = true;
    return true;
}

// GET /api/admin/accounts?search=&role=&page=&pageSize=
void listAccounts(const Database& db, const httplib::Request& req,
                  httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;

    const ListParams params = listParams(req);
    const std::string role = trim(req.get_param_value("role"));
    if (!role.empty() && role != "Admin" && role != "Teacher" &&
        role != "Student") {
        sendError(res, 400, "role must be Admin, Teacher or Student.");
        return;
    }

    std::string where = "WHERE 1 = 1 ";
    std::vector<std::string> parameters;
    if (!role.empty()) {
        where += "AND u.Role = ? ";
        parameters.push_back(role);
    }
    if (!params.search.empty()) {
        where +=
            "AND (u.LoginId LIKE ? ESCAPE '\\' "
            "OR st.FullName LIKE ? ESCAPE '\\' "
            "OR t.FullName LIKE ? ESCAPE '\\') ";
        parameters.insert(parameters.end(), 3, likePattern(params.search));
    }

    const std::string from =
        "FROM dbo.Users u "
        "LEFT JOIN dbo.Students st ON st.Id = u.StudentId "
        "LEFT JOIN dbo.Teachers t ON t.Id = u.TeacherId ";

    long long total = 0;
    if (!runCount(db, res, "Account list count",
                  "SELECT COUNT(*) AS Total " + from + where, parameters,
                  total)) {
        return;
    }

    std::vector<std::string> pageParameters = parameters;
    pageParameters.push_back(std::to_string(params.offset()));
    pageParameters.push_back(std::to_string(params.pageSize));
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Account list",
                  std::string(kAccountSelect) + where +
                      "ORDER BY CASE u.Role WHEN 'Admin' THEN 0 "
                      "WHEN 'Teacher' THEN 1 ELSE 2 END, u.LoginId "
                      "OFFSET CAST(? AS INT) ROWS "
                      "FETCH NEXT CAST(? AS INT) ROWS ONLY",
                  pageParameters, rows)) {
        return;
    }

    json items = json::array();
    for (const DbRow& row : rows) items.push_back(accountJson(row));
    sendList(res, items, total, params);
}

// POST /api/admin/accounts
// {personType: "Student"|"Teacher", personId, loginId,
//  temporaryPassword?}
// When temporaryPassword is omitted/empty the server generates one
// and returns it ONCE as top-level temporaryPassword; when the admin
// supplies it, temporaryPassword in the response is null. Either way
// only the PBKDF2-HMAC-SHA256 hash is stored and the user must change the
// password at first login.
void createAccount(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;

    json body;
    if (!parseBody(req, res, body)) return;

    std::string personType, loginId, error;
    long long personId = 0;
    if (!requiredText(body, "personType", "Person type", 20, personType,
                      error) ||
        !requiredId(body, "personId", "Person", personId, error) ||
        !requiredText(body, "loginId", "Login ID", 80, loginId, error)) {
        sendError(res, 400, error);
        return;
    }
    const std::string typeLower = toLower(personType);
    if (typeLower == "student") personType = "Student";
    else if (typeLower == "teacher") personType = "Teacher";
    else {
        sendError(res, 400, "Person type must be Student or Teacher.");
        return;
    }
    if (!isValidLoginId(loginId)) {
        sendError(res, 400,
                  "Login ID must be 3 to 80 characters using only "
                  "letters, numbers, dot, underscore or hyphen.");
        return;
    }

    bool passwordSupplied = false;
    std::string temporaryPassword;
    if (!readTemporaryPassword(body, passwordSupplied, temporaryPassword,
                               error)) {
        sendError(res, 400, error);
        return;
    }
    if (!passwordSupplied) temporaryPassword = generateTemporaryPassword();

    // The person must exist, be active, and not already have an
    // account. Table/column names below are fixed strings chosen by
    // personType, never user input.
    const bool isStudent = personType == "Student";
    const std::string personTable = isStudent ? "dbo.Students" : "dbo.Teachers";
    const std::string personColumn = isStudent ? "StudentId" : "TeacherId";

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Account person lookup",
                  "SELECT FullName AS FullName, IsActive AS IsActive FROM " +
                      personTable + " WHERE Id = CAST(? AS INT)",
                  {std::to_string(personId)}, rows)) {
        return;
    }
    if (rows.empty()) {
        sendError(res, 404, personType + " not found.");
        return;
    }
    const std::string personName = rows[0].at("FullName").value;
    if (!rows[0].at("IsActive").asBool(false)) {
        sendError(res, 409,
                  "Cannot create an account for an inactive " +
                      toLower(personType) + ". Reactivate " + personName +
                      " first.");
        return;
    }

    long long count = 0;
    if (!runCount(db, res, "Account exists check",
                  "SELECT COUNT(*) AS Total FROM dbo.Users WHERE " +
                      personColumn + " = CAST(? AS INT)",
                  {std::to_string(personId)}, count)) {
        return;
    }
    if (count > 0) {
        sendError(res, 409, personName + " already has a login account.");
        return;
    }
    if (!runCount(db, res, "Login ID check",
                  "SELECT COUNT(*) AS Total FROM dbo.Users "
                  "WHERE UPPER(LoginId) = UPPER(?)",
                  {loginId}, count)) {
        return;
    }
    if (count > 0) {
        sendError(res, 409,
                  "Login ID \"" + loginId + "\" is already taken.");
        return;
    }

    const std::string passwordHash = hashPassword(temporaryPassword);
    if (passwordHash.empty()) {
        sendError(res, 500, "Server error. Please try again.");
        return;
    }

    if (!runQuery(db, res, "Account create",
                  "INSERT INTO dbo.Users (LoginId, PasswordHash, Role, " +
                      personColumn +
                      ", MustChangePassword, IsActive) "
                      "OUTPUT INSERTED.Id AS Id VALUES "
                      "(?, ?, ?, CAST(? AS INT), 0, 1)",
                  {loginId, passwordHash, personType,
                   std::to_string(personId)},
                  rows,
                  "This Login ID is already taken, or the person already "
                  "has an account.")) {
        return;
    }
    const long long newUserId = rows.empty() ? 0 : rows[0].at("Id").asInt();

    // Audit details never contain the temporary password or its hash.
    writeAudit(db, user.userId, "CreateAccount", "User", newUserId,
               {{"loginId", loginId},
                {"role", personType},
                {"personId", personId},
                {"personName", personName}});

    json item;
    bool found = false;
    if (!fetchAccount(db, res, newUserId, item, found)) return;
    sendJson(res, 201,
             {{"message",
               "Account created. This password is permanent."},
              {"account", item},
              {"temporaryPassword",
               passwordSupplied ? json(nullptr) : json(temporaryPassword)}});
}

// POST /api/admin/accounts/{userId}/reset-password
// {temporaryPassword?} - same generate-and-return-once rule as create.
// Forces a password change at next login, clears any lockout, and
// revokes every session of that user.
void resetAccountPassword(const Database& db, const httplib::Request& req,
                          httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long userId = 0;
    if (!parsePathId(req, res, userId)) return;

    // Nobody changes their own password - not even the Admin.
    // The Admin only changes teacher/student passwords here.
    if (userId == user.userId) {
        sendError(res, 403,
                  "You cannot change your own password. Only teacher "
                  "and student passwords can be changed here.");
        return;
    }

    json body;
    if (!parseBody(req, res, body, /*allowEmpty=*/true)) return;
    bool passwordSupplied = false;
    std::string temporaryPassword, error;
    if (!readTemporaryPassword(body, passwordSupplied, temporaryPassword,
                               error)) {
        sendError(res, 400, error);
        return;
    }
    if (!passwordSupplied) temporaryPassword = generateTemporaryPassword();

    json existing;
    bool found = false;
    if (!fetchAccount(db, res, userId, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Account not found.");
        return;
    }

    const std::string passwordHash = hashPassword(temporaryPassword);
    if (passwordHash.empty()) {
        sendError(res, 500, "Server error. Please try again.");
        return;
    }

    const std::string userIdText = std::to_string(userId);
    if (!runExecute(db, res, "Account password reset",
                    "SET NOCOUNT ON; SET XACT_ABORT ON; "
                    "BEGIN TRANSACTION; "
                    "UPDATE dbo.Users SET PasswordHash = ?, "
                    "MustChangePassword = 0, FailedLoginCount = 0, "
                    "LockedUntilUtc = NULL WHERE Id = CAST(? AS INT); "
                    "UPDATE dbo.Sessions SET RevokedAtUtc = "
                    "SYSUTCDATETIME() WHERE UserId = CAST(? AS INT) "
                    "AND RevokedAtUtc IS NULL; "
                    "COMMIT TRANSACTION;",
                    {passwordHash, userIdText, userIdText})) {
        return;
    }

    writeAudit(db, user.userId, "ResetAccountPassword", "User", userId,
               {{"loginId", existing["loginId"]},
                {"personName", existing["personName"]}});

    json item;
    if (!fetchAccount(db, res, userId, item, found)) return;
    sendJson(res, 200,
             {{"message",
               "Password changed. This password is permanent."},
              {"account", item},
              {"temporaryPassword",
               passwordSupplied ? json(nullptr) : json(temporaryPassword)}});
}

// PUT /api/admin/accounts/{userId}/status  {isActive: bool}
// Disabling revokes the user's sessions immediately. Guards: an admin
// cannot disable their own account, and the last active Admin account
// cannot be disabled (the school must never lock itself out).
void setAccountStatus(const Database& db, const httplib::Request& req,
                      httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long userId = 0;
    if (!parsePathId(req, res, userId)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    bool isActive = false;
    std::string error;
    if (!boolField(body, "isActive", "isActive", /*required=*/true, false,
                   isActive, error)) {
        sendError(res, 400, error);
        return;
    }

    if (!isActive && userId == user.userId) {
        sendError(res, 403, "You cannot disable your own account.");
        return;
    }

    json existing;
    bool found = false;
    if (!fetchAccount(db, res, userId, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Account not found.");
        return;
    }

    if (!isActive && existing["role"] == "Admin" &&
        existing["isActive"] == true) {
        long long activeAdmins = 0;
        if (!runCount(db, res, "Active admin count",
                      "SELECT COUNT(*) AS Total FROM dbo.Users "
                      "WHERE Role = 'Admin' AND IsActive = 1",
                      {}, activeAdmins)) {
            return;
        }
        if (activeAdmins <= 1) {
            sendError(res, 409,
                      "Cannot disable the last active Admin account.");
            return;
        }
    }

    const std::string userIdText = std::to_string(userId);
    if (isActive) {
        // Enabling also clears any login lockout, so the user can log
        // in straight away instead of waiting out the lock.
        if (!runExecute(db, res, "Account enable",
                        "UPDATE dbo.Users SET IsActive = 1, "
                        "FailedLoginCount = 0, LockedUntilUtc = NULL "
                        "WHERE Id = CAST(? AS INT)",
                        {userIdText})) {
            return;
        }
    } else {
        if (!runExecute(db, res, "Account disable",
                        "SET NOCOUNT ON; SET XACT_ABORT ON; "
                        "BEGIN TRANSACTION; "
                        "UPDATE dbo.Users SET IsActive = 0 "
                        "WHERE Id = CAST(? AS INT); "
                        "UPDATE dbo.Sessions SET RevokedAtUtc = "
                        "SYSUTCDATETIME() WHERE UserId = CAST(? AS INT) "
                        "AND RevokedAtUtc IS NULL; "
                        "COMMIT TRANSACTION;",
                        {userIdText, userIdText})) {
            return;
        }
    }

    writeAudit(db, user.userId,
               isActive ? "EnableAccount" : "DisableAccount", "User", userId,
               {{"loginId", existing["loginId"]},
                {"personName", existing["personName"]}});
    sendJson(res, 200,
             {{"message", isActive ? "Account enabled."
                                    : "Account disabled. The user has been "
                                      "logged out everywhere."}});
}

// PUT /api/admin/students/{id}/password {password}
// PUT /api/admin/teachers/{id}/password {password}
// Only the Admin changes passwords, and only for students and
// teachers. Passwords are permanent (no forced change). Setting a
// new one logs that person out everywhere.
void setPersonPassword(const Database& db, const httplib::Request& req,
                       httplib::Response& res, bool isStudent) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long personId = 0;
    if (!parsePathId(req, res, personId)) return;
    json body;
    if (!parseBody(req, res, body)) return;
    std::string password, error;
    if (!requiredText(body, "password", "Password", 128, password,
                      error)) {
        sendError(res, 400, error);
        return;
    }
    const std::string ruleError = validateNewPassword(password);
    if (!ruleError.empty()) {
        sendError(res, 400, ruleError);
        return;
    }
    const std::string column = isStudent ? "StudentId" : "TeacherId";
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Person account lookup",
                  "SELECT Id AS Id, LoginId AS LoginId FROM dbo.Users "
                  "WHERE " + column + " = CAST(? AS INT)",
                  {std::to_string(personId)}, rows)) {
        return;
    }
    if (rows.empty()) {
        sendError(res, 404,
                  "This person has no login account yet. Create one "
                  "in Portal Accounts first.");
        return;
    }
    const long long userId = rows[0].at("Id").asInt();
    const std::string loginId = rows[0].at("LoginId").value;
    const std::string passwordHash = hashPassword(password);
    if (passwordHash.empty()) {
        sendError(res, 500, "Server error. Please try again.");
        return;
    }
    const std::string userIdText = std::to_string(userId);
    if (!runExecute(db, res, "Admin set person password",
                    "SET NOCOUNT ON; SET XACT_ABORT ON; "
                    "BEGIN TRANSACTION; "
                    "UPDATE dbo.Users SET PasswordHash = ?, "
                    "MustChangePassword = 0, FailedLoginCount = 0, "
                    "LockedUntilUtc = NULL WHERE Id = CAST(? AS INT); "
                    "UPDATE dbo.Sessions SET RevokedAtUtc = "
                    "SYSUTCDATETIME() WHERE UserId = CAST(? AS INT) "
                    "AND RevokedAtUtc IS NULL; "
                    "COMMIT TRANSACTION;",
                    {passwordHash, userIdText, userIdText})) {
        return;
    }
    writeAudit(db, user.userId, "AdminSetPassword", "User", userId,
               {{"loginId", loginId},
                {"personType", isStudent ? "Student" : "Teacher"},
                {"personId", personId}});
    sendJson(res, 200,
             {{"message",
               "Password changed for " + loginId +
                   ". This password is permanent."}});
}

}  // namespace

void registerAdminRoutes(httplib::Server& server, const Database& db) {
    // Route patterns are regexes (cpp-httplib). Id segments match any
    // single path segment ([^/]+) so parsePathId can answer 400 for a
    // non-numeric id instead of the generic 404.
    server.Get("/api/admin/dashboard",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   dashboard(db, req, res);
               });

    server.Get("/api/admin/students",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listStudents(db, req, res);
               });
    server.Post("/api/admin/students",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createStudent(db, req, res);
                });
    server.Get(R"(/api/admin/students/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   getStudent(db, req, res);
               });
    server.Put(R"(/api/admin/students/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   updateStudent(db, req, res);
               });
    server.Put(R"(/api/admin/students/([^/]+)/password)",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   setPersonPassword(db, req, res, /*isStudent=*/true);
               });
    server.Put(R"(/api/admin/students/([^/]+)/status)",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   setStudentStatus(db, req, res);
               });
    server.Delete(R"(/api/admin/students/([^/]+))",
                  [&db](const httplib::Request& req, httplib::Response& res) {
                      deleteStudent(db, req, res);
                  });

    server.Get("/api/admin/teachers",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listTeachers(db, req, res);
               });
    server.Post("/api/admin/teachers",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createTeacher(db, req, res);
                });
    server.Get(R"(/api/admin/teachers/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   getTeacher(db, req, res);
               });
    server.Put(R"(/api/admin/teachers/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   updateTeacher(db, req, res);
               });
    server.Put(R"(/api/admin/teachers/([^/]+)/password)",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   setPersonPassword(db, req, res, /*isStudent=*/false);
               });
    server.Put(R"(/api/admin/teachers/([^/]+)/status)",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   setTeacherStatus(db, req, res);
               });
    server.Delete(R"(/api/admin/teachers/([^/]+))",
                  [&db](const httplib::Request& req, httplib::Response& res) {
                      deleteTeacher(db, req, res);
                  });

    server.Get("/api/admin/accounts",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listAccounts(db, req, res);
               });
    server.Post("/api/admin/accounts",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createAccount(db, req, res);
                });
    server.Post(R"(/api/admin/accounts/([^/]+)/reset-password)",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    resetAccountPassword(db, req, res);
                });
    server.Put(R"(/api/admin/accounts/([^/]+)/status)",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   setAccountStatus(db, req, res);
               });

    // Classes, sections, subjects, class-subjects, teacher-assignments.
    registerAdminStructureRoutes(server, db);
}
