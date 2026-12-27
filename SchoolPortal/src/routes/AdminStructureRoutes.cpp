// Admin routes (people and structure): classes, sections, subjects, class-subjects
// and teacher assignments. (Dashboard, students, teachers and accounts
// live in AdminRoutes.cpp; shared helpers in AdminCommon.h.)
//
// Same rules as the other admin file: Admin role + CSRF on writes,
// parameterized SQL only, friendly 409s for duplicates/conflicts, and
// an AuditLog row for every change. A class is one class-section row
// (name "8" + section "A" displays as "8-A") for one academic year.

#include <string>
#include <vector>

#include "AdminCommon.h"

namespace {

using namespace admin;

// Small lookups shared by the handlers in this file. Each returns
// false after sending 500; found=false means the id does not exist.
bool lookupClassInfo(const Database& db, httplib::Response& res,
                     long long classId, bool& found, bool& isActive,
                     std::string& label) {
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

bool lookupTeacherInfo(const Database& db, httplib::Response& res,
                       long long teacherId, bool& found, bool& isActive,
                       std::string& name) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher lookup",
                  "SELECT FullName AS FullName, IsActive AS IsActive "
                  "FROM dbo.Teachers WHERE Id = CAST(? AS INT)",
                  {std::to_string(teacherId)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) {
        name = rows[0].at("FullName").value;
        isActive = rows[0].at("IsActive").asBool(false);
    }
    return true;
}

bool lookupSubjectInfo(const Database& db, httplib::Response& res,
                       long long subjectId, bool& found, bool& isActive,
                       std::string& name) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Subject lookup",
                  "SELECT Name AS Name, IsActive AS IsActive "
                  "FROM dbo.Subjects WHERE Id = CAST(? AS INT)",
                  {std::to_string(subjectId)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) {
        name = rows[0].at("Name").value;
        isActive = rows[0].at("IsActive").asBool(false);
    }
    return true;
}

// Reads a required {isActive: bool} status body. Returns false after
// sending 400.
bool readStatusBody(const httplib::Request& req, httplib::Response& res,
                    bool& isActive) {
    json body;
    if (!parseBody(req, res, body)) return false;
    std::string error;
    if (!boolField(body, "isActive", "isActive", /*required=*/true, false,
                   isActive, error)) {
        sendError(res, 400, error);
        return false;
    }
    return true;
}

// ==================================================================
// Classes
// ==================================================================

const char* kClassSelect =
    "SELECT c.Id AS Id, c.Name AS Name, c.SectionId AS SectionId, "
    "sec.Name AS SectionName, c.Name + '-' + sec.Name AS ClassName, "
    "c.AcademicYear AS AcademicYear, c.IsActive AS IsActive, "
    "(SELECT COUNT(*) FROM dbo.Enrollments e "
    " JOIN dbo.Students s ON s.Id = e.StudentId "
    " WHERE e.ClassId = c.Id AND e.Status = 'Active' "
    " AND s.IsActive = 1) AS StudentCount, "
    "ct.TeacherId AS ClassTeacherId, t.FullName AS ClassTeacherName "
    "FROM dbo.Classes c "
    "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
    "LEFT JOIN dbo.TeacherAssignments ct "
    "  ON ct.ClassId = c.Id AND ct.IsClassTeacher = 1 "
    "LEFT JOIN dbo.Teachers t ON t.Id = ct.TeacherId ";

json classJson(const DbRow& row) {
    return {{"id", row.at("Id").asInt()},
            {"name", row.at("Name").value},
            {"sectionId", row.at("SectionId").asInt()},
            {"sectionName", row.at("SectionName").value},
            {"className", row.at("ClassName").value},
            {"academicYear", row.at("AcademicYear").value},
            {"isActive", row.at("IsActive").asBool(false)},
            {"studentCount", row.at("StudentCount").asInt()},
            {"classTeacherName", textOrNull(row.at("ClassTeacherName"))},
            {"classTeacherId", intOrNull(row.at("ClassTeacherId"))}};
}

bool fetchClass(const Database& db, httplib::Response& res, long long id,
                json& item, bool& found) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Class lookup",
                  std::string(kClassSelect) + "WHERE c.Id = CAST(? AS INT)",
                  {std::to_string(id)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) item = classJson(rows[0]);
    return true;
}

struct ClassInput {
    std::string name;
    long long sectionId = 0;
    std::string academicYear;
};

// Academic year like 2026-27 or 2026-2027: four digits, a hyphen,
// then two or four digits.
bool isValidAcademicYear(const std::string& year) {
    if (year.size() != 7 && year.size() != 9) return false;
    if (year[4] != '-') return false;
    for (size_t i = 0; i < year.size(); ++i) {
        if (i == 4) continue;
        if (!std::isdigit(static_cast<unsigned char>(year[i]))) return false;
    }
    return true;
}

bool readClassInput(const json& body, ClassInput& input, std::string& error) {
    if (!requiredText(body, "name", "Class name", 30, input.name, error) ||
        !requiredId(body, "sectionId", "Section", input.sectionId, error) ||
        !requiredText(body, "academicYear", "Academic year", 20,
                      input.academicYear, error)) {
        return false;
    }
    if (!isValidAcademicYear(input.academicYear)) {
        error = "Academic year must look like 2026-27.";
        return false;
    }
    return true;
}

// Checks the section exists and the name+section+year combination is
// not already used (excluding the class being edited). Sends the
// error response itself; returns true when the input may be saved.
// label receives the display name, e.g. "8-A".
bool checkClassInput(const Database& db, httplib::Response& res,
                     const ClassInput& input, long long excludeClassId,
                     std::string& label) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Section lookup",
                  "SELECT Name AS Name FROM dbo.Sections "
                  "WHERE Id = CAST(? AS INT)",
                  {std::to_string(input.sectionId)}, rows)) {
        return false;
    }
    if (rows.empty()) {
        sendError(res, 404, "Section not found.");
        return false;
    }
    label = input.name + "-" + rows[0].at("Name").value;

    long long count = 0;
    if (!runCount(db, res, "Class duplicate check",
                  "SELECT COUNT(*) AS Total FROM dbo.Classes "
                  "WHERE UPPER(Name) = UPPER(?) "
                  "AND SectionId = CAST(? AS INT) AND AcademicYear = ? "
                  "AND Id <> CAST(? AS INT)",
                  {input.name, std::to_string(input.sectionId),
                   input.academicYear, std::to_string(excludeClassId)},
                  count)) {
        return false;
    }
    if (count > 0) {
        sendError(res, 409,
                  "Class " + label + " already exists for academic year " +
                      input.academicYear + ".");
        return false;
    }
    return true;
}

// GET /api/admin/classes?search=&includeInactive=&page=&pageSize=
void listClasses(const Database& db, const httplib::Request& req,
                 httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;

    const ListParams params = listParams(req);
    std::string where = "WHERE 1 = 1 ";
    std::vector<std::string> parameters;
    if (!params.includeInactive) where += "AND c.IsActive = 1 ";
    if (!params.search.empty()) {
        where +=
            "AND (c.Name LIKE ? ESCAPE '\\' "
            "OR sec.Name LIKE ? ESCAPE '\\' "
            "OR c.AcademicYear LIKE ? ESCAPE '\\' "
            "OR (c.Name + '-' + sec.Name) LIKE ? ESCAPE '\\') ";
        parameters.insert(parameters.end(), 4, likePattern(params.search));
    }

    long long total = 0;
    if (!runCount(db, res, "Class list count",
                  "SELECT COUNT(*) AS Total FROM dbo.Classes c "
                  "JOIN dbo.Sections sec ON sec.Id = c.SectionId " +
                      where,
                  parameters, total)) {
        return;
    }

    std::vector<std::string> pageParameters = parameters;
    pageParameters.push_back(std::to_string(params.offset()));
    pageParameters.push_back(std::to_string(params.pageSize));
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Class list",
                  std::string(kClassSelect) + where +
                      "ORDER BY c.AcademicYear DESC, c.Name, sec.Name, c.Id "
                      "OFFSET CAST(? AS INT) ROWS "
                      "FETCH NEXT CAST(? AS INT) ROWS ONLY",
                  pageParameters, rows)) {
        return;
    }

    json items = json::array();
    for (const DbRow& row : rows) items.push_back(classJson(row));
    sendList(res, items, total, params);
}

// POST /api/admin/classes
void createClass(const Database& db, const httplib::Request& req,
                 httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    ClassInput input;
    std::string error;
    if (!readClassInput(body, input, error)) {
        sendError(res, 400, error);
        return;
    }

    std::string label;
    if (!checkClassInput(db, res, input, 0, label)) return;

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Class create",
                  "INSERT INTO dbo.Classes (Name, SectionId, AcademicYear) "
                  "OUTPUT INSERTED.Id AS Id VALUES "
                  "(?, CAST(? AS INT), ?)",
                  {input.name, std::to_string(input.sectionId),
                   input.academicYear},
                  rows,
                  "This class already exists for the academic year.")) {
        return;
    }
    const long long classId = rows.empty() ? 0 : rows[0].at("Id").asInt();

    writeAudit(db, user.userId, "CreateClass", "Class", classId,
               {{"className", label}, {"academicYear", input.academicYear}});

    json item;
    bool found = false;
    if (!fetchClass(db, res, classId, item, found)) return;
    sendJson(res, 201,
             {{"message", "Class added successfully."}, {"class", item}});
}

// PUT /api/admin/classes/{id}
void updateClass(const Database& db, const httplib::Request& req,
                 httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    ClassInput input;
    std::string error;
    if (!readClassInput(body, input, error)) {
        sendError(res, 400, error);
        return;
    }

    json existing;
    bool found = false;
    if (!fetchClass(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Class not found.");
        return;
    }

    std::string label;
    if (!checkClassInput(db, res, input, id, label)) return;

    if (!runExecute(db, res, "Class update",
                    "UPDATE dbo.Classes SET Name = ?, "
                    "SectionId = CAST(? AS INT), AcademicYear = ? "
                    "WHERE Id = CAST(? AS INT)",
                    {input.name, std::to_string(input.sectionId),
                     input.academicYear, std::to_string(id)},
                    "This class already exists for the academic year.")) {
        return;
    }

    writeAudit(db, user.userId, "UpdateClass", "Class", id,
               {{"className", label}, {"academicYear", input.academicYear}});

    json item;
    if (!fetchClass(db, res, id, item, found)) return;
    sendJson(res, 200,
             {{"message", "Class updated successfully."}, {"class", item}});
}

// PUT /api/admin/classes/{id}/status  {isActive: bool}
void setClassStatus(const Database& db, const httplib::Request& req,
                    httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;
    bool isActive = false;
    if (!readStatusBody(req, res, isActive)) return;

    json existing;
    bool found = false;
    if (!fetchClass(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Class not found.");
        return;
    }

    if (!runExecute(db, res, "Class status",
                    "UPDATE dbo.Classes SET IsActive = CAST(? AS BIT) "
                    "WHERE Id = CAST(? AS INT)",
                    {isActive ? "1" : "0", std::to_string(id)})) {
        return;
    }

    writeAudit(db, user.userId,
               isActive ? "ReactivateClass" : "DeactivateClass", "Class", id,
               {{"className", existing["className"]},
                {"academicYear", existing["academicYear"]}});
    sendJson(res, 200,
             {{"message", isActive ? "Class reactivated."
                                    : "Class deactivated."}});
}

// DELETE /api/admin/classes/{id}
// Only a class nothing references yet can be deleted; otherwise 409:
// deactivate instead.
void deleteClass(const Database& db, const httplib::Request& req,
                 httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json existing;
    bool found = false;
    if (!fetchClass(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Class not found.");
        return;
    }

    const std::string idText = std::to_string(id);
    bool anyHistory = false;
    if (!hasHistory(db, res, "Class delete history check",
                    "SELECT "
                    "(SELECT COUNT(*) FROM dbo.Enrollments "
                    " WHERE ClassId = CAST(? AS INT)) AS Enrollments, "
                    "(SELECT COUNT(*) FROM dbo.ClassSubjects "
                    " WHERE ClassId = CAST(? AS INT)) AS ClassSubjects, "
                    "(SELECT COUNT(*) FROM dbo.TeacherAssignments "
                    " WHERE ClassId = CAST(? AS INT)) AS Assignments, "
                    "(SELECT COUNT(*) FROM dbo.Attendance "
                    " WHERE ClassId = CAST(? AS INT)) AS Attendance, "
                    "(SELECT COUNT(*) FROM dbo.Holidays "
                    " WHERE ClassId = CAST(? AS INT)) AS Holidays, "
                    "(SELECT COUNT(*) FROM dbo.Announcements "
                    " WHERE ClassId = CAST(? AS INT)) AS Announcements, "
                    "(SELECT COUNT(*) FROM dbo.Homework "
                    " WHERE ClassId = CAST(? AS INT)) AS Homework, "
                    "(SELECT COUNT(*) FROM dbo.Quizzes "
                    " WHERE ClassId = CAST(? AS INT)) AS Quizzes, "
                    "(SELECT COUNT(*) FROM dbo.TimetableEntries "
                    " WHERE ClassId = CAST(? AS INT)) AS Timetable, "
                    "(SELECT COUNT(*) FROM dbo.TimetableFiles "
                    " WHERE ClassId = CAST(? AS INT)) AS TimetableFiles",
                    {idText, idText, idText, idText, idText,
                     idText, idText, idText, idText, idText},
                    anyHistory)) {
        return;
    }
    if (anyHistory) {
        sendError(res, 409,
                  "This class is in use (students, subjects, assignments "
                  "or history) and cannot be deleted. Deactivate the "
                  "class instead.");
        return;
    }

    if (!runExecute(db, res, "Class delete",
                    "DELETE FROM dbo.Classes WHERE Id = CAST(? AS INT)",
                    {idText})) {
        return;
    }

    writeAudit(db, user.userId, "DeleteClass", "Class", id,
               {{"className", existing["className"]},
                {"academicYear", existing["academicYear"]}});
    sendJson(res, 200, {{"message", "Class deleted successfully."}});
}

// ==================================================================
// Sections
// ==================================================================

const char* kSectionSelect =
    "SELECT sec.Id AS Id, sec.Name AS Name, sec.IsActive AS IsActive, "
    "(SELECT COUNT(*) FROM dbo.Classes c WHERE c.SectionId = sec.Id) "
    "AS ClassCount "
    "FROM dbo.Sections sec ";

json sectionJson(const DbRow& row) {
    return {{"id", row.at("Id").asInt()},
            {"name", row.at("Name").value},
            {"isActive", row.at("IsActive").asBool(false)},
            {"classCount", row.at("ClassCount").asInt()}};
}

bool fetchSection(const Database& db, httplib::Response& res, long long id,
                  json& item, bool& found) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Section lookup",
                  std::string(kSectionSelect) +
                      "WHERE sec.Id = CAST(? AS INT)",
                  {std::to_string(id)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) item = sectionJson(rows[0]);
    return true;
}

// Duplicate section name check, case-insensitive ("a" clashes with
// the existing "A"), excluding the section being edited.
bool sectionNameTaken(const Database& db, httplib::Response& res,
                      const std::string& name, long long excludeId,
                      bool& taken) {
    long long count = 0;
    if (!runCount(db, res, "Section duplicate check",
                  "SELECT COUNT(*) AS Total FROM dbo.Sections "
                  "WHERE UPPER(Name) = UPPER(?) AND Id <> CAST(? AS INT)",
                  {name, std::to_string(excludeId)}, count)) {
        return false;
    }
    taken = count > 0;
    return true;
}

// GET /api/admin/sections?search=&includeInactive=&page=&pageSize=
void listSections(const Database& db, const httplib::Request& req,
                  httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;

    const ListParams params = listParams(req);
    std::string where = "WHERE 1 = 1 ";
    std::vector<std::string> parameters;
    if (!params.includeInactive) where += "AND sec.IsActive = 1 ";
    if (!params.search.empty()) {
        where += "AND sec.Name LIKE ? ESCAPE '\\' ";
        parameters.push_back(likePattern(params.search));
    }

    long long total = 0;
    if (!runCount(db, res, "Section list count",
                  "SELECT COUNT(*) AS Total FROM dbo.Sections sec " + where,
                  parameters, total)) {
        return;
    }

    std::vector<std::string> pageParameters = parameters;
    pageParameters.push_back(std::to_string(params.offset()));
    pageParameters.push_back(std::to_string(params.pageSize));
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Section list",
                  std::string(kSectionSelect) + where +
                      "ORDER BY sec.Name, sec.Id "
                      "OFFSET CAST(? AS INT) ROWS "
                      "FETCH NEXT CAST(? AS INT) ROWS ONLY",
                  pageParameters, rows)) {
        return;
    }

    json items = json::array();
    for (const DbRow& row : rows) items.push_back(sectionJson(row));
    sendList(res, items, total, params);
}

// POST /api/admin/sections  {name}
void createSection(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    std::string name, error;
    if (!requiredText(body, "name", "Section name", 20, name, error)) {
        sendError(res, 400, error);
        return;
    }

    bool taken = false;
    if (!sectionNameTaken(db, res, name, 0, taken)) return;
    if (taken) {
        sendError(res, 409, "Section \"" + name + "\" already exists.");
        return;
    }

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Section create",
                  "INSERT INTO dbo.Sections (Name) "
                  "OUTPUT INSERTED.Id AS Id VALUES (?)",
                  {name}, rows, "This section already exists.")) {
        return;
    }
    const long long sectionId = rows.empty() ? 0 : rows[0].at("Id").asInt();

    writeAudit(db, user.userId, "CreateSection", "Section", sectionId,
               {{"name", name}});

    json item;
    bool found = false;
    if (!fetchSection(db, res, sectionId, item, found)) return;
    sendJson(res, 201,
             {{"message", "Section added successfully."}, {"section", item}});
}

// PUT /api/admin/sections/{id}  {name}
void updateSection(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    std::string name, error;
    if (!requiredText(body, "name", "Section name", 20, name, error)) {
        sendError(res, 400, error);
        return;
    }

    json existing;
    bool found = false;
    if (!fetchSection(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Section not found.");
        return;
    }

    bool taken = false;
    if (!sectionNameTaken(db, res, name, id, taken)) return;
    if (taken) {
        sendError(res, 409, "Section \"" + name + "\" already exists.");
        return;
    }

    if (!runExecute(db, res, "Section update",
                    "UPDATE dbo.Sections SET Name = ? "
                    "WHERE Id = CAST(? AS INT)",
                    {name, std::to_string(id)},
                    "This section already exists.")) {
        return;
    }

    writeAudit(db, user.userId, "UpdateSection", "Section", id,
               {{"name", name}});

    json item;
    if (!fetchSection(db, res, id, item, found)) return;
    sendJson(res, 200,
             {{"message", "Section updated successfully."}, {"section", item}});
}

// PUT /api/admin/sections/{id}/status  {isActive: bool}
void setSectionStatus(const Database& db, const httplib::Request& req,
                      httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;
    bool isActive = false;
    if (!readStatusBody(req, res, isActive)) return;

    json existing;
    bool found = false;
    if (!fetchSection(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Section not found.");
        return;
    }

    if (!runExecute(db, res, "Section status",
                    "UPDATE dbo.Sections SET IsActive = CAST(? AS BIT) "
                    "WHERE Id = CAST(? AS INT)",
                    {isActive ? "1" : "0", std::to_string(id)})) {
        return;
    }

    writeAudit(db, user.userId,
               isActive ? "ReactivateSection" : "DeactivateSection",
               "Section", id, {{"name", existing["name"]}});
    sendJson(res, 200,
             {{"message", isActive ? "Section reactivated."
                                    : "Section deactivated."}});
}

// DELETE /api/admin/sections/{id}
// 409 while any class uses the section: deactivate instead.
void deleteSection(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json existing;
    bool found = false;
    if (!fetchSection(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Section not found.");
        return;
    }

    long long classCount = 0;
    if (!runCount(db, res, "Section delete check",
                  "SELECT COUNT(*) AS Total FROM dbo.Classes "
                  "WHERE SectionId = CAST(? AS INT)",
                  {std::to_string(id)}, classCount)) {
        return;
    }
    if (classCount > 0) {
        sendError(res, 409,
                  "This section is used by " + std::to_string(classCount) +
                      (classCount == 1 ? " class" : " classes") +
                      " and cannot be deleted. Deactivate the section "
                      "instead.");
        return;
    }

    if (!runExecute(db, res, "Section delete",
                    "DELETE FROM dbo.Sections WHERE Id = CAST(? AS INT)",
                    {std::to_string(id)})) {
        return;
    }

    writeAudit(db, user.userId, "DeleteSection", "Section", id,
               {{"name", existing["name"]}});
    sendJson(res, 200, {{"message", "Section deleted successfully."}});
}

// ==================================================================
// Subjects
// ==================================================================

const char* kSubjectSelect =
    "SELECT sub.Id AS Id, sub.Name AS Name, "
    "sub.IsActive AS IsActive, "
    "(SELECT COUNT(*) FROM dbo.ClassSubjects cs "
    " WHERE cs.SubjectId = sub.Id) AS ClassCount "
    "FROM dbo.Subjects sub ";

json subjectJson(const DbRow& row) {
    return {{"id", row.at("Id").asInt()},
            {"name", row.at("Name").value},
            {"isActive", row.at("IsActive").asBool(false)},
            {"classCount", row.at("ClassCount").asInt()}};
}

bool fetchSubject(const Database& db, httplib::Response& res, long long id,
                  json& item, bool& found) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Subject lookup",
                  std::string(kSubjectSelect) +
                      "WHERE sub.Id = CAST(? AS INT)",
                  {std::to_string(id)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) item = subjectJson(rows[0]);
    return true;
}

struct SubjectInput {
    std::string name;  // subjects have no code - name only
};

bool readSubjectInput(const json& body, SubjectInput& input,
                      std::string& error) {
    return requiredText(body, "name", "Subject name", 100, input.name,
                        error);
}

bool subjectNameTaken(const Database& db, httplib::Response& res,
                      const std::string& name, long long excludeId,
                      bool& taken) {
    long long count = 0;
    if (!runCount(db, res, "Subject duplicate check",
                  "SELECT COUNT(*) AS Total FROM dbo.Subjects "
                  "WHERE UPPER(Name) = UPPER(?) AND Id <> CAST(? AS INT)",
                  {name, std::to_string(excludeId)}, count)) {
        return false;
    }
    taken = count > 0;
    return true;
}

// GET /api/admin/subjects?search=&includeInactive=&page=&pageSize=
void listSubjects(const Database& db, const httplib::Request& req,
                  httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;

    const ListParams params = listParams(req);
    std::string where = "WHERE 1 = 1 ";
    std::vector<std::string> parameters;
    if (!params.includeInactive) where += "AND sub.IsActive = 1 ";
    if (!params.search.empty()) {
        where +=
            "AND sub.Name LIKE ? ESCAPE '\\' ";
        parameters.push_back(likePattern(params.search));
    }

    long long total = 0;
    if (!runCount(db, res, "Subject list count",
                  "SELECT COUNT(*) AS Total FROM dbo.Subjects sub " + where,
                  parameters, total)) {
        return;
    }

    std::vector<std::string> pageParameters = parameters;
    pageParameters.push_back(std::to_string(params.offset()));
    pageParameters.push_back(std::to_string(params.pageSize));
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Subject list",
                  std::string(kSubjectSelect) + where +
                      "ORDER BY sub.Name, sub.Id "
                      "OFFSET CAST(? AS INT) ROWS "
                      "FETCH NEXT CAST(? AS INT) ROWS ONLY",
                  pageParameters, rows)) {
        return;
    }

    json items = json::array();
    for (const DbRow& row : rows) items.push_back(subjectJson(row));
    sendList(res, items, total, params);
}

// POST /api/admin/subjects  {name}
void createSubject(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    SubjectInput input;
    std::string error;
    if (!readSubjectInput(body, input, error)) {
        sendError(res, 400, error);
        return;
    }

    bool taken = false;
    if (!subjectNameTaken(db, res, input.name, 0, taken)) return;
    if (taken) {
        sendError(res, 409,
                  "A subject named \"" + input.name +
                      "\" already exists.");
        return;
    }

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Subject create",
                  "INSERT INTO dbo.Subjects (Name) "
                  "OUTPUT INSERTED.Id AS Id VALUES (?)",
                  {input.name}, rows,
                  "A subject with this name already exists.")) {
        return;
    }
    const long long subjectId = rows.empty() ? 0 : rows[0].at("Id").asInt();

    writeAudit(db, user.userId, "CreateSubject", "Subject", subjectId,
               {{"name", input.name}});

    json item;
    bool found = false;
    if (!fetchSubject(db, res, subjectId, item, found)) return;
    sendJson(res, 201,
             {{"message", "Subject added successfully."}, {"subject", item}});
}

// PUT /api/admin/subjects/{id}  {name}
void updateSubject(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    SubjectInput input;
    std::string error;
    if (!readSubjectInput(body, input, error)) {
        sendError(res, 400, error);
        return;
    }

    json existing;
    bool found = false;
    if (!fetchSubject(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Subject not found.");
        return;
    }

    bool taken = false;
    if (!subjectNameTaken(db, res, input.name, id, taken)) return;
    if (taken) {
        sendError(res, 409,
                  "A subject named \"" + input.name +
                      "\" already exists.");
        return;
    }

    if (!runExecute(db, res, "Subject update",
                    "UPDATE dbo.Subjects SET Name = ? "
                    "WHERE Id = CAST(? AS INT)",
                    {input.name, std::to_string(id)},
                    "A subject with this name already exists.")) {
        return;
    }

    writeAudit(db, user.userId, "UpdateSubject", "Subject", id,
               {{"name", input.name}});

    json item;
    if (!fetchSubject(db, res, id, item, found)) return;
    sendJson(res, 200,
             {{"message", "Subject updated successfully."}, {"subject", item}});
}

// PUT /api/admin/subjects/{id}/status  {isActive: bool}
void setSubjectStatus(const Database& db, const httplib::Request& req,
                      httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;
    bool isActive = false;
    if (!readStatusBody(req, res, isActive)) return;

    json existing;
    bool found = false;
    if (!fetchSubject(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Subject not found.");
        return;
    }

    if (!runExecute(db, res, "Subject status",
                    "UPDATE dbo.Subjects SET IsActive = CAST(? AS BIT) "
                    "WHERE Id = CAST(? AS INT)",
                    {isActive ? "1" : "0", std::to_string(id)})) {
        return;
    }

    writeAudit(db, user.userId,
               isActive ? "ReactivateSubject" : "DeactivateSubject",
               "Subject", id,
               {{"name", existing["name"]}, {"code", existing["code"]}});
    sendJson(res, 200,
             {{"message", isActive ? "Subject reactivated."
                                    : "Subject deactivated."}});
}

// DELETE /api/admin/subjects/{id}
// 409 while anything references the subject: deactivate instead.
void deleteSubject(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json existing;
    bool found = false;
    if (!fetchSubject(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Subject not found.");
        return;
    }

    const std::string idText = std::to_string(id);
    bool anyHistory = false;
    if (!hasHistory(db, res, "Subject delete history check",
                    "SELECT "
                    "(SELECT COUNT(*) FROM dbo.ClassSubjects "
                    " WHERE SubjectId = CAST(? AS INT)) AS ClassSubjects, "
                    "(SELECT COUNT(*) FROM dbo.TeacherAssignments "
                    " WHERE SubjectId = CAST(? AS INT)) AS Assignments, "
                    "(SELECT COUNT(*) FROM dbo.Homework "
                    " WHERE SubjectId = CAST(? AS INT)) AS Homework, "
                    "(SELECT COUNT(*) FROM dbo.Quizzes "
                    " WHERE SubjectId = CAST(? AS INT)) AS Quizzes, "
                    "(SELECT COUNT(*) FROM dbo.Results "
                    " WHERE SubjectId = CAST(? AS INT)) AS Results, "
                    "(SELECT COUNT(*) FROM dbo.TimetableEntries "
                    " WHERE SubjectId = CAST(? AS INT)) AS Timetable",
                    {idText, idText, idText, idText, idText, idText},
                    anyHistory)) {
        return;
    }
    if (anyHistory) {
        sendError(res, 409,
                  "This subject is in use (linked to classes, assigned "
                  "to teachers, or has homework/quizzes/results) and "
                  "cannot be deleted. Deactivate the subject instead.");
        return;
    }

    if (!runExecute(db, res, "Subject delete",
                    "DELETE FROM dbo.Subjects WHERE Id = CAST(? AS INT)",
                    {idText})) {
        return;
    }

    writeAudit(db, user.userId, "DeleteSubject", "Subject", id,
               {{"name", existing["name"]}, {"code", existing["code"]}});
    sendJson(res, 200, {{"message", "Subject deleted successfully."}});
}

// ==================================================================
// Class-subjects (which subjects a class studies)
// ==================================================================

const char* kClassSubjectSelect =
    "SELECT cs.Id AS Id, cs.ClassId AS ClassId, "
    "c.Name + '-' + sec.Name AS ClassName, cs.SubjectId AS SubjectId, "
    "sub.Name AS SubjectName "
    "FROM dbo.ClassSubjects cs "
    "JOIN dbo.Classes c ON c.Id = cs.ClassId "
    "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
    "JOIN dbo.Subjects sub ON sub.Id = cs.SubjectId ";

json classSubjectJson(const DbRow& row) {
    return {{"id", row.at("Id").asInt()},
            {"classId", row.at("ClassId").asInt()},
            {"className", row.at("ClassName").value},
            {"subjectId", row.at("SubjectId").asInt()},
            {"subjectName", row.at("SubjectName").value}};
}

bool fetchClassSubject(const Database& db, httplib::Response& res,
                       long long id, json& item, bool& found) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Class-subject lookup",
                  std::string(kClassSubjectSelect) +
                      "WHERE cs.Id = CAST(? AS INT)",
                  {std::to_string(id)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) item = classSubjectJson(rows[0]);
    return true;
}

// GET /api/admin/class-subjects?classId=&search=&page=&pageSize=
void listClassSubjects(const Database& db, const httplib::Request& req,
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

    std::string where = "WHERE 1 = 1 ";
    std::vector<std::string> parameters;
    if (hasClassFilter) {
        where += "AND cs.ClassId = CAST(? AS INT) ";
        parameters.push_back(std::to_string(classFilter));
    }
    if (!params.search.empty()) {
        where +=
            "AND (sub.Name LIKE ? ESCAPE '\\' "
                        "OR (c.Name + '-' + sec.Name) LIKE ? ESCAPE '\\') ";
        parameters.insert(parameters.end(), 2, likePattern(params.search));
    }

    const std::string from =
        "FROM dbo.ClassSubjects cs "
        "JOIN dbo.Classes c ON c.Id = cs.ClassId "
        "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
        "JOIN dbo.Subjects sub ON sub.Id = cs.SubjectId ";

    long long total = 0;
    if (!runCount(db, res, "Class-subject list count",
                  "SELECT COUNT(*) AS Total " + from + where, parameters,
                  total)) {
        return;
    }

    std::vector<std::string> pageParameters = parameters;
    pageParameters.push_back(std::to_string(params.offset()));
    pageParameters.push_back(std::to_string(params.pageSize));
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Class-subject list",
                  std::string(kClassSubjectSelect) + where +
                      "ORDER BY ClassName, SubjectName, cs.Id "
                      "OFFSET CAST(? AS INT) ROWS "
                      "FETCH NEXT CAST(? AS INT) ROWS ONLY",
                  pageParameters, rows)) {
        return;
    }

    json items = json::array();
    for (const DbRow& row : rows) items.push_back(classSubjectJson(row));
    sendList(res, items, total, params);
}

// POST /api/admin/class-subjects  {classId, subjectId}
void createClassSubject(const Database& db, const httplib::Request& req,
                        httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    long long classId = 0, subjectId = 0;
    std::string error;
    if (!requiredId(body, "classId", "Class", classId, error) ||
        !requiredId(body, "subjectId", "Subject", subjectId, error)) {
        sendError(res, 400, error);
        return;
    }

    bool classFound = false, classActive = false;
    std::string classLabel;
    if (!lookupClassInfo(db, res, classId, classFound, classActive,
                         classLabel)) {
        return;
    }
    if (!classFound) {
        sendError(res, 404, "Class not found.");
        return;
    }
    bool subjectFound = false, subjectActive = false;
    std::string subjectName;
    if (!lookupSubjectInfo(db, res, subjectId, subjectFound, subjectActive,
                           subjectName)) {
        return;
    }
    if (!subjectFound) {
        sendError(res, 404, "Subject not found.");
        return;
    }
    if (!classActive) {
        sendError(res, 409,
                  "Class " + classLabel +
                      " is inactive. Subjects cannot be linked to an "
                      "inactive class.");
        return;
    }
    if (!subjectActive) {
        sendError(res, 409,
                  "Subject " + subjectName +
                      " is inactive. Reactivate it before linking it to "
                      "a class.");
        return;
    }

    long long count = 0;
    if (!runCount(db, res, "Class-subject duplicate check",
                  "SELECT COUNT(*) AS Total FROM dbo.ClassSubjects "
                  "WHERE ClassId = CAST(? AS INT) "
                  "AND SubjectId = CAST(? AS INT)",
                  {std::to_string(classId), std::to_string(subjectId)},
                  count)) {
        return;
    }
    if (count > 0) {
        sendError(res, 409,
                  subjectName + " is already linked to class " +
                      classLabel + ".");
        return;
    }

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Class-subject create",
                  "INSERT INTO dbo.ClassSubjects (ClassId, SubjectId) "
                  "OUTPUT INSERTED.Id AS Id VALUES "
                  "(CAST(? AS INT), CAST(? AS INT))",
                  {std::to_string(classId), std::to_string(subjectId)}, rows,
                  "This subject is already linked to this class.")) {
        return;
    }
    const long long linkId = rows.empty() ? 0 : rows[0].at("Id").asInt();

    writeAudit(db, user.userId, "CreateClassSubject", "ClassSubject", linkId,
               {{"classId", classId},
                {"className", classLabel},
                {"subjectId", subjectId},
                {"subjectName", subjectName}});

    json item;
    bool found = false;
    if (!fetchClassSubject(db, res, linkId, item, found)) return;
    sendJson(res, 201,
             {{"message", "Subject linked to class " + classLabel + "."},
              {"classSubject", item}});
}

// DELETE /api/admin/class-subjects/{id}
// Refused while a teacher assignment or timetable entry uses this
// subject in this class; those must be removed first.
void deleteClassSubject(const Database& db, const httplib::Request& req,
                        httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json existing;
    bool found = false;
    if (!fetchClassSubject(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Class-subject link not found.");
        return;
    }

    const std::string classIdText =
        std::to_string(existing["classId"].get<long long>());
    const std::string subjectIdText =
        std::to_string(existing["subjectId"].get<long long>());
    bool inUse = false;
    if (!hasHistory(db, res, "Class-subject delete check",
                    "SELECT "
                    "(SELECT COUNT(*) FROM dbo.TeacherAssignments "
                    " WHERE ClassId = CAST(? AS INT) "
                    " AND SubjectId = CAST(? AS INT)) AS Assignments, "
                    "(SELECT COUNT(*) FROM dbo.TimetableEntries "
                    " WHERE ClassId = CAST(? AS INT) "
                    " AND SubjectId = CAST(? AS INT)) AS Timetable",
                    {classIdText, subjectIdText, classIdText, subjectIdText},
                    inUse)) {
        return;
    }
    if (inUse) {
        sendError(res, 409,
                  "A teacher assignment or timetable entry uses this "
                  "subject in this class. Remove those first, then "
                  "unlink the subject.");
        return;
    }

    if (!runExecute(db, res, "Class-subject delete",
                    "DELETE FROM dbo.ClassSubjects "
                    "WHERE Id = CAST(? AS INT)",
                    {std::to_string(id)})) {
        return;
    }

    writeAudit(db, user.userId, "DeleteClassSubject", "ClassSubject", id,
               {{"classId", existing["classId"]},
                {"className", existing["className"]},
                {"subjectId", existing["subjectId"]},
                {"subjectName", existing["subjectName"]}});
    sendJson(res, 200,
             {{"message", "Subject unlinked from class " +
                              existing["className"].get<std::string>() +
                              "."}});
}

// ==================================================================
// Teacher assignments (teacher -> class, optionally for a subject,
// optionally as the class teacher; subjectId null = class-teacher
// only assignment)
// ==================================================================

const char* kTeacherAssignmentSelect =
    "SELECT ta.Id AS Id, ta.TeacherId AS TeacherId, "
    "t.FullName AS TeacherName, ta.ClassId AS ClassId, "
    "c.Name + '-' + sec.Name AS ClassName, ta.SubjectId AS SubjectId, "
    "sub.Name AS SubjectName, ta.IsClassTeacher AS IsClassTeacher "
    "FROM dbo.TeacherAssignments ta "
    "JOIN dbo.Teachers t ON t.Id = ta.TeacherId "
    "JOIN dbo.Classes c ON c.Id = ta.ClassId "
    "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
    "LEFT JOIN dbo.Subjects sub ON sub.Id = ta.SubjectId ";

json teacherAssignmentJson(const DbRow& row) {
    return {{"id", row.at("Id").asInt()},
            {"teacherId", row.at("TeacherId").asInt()},
            {"teacherName", row.at("TeacherName").value},
            {"classId", row.at("ClassId").asInt()},
            {"className", row.at("ClassName").value},
            {"subjectId", intOrNull(row.at("SubjectId"))},
            {"subjectName", textOrNull(row.at("SubjectName"))},
            {"isClassTeacher", row.at("IsClassTeacher").asBool(false)}};
}

bool fetchTeacherAssignment(const Database& db, httplib::Response& res,
                            long long id, json& item, bool& found) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher assignment lookup",
                  std::string(kTeacherAssignmentSelect) +
                      "WHERE ta.Id = CAST(? AS INT)",
                  {std::to_string(id)}, rows)) {
        return false;
    }
    found = !rows.empty();
    if (found) item = teacherAssignmentJson(rows[0]);
    return true;
}

// GET /api/admin/teacher-assignments?classId=&teacherId=&search=&...
void listTeacherAssignments(const Database& db, const httplib::Request& req,
                            httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/false)) return;

    const ListParams params = listParams(req);
    bool hasClassFilter = false, hasTeacherFilter = false;
    long long classFilter = 0, teacherFilter = 0;
    if (!optionalIdParam(req, "classId", hasClassFilter, classFilter)) {
        sendError(res, 400, "classId must be a positive number.");
        return;
    }
    if (!optionalIdParam(req, "teacherId", hasTeacherFilter, teacherFilter)) {
        sendError(res, 400, "teacherId must be a positive number.");
        return;
    }

    std::string where = "WHERE 1 = 1 ";
    std::vector<std::string> parameters;
    if (hasClassFilter) {
        where += "AND ta.ClassId = CAST(? AS INT) ";
        parameters.push_back(std::to_string(classFilter));
    }
    if (hasTeacherFilter) {
        where += "AND ta.TeacherId = CAST(? AS INT) ";
        parameters.push_back(std::to_string(teacherFilter));
    }
    if (!params.search.empty()) {
        where +=
            "AND (t.FullName LIKE ? ESCAPE '\\' "
            "OR sub.Name LIKE ? ESCAPE '\\' "
            "OR (c.Name + '-' + sec.Name) LIKE ? ESCAPE '\\') ";
        parameters.insert(parameters.end(), 3, likePattern(params.search));
    }

    const std::string from =
        "FROM dbo.TeacherAssignments ta "
        "JOIN dbo.Teachers t ON t.Id = ta.TeacherId "
        "JOIN dbo.Classes c ON c.Id = ta.ClassId "
        "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
        "LEFT JOIN dbo.Subjects sub ON sub.Id = ta.SubjectId ";

    long long total = 0;
    if (!runCount(db, res, "Teacher assignment list count",
                  "SELECT COUNT(*) AS Total " + from + where, parameters,
                  total)) {
        return;
    }

    std::vector<std::string> pageParameters = parameters;
    pageParameters.push_back(std::to_string(params.offset()));
    pageParameters.push_back(std::to_string(params.pageSize));
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher assignment list",
                  std::string(kTeacherAssignmentSelect) + where +
                      "ORDER BY ClassName, TeacherName, SubjectName, ta.Id "
                      "OFFSET CAST(? AS INT) ROWS "
                      "FETCH NEXT CAST(? AS INT) ROWS ONLY",
                  pageParameters, rows)) {
        return;
    }

    json items = json::array();
    for (const DbRow& row : rows) items.push_back(teacherAssignmentJson(row));
    sendList(res, items, total, params);
}

// POST /api/admin/teacher-assignments
// {teacherId, classId, subjectId?, isClassTeacher}
// Rules:
//   - teacher/class (and subject, when given) must exist and be active;
//   - a subject must already be linked to the class (ClassSubjects),
//     otherwise 409 telling the admin to link it first;
//   - only one class teacher per class: asking for a second one is a
//     409 naming the current class teacher;
//   - an exact duplicate is a 409, EXCEPT when it exists without the
//     class-teacher flag and isClassTeacher=true is requested: then
//     that assignment is promoted (flag set) and returned with 200.
void createTeacherAssignment(const Database& db, const httplib::Request& req,
                             httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;

    json body;
    if (!parseBody(req, res, body)) return;
    long long teacherId = 0, classId = 0, subjectId = 0;
    bool hasSubject = false, isClassTeacher = false;
    std::string error;
    if (!requiredId(body, "teacherId", "Teacher", teacherId, error) ||
        !requiredId(body, "classId", "Class", classId, error) ||
        !optionalId(body, "subjectId", "Subject", hasSubject, subjectId,
                    error) ||
        !boolField(body, "isClassTeacher", "isClassTeacher",
                   /*required=*/false, false, isClassTeacher, error)) {
        sendError(res, 400, error);
        return;
    }

    bool teacherFound = false, teacherActive = false;
    std::string teacherName;
    if (!lookupTeacherInfo(db, res, teacherId, teacherFound, teacherActive,
                           teacherName)) {
        return;
    }
    if (!teacherFound) {
        sendError(res, 404, "Teacher not found.");
        return;
    }
    bool classFound = false, classActive = false;
    std::string classLabel;
    if (!lookupClassInfo(db, res, classId, classFound, classActive,
                         classLabel)) {
        return;
    }
    if (!classFound) {
        sendError(res, 404, "Class not found.");
        return;
    }
    std::string subjectName;
    if (hasSubject) {
        bool subjectFound = false, subjectActive = false;
        if (!lookupSubjectInfo(db, res, subjectId, subjectFound,
                               subjectActive, subjectName)) {
            return;
        }
        if (!subjectFound) {
            sendError(res, 404, "Subject not found.");
            return;
        }
        if (!subjectActive) {
            sendError(res, 409,
                      "Subject " + subjectName +
                          " is inactive. Reactivate it before assigning "
                          "a teacher.");
            return;
        }
    }
    if (!teacherActive) {
        sendError(res, 409,
                  teacherName +
                      " is inactive. Reactivate the teacher before "
                      "assigning them.");
        return;
    }
    if (!classActive) {
        sendError(res, 409,
                  "Class " + classLabel +
                      " is inactive. Teachers cannot be assigned to an "
                      "inactive class.");
        return;
    }

    // The subject must be linked to the class first, so the class's
    // subject list stays the single source of truth.
    if (hasSubject) {
        long long linked = 0;
        if (!runCount(db, res, "Class-subject link check",
                      "SELECT COUNT(*) AS Total FROM dbo.ClassSubjects "
                      "WHERE ClassId = CAST(? AS INT) "
                      "AND SubjectId = CAST(? AS INT)",
                      {std::to_string(classId), std::to_string(subjectId)},
                      linked)) {
            return;
        }
        if (linked == 0) {
            sendError(res, 409,
                      subjectName + " is not linked to class " +
                          classLabel +
                          " yet. Link it to the class first in "
                          "Assignments, then assign the teacher.");
            return;
        }
    }

    // Who is the class teacher of this class right now (if anyone)?
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Class teacher lookup",
                  "SELECT ta.Id AS Id, t.FullName AS TeacherName "
                  "FROM dbo.TeacherAssignments ta "
                  "JOIN dbo.Teachers t ON t.Id = ta.TeacherId "
                  "WHERE ta.ClassId = CAST(? AS INT) "
                  "AND ta.IsClassTeacher = 1",
                  {std::to_string(classId)}, rows)) {
        return;
    }
    const bool hasClassTeacher = !rows.empty();
    const std::string currentClassTeacher =
        hasClassTeacher ? rows[0].at("TeacherName").value : "";

    // The exact same assignment, if it already exists.
    std::string exactSql =
        "SELECT Id AS Id, IsClassTeacher AS IsClassTeacher "
        "FROM dbo.TeacherAssignments "
        "WHERE TeacherId = CAST(? AS INT) AND ClassId = CAST(? AS INT) ";
    std::vector<std::string> exactParameters = {std::to_string(teacherId),
                                                std::to_string(classId)};
    if (hasSubject) {
        exactSql += "AND SubjectId = CAST(? AS INT)";
        exactParameters.push_back(std::to_string(subjectId));
    } else {
        exactSql += "AND SubjectId IS NULL";
    }
    if (!runQuery(db, res, "Teacher assignment duplicate check", exactSql,
                  exactParameters, rows)) {
        return;
    }

    const json auditDetails = {
        {"teacherId", teacherId},
        {"teacherName", teacherName},
        {"classId", classId},
        {"className", classLabel},
        {"subjectId", hasSubject ? json(subjectId) : json(nullptr)},
        {"subjectName", hasSubject ? json(subjectName) : json(nullptr)},
        {"isClassTeacher", isClassTeacher}};

    if (!rows.empty()) {
        const long long existingId = rows[0].at("Id").asInt();
        const bool existingIsClassTeacher =
            rows[0].at("IsClassTeacher").asBool(false);

        // Promotion: same assignment, now also class teacher.
        if (isClassTeacher && !existingIsClassTeacher) {
            if (hasClassTeacher) {
                sendError(res, 409,
                          currentClassTeacher +
                              " is already the class teacher of " +
                              classLabel + ".");
                return;
            }
            if (!runExecute(db, res, "Set class teacher",
                            "UPDATE dbo.TeacherAssignments "
                            "SET IsClassTeacher = 1 "
                            "WHERE Id = CAST(? AS INT)",
                            {std::to_string(existingId)},
                            "This class already has a class teacher.")) {
                return;
            }
            writeAudit(db, user.userId, "SetClassTeacher",
                       "TeacherAssignment", existingId, auditDetails);
            json item;
            bool found = false;
            if (!fetchTeacherAssignment(db, res, existingId, item, found)) {
                return;
            }
            sendJson(res, 200,
                     {{"message", teacherName +
                                      " is now the class teacher of " +
                                      classLabel + "."},
                      {"teacherAssignment", item}});
            return;
        }

        sendError(res, 409,
                  hasSubject ? teacherName + " is already assigned to " +
                                   subjectName + " in class " + classLabel +
                                   "."
                             : teacherName + " is already assigned to "
                                             "class " +
                                   classLabel + ".");
        return;
    }

    if (isClassTeacher && hasClassTeacher) {
        sendError(res, 409,
                  currentClassTeacher + " is already the class teacher of " +
                      classLabel + ".");
        return;
    }

    // Insert. SubjectId is NULL for a class-teacher-only assignment.
    if (!runQuery(db, res, "Teacher assignment create",
                  "INSERT INTO dbo.TeacherAssignments (TeacherId, ClassId, "
                  "SubjectId, IsClassTeacher) OUTPUT INSERTED.Id AS Id "
                  "VALUES (CAST(? AS INT), CAST(? AS INT), "
                  "CAST(NULLIF(?, '') AS INT), CAST(? AS BIT))",
                  {std::to_string(teacherId), std::to_string(classId),
                   hasSubject ? std::to_string(subjectId) : "",
                   isClassTeacher ? "1" : "0"},
                  rows,
                  "This assignment already exists, or the class already "
                  "has a class teacher.")) {
        return;
    }
    const long long assignmentId = rows.empty() ? 0 : rows[0].at("Id").asInt();

    writeAudit(db, user.userId, "CreateTeacherAssignment",
               "TeacherAssignment", assignmentId, auditDetails);

    json item;
    bool found = false;
    if (!fetchTeacherAssignment(db, res, assignmentId, item, found)) return;
    sendJson(res, 201,
             {{"message",
               isClassTeacher
                   ? teacherName + " is now the class teacher of " +
                         classLabel + "."
                   : teacherName + " assigned to " +
                         (hasSubject ? subjectName + " in " : "") + "class " +
                         classLabel + "."},
              {"teacherAssignment", item}});
}

// PUT /api/admin/teacher-assignments/{id} {isClassTeacher}
// Edit an assignment's class-teacher flag. Setting it when another
// teacher already is class teacher of the class is a 409 naming
// them (one class teacher per class).
void updateTeacherAssignment(const Database& db, const httplib::Request& req,
                             httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;
    json body;
    if (!parseBody(req, res, body)) return;
    bool isClassTeacher = false;
    std::string error;
    if (!boolField(body, "isClassTeacher", "isClassTeacher",
                   /*required=*/true, false, isClassTeacher, error)) {
        sendError(res, 400, error);
        return;
    }
    json existing;
    bool found = false;
    if (!fetchTeacherAssignment(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Teacher assignment not found.");
        return;
    }
    if (isClassTeacher) {
        std::vector<DbRow> rows;
        if (!runQuery(db, res, "Class teacher edit check",
                      "SELECT t.FullName AS TeacherName "
                      "FROM dbo.TeacherAssignments ta "
                      "JOIN dbo.Teachers t ON t.Id = ta.TeacherId "
                      "WHERE ta.ClassId = CAST(? AS INT) "
                      "AND ta.IsClassTeacher = 1 AND ta.Id <> CAST(? AS INT)",
                      {std::to_string(existing["classId"].get<long long>()),
                       std::to_string(id)},
                      rows)) {
            return;
        }
        if (!rows.empty()) {
            sendError(res, 409,
                      rows[0].at("TeacherName").value +
                          " is already the class teacher of this class. "
                          "Remove that first, then set this teacher.");
            return;
        }
    }
    if (!runExecute(db, res, "Teacher assignment update",
                    "UPDATE dbo.TeacherAssignments "
                    "SET IsClassTeacher = CAST(? AS BIT) "
                    "WHERE Id = CAST(? AS INT)",
                    {isClassTeacher ? "1" : "0", std::to_string(id)},
                    "Another teacher was just made class teacher of "
                    "this class. Please refresh and try again.")) {
        return;
    }
    writeAudit(db, user.userId, "UpdateTeacherAssignment",
               "TeacherAssignment", id,
               {{"teacherId", existing["teacherId"]},
                {"teacherName", existing["teacherName"]},
                {"classId", existing["classId"]},
                {"isClassTeacher", isClassTeacher}});
    json updated;
    if (!fetchTeacherAssignment(db, res, id, updated, found)) return;
    updated["message"] = "Teacher assignment updated.";
    sendJson(res, 200, updated);
}

// DELETE /api/admin/teacher-assignments/{id}
// Refused while the teacher has timetable entries in this class.
// Deleting the class-teacher assignment itself is allowed (the
// frontend confirms first); the class simply has no class teacher
// until a new one is set.
void deleteTeacherAssignment(const Database& db, const httplib::Request& req,
                             httplib::Response& res) {
    CurrentUser user;
    if (!guardAdmin(db, req, res, user, /*needsCsrf=*/true)) return;
    long long id = 0;
    if (!parsePathId(req, res, id)) return;

    json existing;
    bool found = false;
    if (!fetchTeacherAssignment(db, res, id, existing, found)) return;
    if (!found) {
        sendError(res, 404, "Teacher assignment not found.");
        return;
    }

    long long timetableCount = 0;
    if (!runCount(db, res, "Teacher assignment delete check",
                  "SELECT COUNT(*) AS Total FROM dbo.TimetableEntries "
                  "WHERE TeacherId = CAST(? AS INT) "
                  "AND ClassId = CAST(? AS INT)",
                  {std::to_string(existing["teacherId"].get<long long>()),
                   std::to_string(existing["classId"].get<long long>())},
                  timetableCount)) {
        return;
    }
    if (timetableCount > 0) {
        sendError(res, 409,
                  existing["teacherName"].get<std::string>() +
                      " has timetable entries in class " +
                      existing["className"].get<std::string>() +
                      ". Remove those timetable entries first.");
        return;
    }

    if (!runExecute(db, res, "Teacher assignment delete",
                    "DELETE FROM dbo.TeacherAssignments "
                    "WHERE Id = CAST(? AS INT)",
                    {std::to_string(id)})) {
        return;
    }

    writeAudit(db, user.userId, "DeleteTeacherAssignment",
               "TeacherAssignment", id,
               {{"teacherId", existing["teacherId"]},
                {"teacherName", existing["teacherName"]},
                {"classId", existing["classId"]},
                {"className", existing["className"]},
                {"subjectId", existing["subjectId"]},
                {"subjectName", existing["subjectName"]},
                {"isClassTeacher", existing["isClassTeacher"]}});
    sendJson(res, 200, {{"message", "Teacher assignment removed."}});
}

}  // namespace

void registerAdminStructureRoutes(httplib::Server& server,
                                  const Database& db) {
    // Id segments match any single path segment so parsePathId can
    // answer 400 for a non-numeric id (see AdminRoutes.cpp).
    server.Get("/api/admin/classes",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listClasses(db, req, res);
               });
    server.Post("/api/admin/classes",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createClass(db, req, res);
                });
    server.Put(R"(/api/admin/classes/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   updateClass(db, req, res);
               });
    server.Put(R"(/api/admin/classes/([^/]+)/status)",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   setClassStatus(db, req, res);
               });
    server.Delete(R"(/api/admin/classes/([^/]+))",
                  [&db](const httplib::Request& req, httplib::Response& res) {
                      deleteClass(db, req, res);
                  });

    server.Get("/api/admin/sections",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listSections(db, req, res);
               });
    server.Post("/api/admin/sections",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createSection(db, req, res);
                });
    server.Put(R"(/api/admin/sections/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   updateSection(db, req, res);
               });
    server.Put(R"(/api/admin/sections/([^/]+)/status)",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   setSectionStatus(db, req, res);
               });
    server.Delete(R"(/api/admin/sections/([^/]+))",
                  [&db](const httplib::Request& req, httplib::Response& res) {
                      deleteSection(db, req, res);
                  });

    server.Get("/api/admin/subjects",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listSubjects(db, req, res);
               });
    server.Post("/api/admin/subjects",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createSubject(db, req, res);
                });
    server.Put(R"(/api/admin/subjects/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   updateSubject(db, req, res);
               });
    server.Put(R"(/api/admin/subjects/([^/]+)/status)",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   setSubjectStatus(db, req, res);
               });
    server.Delete(R"(/api/admin/subjects/([^/]+))",
                  [&db](const httplib::Request& req, httplib::Response& res) {
                      deleteSubject(db, req, res);
                  });

    server.Get("/api/admin/class-subjects",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listClassSubjects(db, req, res);
               });
    server.Post("/api/admin/class-subjects",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createClassSubject(db, req, res);
                });
    server.Delete(R"(/api/admin/class-subjects/([^/]+))",
                  [&db](const httplib::Request& req, httplib::Response& res) {
                      deleteClassSubject(db, req, res);
                  });

    server.Get("/api/admin/teacher-assignments",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listTeacherAssignments(db, req, res);
               });
    server.Post("/api/admin/teacher-assignments",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createTeacherAssignment(db, req, res);
                });
    server.Put(R"(/api/admin/teacher-assignments/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   updateTeacherAssignment(db, req, res);
               });
    server.Delete(R"(/api/admin/teacher-assignments/([^/]+))",
                  [&db](const httplib::Request& req, httplib::Response& res) {
                      deleteTeacherAssignment(db, req, res);
                  });
}
