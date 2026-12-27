// Teacher routes (results, quizzes, timetable): results, quizzes, timetable, homework and
// announcements. (Contract in routes/TeacherRoutes.h; shared helpers
// reused from AdminCommon.h, same patterns as TeacherRoutes.cpp.)
//
// Rules followed by every handler below:
//   - guardTeacher first: Teacher role always, CSRF header on writes,
//     Cache-Control: no-store, teacher identity only from the session,
//     and the teacher record itself must be active.
//   - Results / quizzes / homework require the teacher to teach that
//     subject in that class (a TeacherAssignments row with that
//     SubjectId), not just to be assigned to the class.
//   - Editing/deleting a result, quiz or homework entry is own-only;
//     announcements can be deleted only by their author. Timetable
//     editing is allowed for any teacher assigned to the class.
//   - All SQL is parameterized; user input is only ever a ? parameter.
//   - Every write writes an AuditLog row. Dates are Pakistan dates.

#include "routes/TeacherRoutes.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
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
// Guard and small helpers
// ==================================================================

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
    long long active = 0;
    if (!runCount(db, res, "Teacher active check",
                  "SELECT COUNT(*) AS Total FROM dbo.Teachers "
                  "WHERE Id = CAST(? AS INT) AND IsActive = 1",
                  {std::to_string(user.teacherId)}, active)) {
        return false;
    }
    if (active == 0) {
        sendError(res, 403,
                  "Your teacher record is not active. "
                  "Please contact the school office.");
        return false;
    }
    return true;
}

// Required ?classId= style query parameter (400 when missing/invalid).
bool requiredQueryId(const httplib::Request& req, httplib::Response& res,
                     const char* name, const char* label, long long& value) {
    bool present = false;
    if (!optionalIdParam(req, name, present, value)) {
        sendError(res, 400,
                  std::string(label) + " must be a positive number.");
        return false;
    }
    if (!present) {
        sendError(res, 400, std::string(label) + " is required.");
        return false;
    }
    return true;
}

// DECIMAL columns come back as text; the API returns JSON numbers
// rounded to 2 decimals (the schema is DECIMAL(8,2)).
double round2(double value) { return std::round(value * 100.0) / 100.0; }

json decimalOrNull(const DbValue& value) {
    if (value.isNull) return json(nullptr);
    return json(round2(std::strtod(value.value.c_str(), nullptr)));
}

std::string decimalText(double value) {
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%.2f", round2(value));
    return buffer;
}

// Reads a marks field: JSON number or numeric string. Absent / null /
// empty string means "not given" (present=false) unless required.
bool marksValue(const json& body, const char* name, const char* label,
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

constexpr double kMaxMarks = 10000.0;

// totalMarks > 0, obtainedMarks 0..totalMarks, quizMarks null or >= 0.
// All capped at 10000 so a typing slip cannot store absurd marks.
bool validateResultMarks(const json& body, double& totalMarks,
                         double& obtainedMarks, bool& quizPresent,
                         double& quizMarks, std::string& error) {
    bool present = false;
    if (!marksValue(body, "totalMarks", "Total marks", true, present,
                    totalMarks, error) ||
        !marksValue(body, "obtainedMarks", "Obtained marks", true,
                    present, obtainedMarks, error) ||
        !marksValue(body, "quizMarks", "Quiz marks", false, quizPresent,
                    quizMarks, error)) {
        return false;
    }
    if (totalMarks <= 0 || totalMarks > kMaxMarks) {
        error = "Total marks must be more than 0 and at most 10000.";
        return false;
    }
    if (obtainedMarks < 0 || obtainedMarks > totalMarks) {
        error = "Obtained marks must be between 0 and the total marks.";
        return false;
    }
    if (quizPresent && (quizMarks < 0 || quizMarks > kMaxMarks)) {
        error = "Quiz marks must be between 0 and 10000.";
        return false;
    }
    return true;
}

// ==================================================================
// Assigned classes with the subjects this teacher teaches in each
// ==================================================================

struct SubjectInfo {
    long long id = 0;
    std::string name;
};

struct AssignedClass {
    long long id = 0;
    std::string label;
    std::string name;
    std::string section;
    std::string academicYear;
    bool isClassTeacher = false;
    std::vector<SubjectInfo> subjects;  // taught by this teacher here
};

bool loadAssignedClasses(const Database& db, httplib::Response& res,
                         long long teacherId,
                         std::vector<AssignedClass>& classes) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher assigned classes ",
                  "SELECT c.Id AS Id, c.Name AS Name, sec.Name AS Section, "
                  "c.Name + '-' + sec.Name AS Label, "
                  "c.AcademicYear AS AcademicYear, "
                  "ta.IsClassTeacher AS IsClassTeacher, "
                  "sub.Id AS SubjectId, sub.Name AS SubjectName, "
                  
                  "FROM dbo.TeacherAssignments ta "
                  "JOIN dbo.Teachers t ON t.Id = ta.TeacherId "
                  "  AND t.IsActive = 1 "
                  "JOIN dbo.Classes c ON c.Id = ta.ClassId "
                  "  AND c.IsActive = 1 "
                  "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                  "LEFT JOIN dbo.Subjects sub ON sub.Id = ta.SubjectId "
                  "  AND sub.IsActive = 1 "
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
            indexByClassId[classId] = classes.size();
            classes.push_back(std::move(item));
            found = indexByClassId.find(classId);
        }
        AssignedClass& item = classes[found->second];
        if (row.at("IsClassTeacher").asBool(false)) {
            item.isClassTeacher = true;
        }
        if (!row.at("SubjectId").isNull) {
            SubjectInfo subject;
            subject.id = row.at("SubjectId").asInt();
            subject.name = row.at("SubjectName").value;
            const bool already = std::any_of(
                item.subjects.begin(), item.subjects.end(),
                [&subject](const SubjectInfo& s) { return s.id == subject.id; });
            if (!already) item.subjects.push_back(subject);
        }
    }
    return true;
}

json subjectsJson(const std::vector<SubjectInfo>& subjects) {
    json items = json::array();
    for (const SubjectInfo& subject : subjects) {
        items.push_back({{"id", subject.id},
                         {"name", subject.name},
});
    }
    return items;
}

// Classes shape for pages: each class carries the subjects
// this teacher teaches in it, so forms need no extra request.
json classesJson(const std::vector<AssignedClass>& classes) {
    json items = json::array();
    for (const AssignedClass& item : classes) {
        items.push_back({{"id", item.id},
                         {"label", item.label},
                         {"name", item.name},
                         {"section", item.section},
                         {"academicYear", item.academicYear},
                         {"isClassTeacher", item.isClassTeacher},
                         {"subjects", subjectsJson(item.subjects)}});
    }
    return items;
}

const AssignedClass* findClass(const std::vector<AssignedClass>& classes,
                               long long classId) {
    for (const AssignedClass& item : classes) {
        if (item.id == classId) return &item;
    }
    return nullptr;
}

// ==================================================================
// Class / subject / term access checks
// ==================================================================

struct ClassAccess {
    long long classId = 0;
    std::string label;
    std::string academicYear;
    bool isClassTeacher = false;
};

// Same contract as the other teacher pages: 404 unknown class, 403 not assigned or
// inactive class. (Teacher-active is already checked in guardTeacher.)
bool checkClassAccess(const Database& db, httplib::Response& res,
                      const CurrentUser& user, long long classId,
                      ClassAccess& access) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher class access ",
                  "SELECT c.IsActive AS ClassIsActive, "
                  "c.Name + '-' + sec.Name AS Label, "
                  "c.AcademicYear AS AcademicYear, "
                  "(SELECT COUNT(*) FROM dbo.TeacherAssignments ta "
                  " WHERE ta.TeacherId = CAST(? AS INT) "
                  "   AND ta.ClassId = c.Id) AS AssignmentCount, "
                  "(SELECT COALESCE(MAX(CAST(ta.IsClassTeacher AS INT)), 0) "
                  " FROM dbo.TeacherAssignments ta "
                  " WHERE ta.TeacherId = CAST(? AS INT) "
                  "   AND ta.ClassId = c.Id) AS IsClassTeacher "
                  "FROM dbo.Classes c "
                  "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
                  "WHERE c.Id = CAST(? AS INT)",
                  {std::to_string(user.teacherId),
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
    access.academicYear = row.at("AcademicYear").value;
    access.isClassTeacher = row.at("IsClassTeacher").asBool(false);
    return true;
}

// Class access + this teacher teaches this subject in this class.
// 404 unknown/inactive subject, 403 subject not taught by them here.
bool checkTeachesSubject(const Database& db, httplib::Response& res,
                         const CurrentUser& user, long long classId,
                         long long subjectId, ClassAccess& access,
                         SubjectInfo& subject) {
    if (!checkClassAccess(db, res, user, classId, access)) return false;
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher subject access",
                  "SELECT s.Id AS Id, s.Name AS Name, "
                  "s.IsActive AS IsActive, "
                  "(SELECT COUNT(*) FROM dbo.TeacherAssignments ta "
                  " WHERE ta.TeacherId = CAST(? AS INT) "
                  "   AND ta.ClassId = CAST(? AS INT) "
                  "   AND ta.SubjectId = s.Id) AS TeachCount "
                  "FROM dbo.Subjects s WHERE s.Id = CAST(? AS INT)",
                  {std::to_string(user.teacherId),
                   std::to_string(classId), std::to_string(subjectId)},
                  rows)) {
        return false;
    }
    if (rows.empty() || !rows[0].at("IsActive").asBool(false)) {
        sendError(res, 404, "Subject not found.");
        return false;
    }
    subject.id = subjectId;
    subject.name = rows[0].at("Name").value;
    if (rows[0].at("TeachCount").asInt() == 0) {
        sendError(res, 403,
                  "You do not teach " + subject.name + " in class " +
                      access.label + ".");
        return false;
    }
    return true;
}

// Exam terms are a fixed list stored as text in Results.ExamTerm
// (there is no separate exam terms table). One result per student,
// subject and exam term is enforced by the unique constraint.
struct TermInfo {
    std::string name;
};

const std::vector<std::string>& examTermNames() {
    static const std::vector<std::string> names = {"Mid Term", "Final Term"};
    return names;
}

bool isExamTerm(const std::string& name) {
    for (const std::string& term : examTermNames()) {
        if (term == name) return true;
    }
    return false;
}

// Required ?examTerm=Mid Term style query parameter.
bool requiredExamTerm(const httplib::Request& req, httplib::Response& res,
                      std::string& examTerm) {
    examTerm = trim(req.get_param_value("examTerm"));
    if (examTerm.empty()) {
        sendError(res, 400, "Exam term is required.");
        return false;
    }
    if (!isExamTerm(examTerm)) {
        sendError(res, 404, "Exam term not found.");
        return false;
    }
    return true;
}

// Required "examTerm" field in a JSON body.
bool requiredExamTermField(const json& body, httplib::Response& res,
                           std::string& examTerm) {
    if (!body.contains("examTerm") || !body["examTerm"].is_string() ||
        trim(body["examTerm"].get<std::string>()).empty()) {
        sendError(res, 400, "Exam term is required.");
        return false;
    }
    examTerm = trim(body["examTerm"].get<std::string>());
    if (!isExamTerm(examTerm)) {
        sendError(res, 404, "Exam term not found.");
        return false;
    }
    return true;
}

// ==================================================================
// Results
// ==================================================================

// GET /api/teacher/results/terms
void listResultTerms(const Database& db, const httplib::Request& req,
                     httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/false)) return;
    json terms = json::array();
    for (const std::string& name : examTermNames()) {
        terms.push_back({{"name", name}});
    }
    sendJson(res, 200, {{"terms", terms}});
}

// GET /api/teacher/results/students?classId=&examTerm=&subjectId=
// Active students of the class in roll order, with whether a result
// for this subject+term already exists (and whether it is this
// teacher's), so the UI can show "added" / offer edit instead of add.
// subjectId may be omitted for subject discovery: the response then
// carries the subjects this teacher teaches in the class (the UI
// needs their ids before it can ask per-subject flags) and students
// with all result flags false.
void listResultStudents(const Database& db, const httplib::Request& req,
                        httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/false)) return;
    long long classId = 0;
    std::string examTerm;
    long long subjectId = 0;
    bool subjectPresent = false;
    if (!requiredQueryId(req, res, "classId", "classId", classId) ||
        !requiredExamTerm(req, res, examTerm)) {
        return;
    }
    if (!optionalIdParam(req, "subjectId", subjectPresent, subjectId)) {
        sendError(res, 400, "subjectId must be a positive number.");
        return;
    }
    ClassAccess access;
    SubjectInfo subject;
    const bool accessOk =
        subjectPresent
            ? checkTeachesSubject(db, res, user, classId, subjectId,
                                  access, subject)
            : checkClassAccess(db, res, user, classId, access);
    if (!accessOk) {
        return;
    }
    std::vector<AssignedClass> classes;
    if (!loadAssignedClasses(db, res, user.teacherId, classes)) return;
    const AssignedClass* thisClass = findClass(classes, classId);

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher result students",
                  "SELECT s.Id AS StudentId, e.RollNumber AS RollNumber, "
                  "s.FullName AS FullName, "
                  "s.RegistrationNumber AS RegistrationNumber, "
                  "r.Id AS ResultId, r.TeacherId AS ResultTeacherId "
                  "FROM dbo.Enrollments e "
                  "JOIN dbo.Students s ON s.Id = e.StudentId "
                  "  AND s.IsActive = 1 "
                  "LEFT JOIN dbo.Results r ON r.StudentId = s.Id "
                  "  AND r.SubjectId = CAST(? AS INT) "
                  "  AND r.ExamTerm = ? AND r.AcademicYear = ? "
                  "WHERE e.ClassId = CAST(? AS INT) "
                  "AND e.Status = 'Active' "
                  "ORDER BY e.RollNumber, s.FullName",
                  {std::to_string(subjectId), examTerm, access.academicYear,
                   std::to_string(classId)},
                  rows)) {
        return;
    }
    json students = json::array();
    for (const DbRow& row : rows) {
        const bool exists = !row.at("ResultId").isNull;
        const bool isOwn =
            exists && row.at("ResultTeacherId").asInt() == user.teacherId;
        students.push_back(
            {{"studentId", row.at("StudentId").asInt()},
             {"rollNumber", row.at("RollNumber").asInt()},
             {"fullName", row.at("FullName").value},
             {"registrationNumber", row.at("RegistrationNumber").value},
             {"resultAdded", isOwn},
             {"existsByOtherTeacher", exists && !isOwn},
             {"resultId", intOrNull(row.at("ResultId"))}});
    }
    sendJson(res, 200,
             {{"assignedClassCount", static_cast<long long>(classes.size())},
              {"classId", classId},
              {"classLabel", access.label},
              {"subjectId", subjectPresent ? json(subjectId)
                                            : json(nullptr)},
              {"subjectName", subject.name},
              {"examTerm", examTerm},
              {"termName", examTerm},
              {"subjects", thisClass ? subjectsJson(thisClass->subjects)
                                     : json::array()},
              {"students", students}});
}

json resultJson(long long id, long long studentId, long long subjectId,
                const std::string& examTerm, long long teacherId, double totalMarks,
                double obtainedMarks, bool quizPresent, double quizMarks,
                bool isPublished, const json& publishedAtUtc,
                long long currentTeacherId) {
    return {{"id", id},
            {"studentId", studentId},
            {"subjectId", subjectId},
            {"examTerm", examTerm},
            {"teacherId", teacherId},
            {"totalMarks", round2(totalMarks)},
            {"obtainedMarks", round2(obtainedMarks)},
            {"quizMarks", quizPresent ? json(round2(quizMarks))
                                      : json(nullptr)},
            {"isPublished", isPublished},
            {"publishedAtUtc", publishedAtUtc},
            {"isOwn", teacherId == currentTeacherId}};
}

// GET /api/teacher/results?classId=&subjectId=&examTerm=
// Results of the class's active students for one subject+term
// (whoever added them; isOwn marks this teacher's).
void listResults(const Database& db, const httplib::Request& req,
                 httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/false)) return;
    long long classId = 0;
    long long subjectId = 0;
    std::string examTerm;
    if (!requiredQueryId(req, res, "classId", "classId", classId) ||
        !requiredQueryId(req, res, "subjectId", "subjectId", subjectId) ||
        !requiredExamTerm(req, res, examTerm)) {
        return;
    }
    ClassAccess access;
    SubjectInfo subject;
    if (!checkTeachesSubject(db, res, user, classId, subjectId, access,
                             subject)) {
        return;
    }
    std::vector<AssignedClass> classes;
    if (!loadAssignedClasses(db, res, user.teacherId, classes)) return;

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher results list",
                  "SELECT r.Id AS Id, r.StudentId AS StudentId, "
                  "e.RollNumber AS RollNumber, s.FullName AS StudentName, "
                  "r.TotalMarks AS TotalMarks, "
                  "r.ObtainedMarks AS ObtainedMarks, "
                  "r.QuizMarks AS QuizMarks, "
                  "r.IsPublished AS IsPublished, "
                  "CASE WHEN r.PublishedAtUtc IS NULL THEN NULL "
                  "ELSE CONVERT(VARCHAR(19), r.PublishedAtUtc, 126) + 'Z' "
                  "END AS PublishedAtUtc, "
                  "r.TeacherId AS TeacherId "
                  "FROM dbo.Results r "
                  "JOIN dbo.Enrollments e ON e.StudentId = r.StudentId "
                  "  AND e.ClassId = CAST(? AS INT) "
                  "  AND e.Status = 'Active' "
                  "JOIN dbo.Students s ON s.Id = r.StudentId "
                  "  AND s.IsActive = 1 "
                  "WHERE r.SubjectId = CAST(? AS INT) "
                  "AND r.ExamTerm = ? AND r.AcademicYear = ? "
                  "ORDER BY e.RollNumber, s.FullName",
                  {std::to_string(classId), std::to_string(subjectId),
                   examTerm, access.academicYear},
                  rows)) {
        return;
    }
    json results = json::array();
    long long publishedCount = 0;
    for (const DbRow& row : rows) {
        const bool isPublished = row.at("IsPublished").asBool(false);
        if (isPublished) ++publishedCount;
        json item = resultJson(
            row.at("Id").asInt(), row.at("StudentId").asInt(), subjectId,
            examTerm, row.at("TeacherId").asInt(),
            std::strtod(row.at("TotalMarks").value.c_str(), nullptr),
            std::strtod(row.at("ObtainedMarks").value.c_str(), nullptr),
            !row.at("QuizMarks").isNull,
            row.at("QuizMarks").isNull
                ? 0
                : std::strtod(row.at("QuizMarks").value.c_str(), nullptr),
            isPublished, textOrNull(row.at("PublishedAtUtc")),
            user.teacherId);
        item["rollNumber"] = row.at("RollNumber").asInt();
        item["studentName"] = row.at("StudentName").value;
        results.push_back(item);
    }
    sendJson(res, 200,
             {{"assignedClassCount", static_cast<long long>(classes.size())},
              {"classId", classId},
              {"classLabel", access.label},
              {"subjectId", subjectId},
              {"subjectName", subject.name},
              {"examTerm", examTerm},
              {"termName", examTerm},
              {"results", results},
              {"publishedCount", publishedCount},
              {"totalCount", static_cast<long long>(results.size())}});
}

// POST /api/teacher/results
// {studentId, classId, subjectId, examTerm, totalMarks, obtainedMarks,
//  quizMarks?}  Created unpublished. A result for the same
// student+subject+term returns 409 with the existing result alongside
// the error, so the UI can ask "edit it instead?".
void createResult(const Database& db, const httplib::Request& req,
                  httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    long long studentId = 0;
    long long classId = 0;
    long long subjectId = 0;
    std::string examTerm;
    std::string error;
    if (!requiredId(body, "studentId", "Student", studentId, error) ||
        !requiredId(body, "classId", "Class", classId, error) ||
        !requiredId(body, "subjectId", "Subject", subjectId, error)) {
        sendError(res, 400, error);
        return;
    }
    if (!requiredExamTermField(body, res, examTerm)) return;
    double totalMarks = 0;
    double obtainedMarks = 0;
    double quizMarks = 0;
    bool quizPresent = false;
    if (!validateResultMarks(body, totalMarks, obtainedMarks, quizPresent,
                             quizMarks, error)) {
        sendError(res, 400, error);
        return;
    }

    ClassAccess access;
    SubjectInfo subject;
    if (!checkTeachesSubject(db, res, user, classId, subjectId, access,
                             subject)) {
        return;
    }

    // Student must exist and be actively enrolled in this class.
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher result student check",
                  "SELECT s.IsActive AS IsActive, "
                  "(SELECT COUNT(*) FROM dbo.Enrollments e "
                  " WHERE e.StudentId = s.Id "
                  "   AND e.ClassId = CAST(? AS INT) "
                  "   AND e.Status = 'Active') AS EnrolledCount "
                  "FROM dbo.Students s WHERE s.Id = CAST(? AS INT)",
                  {std::to_string(classId), std::to_string(studentId)},
                  rows)) {
        return;
    }
    if (rows.empty()) {
        sendError(res, 404, "Student not found.");
        return;
    }
    if (!rows[0].at("IsActive").asBool(false) ||
        rows[0].at("EnrolledCount").asInt() == 0) {
        sendError(res, 400,
                  "This student is not actively enrolled in class " +
                      access.label + ".");
        return;
    }

    // Duplicate (student+subject+term is unique in the schema).
    if (!runQuery(db, res, "Teacher result duplicate check",
                  "SELECT Id AS Id, TeacherId AS TeacherId, "
                  "TotalMarks AS TotalMarks, "
                  "ObtainedMarks AS ObtainedMarks, "
                  "QuizMarks AS QuizMarks, IsPublished AS IsPublished, "
                  "CASE WHEN PublishedAtUtc IS NULL THEN NULL "
                  "ELSE CONVERT(VARCHAR(19), PublishedAtUtc, 126) + 'Z' "
                  "END AS PublishedAtUtc "
                  "FROM dbo.Results WHERE StudentId = CAST(? AS INT) "
                  "AND SubjectId = CAST(? AS INT) "
                  "AND ExamTerm = ? AND AcademicYear = ?",
                  {std::to_string(studentId), std::to_string(subjectId),
                   examTerm, access.academicYear},
                  rows)) {
        return;
    }
    if (!rows.empty()) {
        const DbRow& row = rows[0];
        json existing = resultJson(
            row.at("Id").asInt(), studentId, subjectId, examTerm,
            row.at("TeacherId").asInt(),
            std::strtod(row.at("TotalMarks").value.c_str(), nullptr),
            std::strtod(row.at("ObtainedMarks").value.c_str(), nullptr),
            !row.at("QuizMarks").isNull,
            row.at("QuizMarks").isNull
                ? 0
                : std::strtod(row.at("QuizMarks").value.c_str(), nullptr),
            row.at("IsPublished").asBool(false),
            textOrNull(row.at("PublishedAtUtc")), user.teacherId);
        sendJson(res, 409,
                 {{"error",
                   "This result already exists. Do you want to edit it?"},
                  {"existing", existing}});
        return;
    }

    if (!runQuery(db, res, "Teacher result create",
                  "INSERT INTO dbo.Results (StudentId, SubjectId, "
                  "ExamTerm, AcademicYear, TeacherId, TotalMarks, "
                  "ObtainedMarks, QuizMarks, IsPublished) "
                  "OUTPUT INSERTED.Id AS Id "
                  "VALUES (CAST(? AS INT), CAST(? AS INT), "
                  "?, ?, CAST(? AS INT), "
                  "CAST(? AS DECIMAL(8,2)), CAST(? AS DECIMAL(8,2)), "
                  "CAST(NULLIF(?, '') AS DECIMAL(8,2)), 0)",
                  {std::to_string(studentId), std::to_string(subjectId),
                   examTerm, access.academicYear,
                   std::to_string(user.teacherId),
                   decimalText(totalMarks), decimalText(obtainedMarks),
                   quizPresent ? decimalText(quizMarks) : ""},
                  rows,
                  "This result already exists. "
                  "Please refresh and try again.")) {
        return;
    }
    const long long resultId = rows.empty() ? 0 : rows[0].at("Id").asInt();
    writeAudit(db, user.userId, "CreateResult", "Result", resultId,
               {{"studentId", studentId},
                {"classId", classId},
                {"classLabel", access.label},
                {"subjectId", subjectId},
                {"subjectName", subject.name},
                {"examTerm", examTerm},
                {"totalMarks", round2(totalMarks)},
                {"obtainedMarks", round2(obtainedMarks)}});

    json item = resultJson(resultId, studentId, subjectId, examTerm,
                           user.teacherId, totalMarks, obtainedMarks,
                           quizPresent, quizMarks, false, json(nullptr),
                           user.teacherId);
    item["classId"] = classId;
    item["message"] = "Result added successfully.";
    sendJson(res, 201, item);
}

// PUT /api/teacher/results/{id} {totalMarks, obtainedMarks, quizMarks?}
// Own results only. Editing a published result keeps it published
// (students immediately see the corrected marks); UpdatedAtUtc moves.
void updateResult(const Database& db, const httplib::Request& req,
                  httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;
    long long resultId = 0;
    if (!parsePathId(req, res, resultId)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    double totalMarks = 0;
    double obtainedMarks = 0;
    double quizMarks = 0;
    bool quizPresent = false;
    std::string error;
    if (!validateResultMarks(body, totalMarks, obtainedMarks, quizPresent,
                             quizMarks, error)) {
        sendError(res, 400, error);
        return;
    }

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher result lookup",
                  "SELECT StudentId AS StudentId, SubjectId AS SubjectId, "
                  "ExamTerm AS ExamTerm, TeacherId AS TeacherId, "
                  "IsPublished AS IsPublished, "
                  "CASE WHEN PublishedAtUtc IS NULL THEN NULL "
                  "ELSE CONVERT(VARCHAR(19), PublishedAtUtc, 126) + 'Z' "
                  "END AS PublishedAtUtc "
                  "FROM dbo.Results WHERE Id = CAST(? AS INT)",
                  {std::to_string(resultId)}, rows)) {
        return;
    }
    if (rows.empty()) {
        sendError(res, 404, "Result not found.");
        return;
    }
    const DbRow& row = rows[0];
    if (row.at("TeacherId").asInt() != user.teacherId) {
        sendError(res, 403,
                  "You can only edit results added by you.");
        return;
    }
    const long long studentId = row.at("StudentId").asInt();
    const long long subjectId = row.at("SubjectId").asInt();
    const std::string examTerm = row.at("ExamTerm").value;
    const bool isPublished = row.at("IsPublished").asBool(false);
    const json publishedAtUtc = textOrNull(row.at("PublishedAtUtc"));

    if (!runExecute(db, res, "Teacher result update",
                    "UPDATE dbo.Results SET "
                    "TotalMarks = CAST(? AS DECIMAL(8,2)), "
                    "ObtainedMarks = CAST(? AS DECIMAL(8,2)), "
                    "QuizMarks = CAST(NULLIF(?, '') AS DECIMAL(8,2)), "
                    "UpdatedAtUtc = SYSUTCDATETIME() "
                    "WHERE Id = CAST(? AS INT) "
                    "AND TeacherId = CAST(? AS INT)",
                    {decimalText(totalMarks), decimalText(obtainedMarks),
                     quizPresent ? decimalText(quizMarks) : "",
                     std::to_string(resultId),
                     std::to_string(user.teacherId)})) {
        return;
    }
    writeAudit(db, user.userId, "UpdateResult", "Result", resultId,
               {{"studentId", studentId},
                {"subjectId", subjectId},
                {"examTerm", examTerm},
                {"totalMarks", round2(totalMarks)},
                {"obtainedMarks", round2(obtainedMarks)},
                {"wasPublished", isPublished}});

    json item = resultJson(resultId, studentId, subjectId, examTerm,
                           user.teacherId, totalMarks, obtainedMarks,
                           quizPresent, quizMarks, isPublished,
                           publishedAtUtc, user.teacherId);
    item["message"] = "Result updated successfully.";
    sendJson(res, 200, item);
}

// POST /api/teacher/results/publish   {classId, subjectId, examTerm}
// POST /api/teacher/results/unpublish {classId, subjectId, examTerm}
// Publishes/unpublishes this teacher's own results for the class's
// active students. Already-published rows keep their first
// PublishedAtUtc. No own results at all is a 400, not a silent no-op.
void setResultsPublished(const Database& db, const httplib::Request& req,
                         httplib::Response& res, bool publish) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    long long classId = 0;
    long long subjectId = 0;
    std::string examTerm;
    std::string error;
    if (!requiredId(body, "classId", "Class", classId, error) ||
        !requiredId(body, "subjectId", "Subject", subjectId, error)) {
        sendError(res, 400, error);
        return;
    }
    if (!requiredExamTermField(body, res, examTerm)) return;
    ClassAccess access;
    SubjectInfo subject;
    if (!checkTeachesSubject(db, res, user, classId, subjectId, access,
                             subject)) {
        return;
    }

    // Own results in scope: active students of this class only.
    const std::string scopeSql =
        "FROM dbo.Results r "
        "JOIN dbo.Enrollments e ON e.StudentId = r.StudentId "
        "  AND e.ClassId = CAST(? AS INT) AND e.Status = 'Active' "
        "JOIN dbo.Students s ON s.Id = r.StudentId AND s.IsActive = 1 "
        "WHERE r.SubjectId = CAST(? AS INT) "
        "AND r.ExamTerm = ? AND r.AcademicYear = ? "
        "AND r.TeacherId = CAST(? AS INT)";
    const std::vector<std::string> scopeParams = {
        std::to_string(classId), std::to_string(subjectId),
        examTerm, access.academicYear,
        std::to_string(user.teacherId)};

    long long totalCount = 0;
    if (!runCount(db, res, "Teacher results publish count",
                  "SELECT COUNT(*) AS Total " + scopeSql, scopeParams,
                  totalCount)) {
        return;
    }
    if (totalCount == 0) {
        sendError(res, 400,
                  "You have not added any " + subject.name +
                      " results for class " + access.label + " (" +
                      examTerm + ") yet. Add results first, then " +
                      (publish ? "publish." : "unpublish."));
        return;
    }

    const std::string updateSql =
        publish
            ? "UPDATE r SET r.IsPublished = 1, "
              "r.PublishedAtUtc = CASE WHEN r.IsPublished = 1 "
              "AND r.PublishedAtUtc IS NOT NULL "
              "THEN r.PublishedAtUtc ELSE SYSUTCDATETIME() END, "
              "r.UpdatedAtUtc = SYSUTCDATETIME() " +
                  scopeSql
            : "UPDATE r SET r.IsPublished = 0, "
              "r.PublishedAtUtc = NULL, "
              "r.UpdatedAtUtc = SYSUTCDATETIME() " +
                  scopeSql;
    // scopeSql starts with FROM, which is exactly the UPDATE..FROM
    // shape SQL Server wants here.
    if (!runExecute(db, res, "Teacher results publish", updateSql,
                    scopeParams)) {
        return;
    }
    writeAudit(db, user.userId,
               publish ? "PublishResults" : "UnpublishResults", "Result",
               classId,
               {{"classId", classId},
                {"classLabel", access.label},
                {"subjectId", subjectId},
                {"subjectName", subject.name},
                {"examTerm", examTerm},
                {"termName", examTerm},
                {"resultCount", totalCount}});

    sendJson(res, 200,
             {{"message", publish ? "Results published successfully."
                                  : "Results unpublished successfully."},
              {"classId", classId},
              {"subjectId", subjectId},
              {"examTerm", examTerm},
              {"publishedCount", publish ? totalCount : 0},
              {"unpublishedCount", publish ? 0 : totalCount},
              {"totalCount", totalCount}});
}

// ==================================================================
// Quizzes
// ==================================================================

json quizJson(const DbRow& row, long long currentTeacherId,
              const std::string& today) {
    const std::string quizDate = row.at("QuizDate").value;
    return {{"id", row.at("Id").asInt()},
            {"classId", row.at("ClassId").asInt()},
            {"classLabel", row.at("ClassLabel").value},
            {"subjectId", row.at("SubjectId").asInt()},
            {"subjectName", row.at("SubjectName").value},
            {"quizDate", quizDate},
            {"topic", row.at("Topic").value},
            {"totalMarks", decimalOrNull(row.at("TotalMarks"))},
            {"teacherId", row.at("TeacherId").asInt()},
            {"teacherName", row.at("TeacherName").value},
            {"isOwn", row.at("TeacherId").asInt() == currentTeacherId},
            {"isPast", quizDate < today}};
}

const char* kQuizSelect =
    "SELECT q.Id AS Id, q.ClassId AS ClassId, "
    "c.Name + '-' + sec.Name AS ClassLabel, "
    "q.SubjectId AS SubjectId, sub.Name AS SubjectName, "
    "CONVERT(VARCHAR(10), q.QuizDate, 23) AS QuizDate, "
    "q.Topic AS Topic, q.TotalMarks AS TotalMarks, "
    "q.TeacherId AS TeacherId, t.FullName AS TeacherName "
    "FROM dbo.Quizzes q "
    "JOIN dbo.Classes c ON c.Id = q.ClassId "
    "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
    "JOIN dbo.Subjects sub ON sub.Id = q.SubjectId "
    "JOIN dbo.Teachers t ON t.Id = q.TeacherId ";

// GET /api/teacher/quizzes?classId=
// Quizzes in assigned classes (all teachers'), upcoming first
// (soonest first), then past ones newest first.
void listQuizzes(const Database& db, const httplib::Request& req,
                 httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/false)) return;
    bool classPresent = false;
    long long classId = 0;
    if (!optionalIdParam(req, "classId", classPresent, classId)) {
        sendError(res, 400, "classId must be a positive number.");
        return;
    }
    if (classPresent) {
        ClassAccess access;
        if (!checkClassAccess(db, res, user, classId, access)) return;
    }
    std::vector<AssignedClass> classes;
    if (!loadAssignedClasses(db, res, user.teacherId, classes)) return;

    const std::string today = todayPkt();
    std::string sql = std::string(kQuizSelect) +
        "WHERE c.IsActive = 1 AND EXISTS ("
        "  SELECT 1 FROM dbo.TeacherAssignments ta "
        "  WHERE ta.TeacherId = CAST(? AS INT) "
        "    AND ta.ClassId = q.ClassId) ";
    std::vector<std::string> parameters{std::to_string(user.teacherId)};
    if (classPresent) {
        sql += "AND q.ClassId = CAST(? AS INT) ";
        parameters.push_back(std::to_string(classId));
    }
    sql +=
        "ORDER BY CASE WHEN q.QuizDate >= CAST(? AS DATE) "
        "THEN 0 ELSE 1 END, "
        "CASE WHEN q.QuizDate >= CAST(? AS DATE) THEN q.QuizDate END ASC, "
        "CASE WHEN q.QuizDate < CAST(? AS DATE) THEN q.QuizDate END DESC, "
        "q.Id";
    parameters.insert(parameters.end(), {today, today, today});

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher quizzes list", sql, parameters, rows)) {
        return;
    }
    json quizzes = json::array();
    for (const DbRow& row : rows) {
        quizzes.push_back(quizJson(row, user.teacherId, today));
    }
    sendJson(res, 200,
             {{"assignedClassCount", static_cast<long long>(classes.size())},
              {"classes", classesJson(classes)},
              {"quizzes", quizzes}});
}

// Shared quiz field validation. dateField accepts "date" (the
// documented name) or "quizDate". When checkNotPast is false the
// caller has already decided the date may stay in the past (editing
// a past quiz without changing its date).
bool validateQuizFields(const json& body, long long& classId,
                        long long& subjectId, std::string& date,
                        std::string& topic, double& totalMarks,
                        bool checkNotPast, std::string& error) {
    if (!requiredId(body, "classId", "Class", classId, error) ||
        !requiredId(body, "subjectId", "Subject", subjectId, error) ||
        !requiredText(body, "topic", "Topic", 200, topic, error)) {
        return false;
    }
    const char* dateName =
        body.contains("date") && !body["date"].is_null() ? "date"
                                                         : "quizDate";
    if (!requiredText(body, dateName, "Quiz date", 10, date, error)) {
        return false;
    }
    if (!isValidDate(date)) {
        error = "Quiz date must be a valid date (YYYY-MM-DD).";
        return false;
    }
    if (checkNotPast && date < todayPkt()) {
        error = "Quiz date cannot be in the past.";
        return false;
    }
    bool present = false;
    if (!marksValue(body, "totalMarks", "Total marks", true, present,
                    totalMarks, error)) {
        return false;
    }
    if (totalMarks <= 0 || totalMarks > kMaxMarks) {
        error = "Total marks must be more than 0 and at most 10000.";
        return false;
    }
    return true;
}

// POST /api/teacher/quizzes {classId, subjectId, date, topic, totalMarks}
void createQuiz(const Database& db, const httplib::Request& req,
                httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    long long classId = 0;
    long long subjectId = 0;
    std::string date;
    std::string topic;
    double totalMarks = 0;
    std::string error;
    if (!validateQuizFields(body, classId, subjectId, date, topic,
                            totalMarks, /*checkNotPast=*/true, error)) {
        sendError(res, 400, error);
        return;
    }
    ClassAccess access;
    SubjectInfo subject;
    if (!checkTeachesSubject(db, res, user, classId, subjectId, access,
                             subject)) {
        return;
    }
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher quiz create",
                  "INSERT INTO dbo.Quizzes (ClassId, SubjectId, TeacherId, "
                  "QuizDate, Topic, TotalMarks) OUTPUT INSERTED.Id AS Id "
                  "VALUES (CAST(? AS INT), CAST(? AS INT), "
                  "CAST(? AS INT), CAST(? AS DATE), ?, "
                  "CAST(? AS DECIMAL(8,2)))",
                  {std::to_string(classId), std::to_string(subjectId),
                   std::to_string(user.teacherId), date, topic,
                   decimalText(totalMarks)},
                  rows)) {
        return;
    }
    const long long quizId = rows.empty() ? 0 : rows[0].at("Id").asInt();
    writeAudit(db, user.userId, "CreateQuiz", "Quiz", quizId,
               {{"classId", classId},
                {"classLabel", access.label},
                {"subjectId", subjectId},
                {"subjectName", subject.name},
                {"quizDate", date},
                {"topic", topic}});

    sendJson(res, 201,
             {{"message", "Quiz scheduled successfully."},
              {"id", quizId},
              {"quiz",
               {{"id", quizId},
                {"classId", classId},
                {"classLabel", access.label},
                {"subjectId", subjectId},
                {"subjectName", subject.name},
                {"quizDate", date},
                {"topic", topic},
                {"totalMarks", round2(totalMarks)},
                {"teacherId", user.teacherId},
                {"teacherName", user.displayName},
                {"isOwn", true},
                {"isPast", false}}}});
}

// Loads one quiz row (kQuizSelect shape). Sends 404 when missing.
bool loadQuiz(const Database& db, httplib::Response& res, long long quizId,
              DbRow& row) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher quiz lookup",
                  std::string(kQuizSelect) + "WHERE q.Id = CAST(? AS INT)",
                  {std::to_string(quizId)}, rows)) {
        return false;
    }
    if (rows.empty()) {
        sendError(res, 404, "Quiz not found.");
        return false;
    }
    row = rows[0];
    return true;
}

// PUT /api/teacher/quizzes/{id}
// Own quizzes only. Fields may be partial: anything omitted keeps its
// current value. A changed date must be today/future; keeping a past
// date while fixing the topic/marks is allowed.
void updateQuiz(const Database& db, const httplib::Request& req,
                httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;
    long long quizId = 0;
    if (!parsePathId(req, res, quizId)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    DbRow existing;
    if (!loadQuiz(db, res, quizId, existing)) return;
    if (existing.at("TeacherId").asInt() != user.teacherId) {
        sendError(res, 403, "You can only edit quizzes added by you.");
        return;
    }

    // Merge: start from current values, overlay what was sent.
    json merged = json::object();
    merged["classId"] = existing.at("ClassId").asInt();
    merged["subjectId"] = existing.at("SubjectId").asInt();
    merged["date"] = existing.at("QuizDate").value;
    merged["topic"] = existing.at("Topic").value;
    merged["totalMarks"] =
        std::strtod(existing.at("TotalMarks").value.c_str(), nullptr);
    for (const char* name :
         {"classId", "subjectId", "date", "quizDate", "topic",
          "totalMarks"}) {
        if (body.contains(name) && !body[name].is_null()) {
            merged[name] = body[name];
        }
    }
    if (merged.contains("quizDate") && !body.contains("date")) {
        merged["date"] = merged["quizDate"];
    }

    long long classId = 0;
    long long subjectId = 0;
    std::string date;
    std::string topic;
    double totalMarks = 0;
    std::string error;
    // Only a genuinely different date must be today/future; resending
    // the same past date (a full edit form does this) is fine.
    std::string sentDate;
    if (body.contains("date") && body["date"].is_string()) {
        sentDate = trim(body["date"].get<std::string>());
    } else if (body.contains("quizDate") && body["quizDate"].is_string()) {
        sentDate = trim(body["quizDate"].get<std::string>());
    }
    const bool dateChanged =
        !sentDate.empty() && sentDate != existing.at("QuizDate").value;
    if (!validateQuizFields(merged, classId, subjectId, date, topic,
                            totalMarks, dateChanged, error)) {
        sendError(res, 400, error);
        return;
    }
    ClassAccess access;
    SubjectInfo subject;
    if (!checkTeachesSubject(db, res, user, classId, subjectId, access,
                             subject)) {
        return;
    }
    if (!runExecute(db, res, "Teacher quiz update",
                    "UPDATE dbo.Quizzes SET ClassId = CAST(? AS INT), "
                    "SubjectId = CAST(? AS INT), "
                    "QuizDate = CAST(? AS DATE), Topic = ?, "
                    "TotalMarks = CAST(? AS DECIMAL(8,2)) "
                    "WHERE Id = CAST(? AS INT) "
                    "AND TeacherId = CAST(? AS INT)",
                    {std::to_string(classId), std::to_string(subjectId),
                     date, topic, decimalText(totalMarks),
                     std::to_string(quizId),
                     std::to_string(user.teacherId)})) {
        return;
    }
    writeAudit(db, user.userId, "UpdateQuiz", "Quiz", quizId,
               {{"classId", classId},
                {"classLabel", access.label},
                {"subjectId", subjectId},
                {"subjectName", subject.name},
                {"quizDate", date},
                {"topic", topic}});

    DbRow updated;
    if (!loadQuiz(db, res, quizId, updated)) return;
    sendJson(res, 200,
             {{"message", "Quiz updated successfully."},
              {"id", quizId},
              {"quiz", quizJson(updated, user.teacherId, todayPkt())}});
}

// DELETE /api/teacher/quizzes/{id}  (own only)
void deleteQuiz(const Database& db, const httplib::Request& req,
                httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;
    long long quizId = 0;
    if (!parsePathId(req, res, quizId)) return;

    DbRow existing;
    if (!loadQuiz(db, res, quizId, existing)) return;
    if (existing.at("TeacherId").asInt() != user.teacherId) {
        sendError(res, 403, "You can only delete quizzes added by you.");
        return;
    }
    if (!runExecute(db, res, "Teacher quiz delete",
                    "DELETE FROM dbo.Quizzes WHERE Id = CAST(? AS INT) "
                    "AND TeacherId = CAST(? AS INT)",
                    {std::to_string(quizId),
                     std::to_string(user.teacherId)})) {
        return;
    }
    writeAudit(db, user.userId, "DeleteQuiz", "Quiz", quizId,
               {{"classId", existing.at("ClassId").asInt()},
                {"classLabel", existing.at("ClassLabel").value},
                {"subjectName", existing.at("SubjectName").value},
                {"quizDate", existing.at("QuizDate").value},
                {"topic", existing.at("Topic").value}});
    sendJson(res, 200, {{"message", "Quiz deleted successfully."}});
}

// ==================================================================
// Homework
// ==================================================================

json homeworkJson(const DbRow& row, long long currentTeacherId,
                  const std::string& today) {
    const std::string dueDate = row.at("DueDate").value;
    return {{"id", row.at("Id").asInt()},
            {"classId", row.at("ClassId").asInt()},
            {"classLabel", row.at("ClassLabel").value},
            {"subjectId", row.at("SubjectId").asInt()},
            {"subjectName", row.at("SubjectName").value},
            {"description", row.at("Description").value},
            {"assignedDate", row.at("AssignedDate").value},
            {"dueDate", dueDate},
            {"teacherId", row.at("TeacherId").asInt()},
            {"teacherName", row.at("TeacherName").value},
            {"isOwn", row.at("TeacherId").asInt() == currentTeacherId},
            {"isOverdue", dueDate < today}};
}

const char* kHomeworkSelect =
    "SELECT h.Id AS Id, h.ClassId AS ClassId, "
    "c.Name + '-' + sec.Name AS ClassLabel, "
    "h.SubjectId AS SubjectId, sub.Name AS SubjectName, "
    "h.Description AS Description, "
    "CONVERT(VARCHAR(10), h.AssignedDate, 23) AS AssignedDate, "
    "CONVERT(VARCHAR(10), h.DueDate, 23) AS DueDate, "
    "h.TeacherId AS TeacherId, t.FullName AS TeacherName "
    "FROM dbo.Homework h "
    "JOIN dbo.Classes c ON c.Id = h.ClassId "
    "JOIN dbo.Sections sec ON sec.Id = c.SectionId "
    "JOIN dbo.Subjects sub ON sub.Id = h.SubjectId "
    "JOIN dbo.Teachers t ON t.Id = h.TeacherId ";

// GET /api/teacher/homework?classId=&subjectId=&date=
// Homework in assigned classes (all teachers'), newest assigned
// first. date filters AssignedDate (the diary date).
void listHomework(const Database& db, const httplib::Request& req,
                  httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/false)) return;
    bool classPresent = false;
    bool subjectPresent = false;
    long long classId = 0;
    long long subjectId = 0;
    if (!optionalIdParam(req, "classId", classPresent, classId) ||
        !optionalIdParam(req, "subjectId", subjectPresent, subjectId)) {
        sendError(res, 400, "classId and subjectId must be positive numbers.");
        return;
    }
    const std::string date = trim(req.get_param_value("date"));
    if (!date.empty() && !isValidDate(date)) {
        sendError(res, 400, "date must be a valid date (YYYY-MM-DD).");
        return;
    }
    if (classPresent && subjectPresent) {
        ClassAccess access;
        SubjectInfo subject;
        if (!checkTeachesSubject(db, res, user, classId, subjectId, access,
                                 subject)) {
            return;
        }
    } else if (classPresent) {
        ClassAccess access;
        if (!checkClassAccess(db, res, user, classId, access)) return;
    }
    std::vector<AssignedClass> classes;
    if (!loadAssignedClasses(db, res, user.teacherId, classes)) return;

    std::string sql = std::string(kHomeworkSelect) +
        "WHERE c.IsActive = 1 AND EXISTS ("
        "  SELECT 1 FROM dbo.TeacherAssignments ta "
        "  WHERE ta.TeacherId = CAST(? AS INT) "
        "    AND ta.ClassId = h.ClassId) ";
    std::vector<std::string> parameters{std::to_string(user.teacherId)};
    if (classPresent) {
        sql += "AND h.ClassId = CAST(? AS INT) ";
        parameters.push_back(std::to_string(classId));
    }
    if (subjectPresent) {
        sql += "AND h.SubjectId = CAST(? AS INT) ";
        parameters.push_back(std::to_string(subjectId));
    }
    if (!date.empty()) {
        sql += "AND h.AssignedDate = CAST(? AS DATE) ";
        parameters.push_back(date);
    }
    sql += "ORDER BY h.AssignedDate DESC, h.DueDate ASC, h.Id DESC";

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher homework list", sql, parameters, rows)) {
        return;
    }
    const std::string today = todayPkt();
    json homework = json::array();
    for (const DbRow& row : rows) {
        homework.push_back(homeworkJson(row, user.teacherId, today));
    }
    sendJson(res, 200,
             {{"assignedClassCount", static_cast<long long>(classes.size())},
              {"classes", classesJson(classes)},
              {"homework", homework}});
}

// POST /api/teacher/homework {classId, subjectId, description, dueDate}
// AssignedDate is always Pakistan today; dueDate must be today/future.
void createHomework(const Database& db, const httplib::Request& req,
                    httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    long long classId = 0;
    long long subjectId = 0;
    std::string description;
    std::string dueDate;
    std::string error;
    if (!requiredId(body, "classId", "Class", classId, error) ||
        !requiredId(body, "subjectId", "Subject", subjectId, error) ||
        !requiredText(body, "description", "Description", 1000,
                      description, error) ||
        !requiredText(body, "dueDate", "Due date", 10, dueDate, error)) {
        sendError(res, 400, error);
        return;
    }
    if (!isValidDate(dueDate)) {
        sendError(res, 400, "Due date must be a valid date (YYYY-MM-DD).");
        return;
    }
    const std::string today = todayPkt();
    if (dueDate < today) {
        sendError(res, 400, "Due date cannot be before today.");
        return;
    }
    ClassAccess access;
    SubjectInfo subject;
    if (!checkTeachesSubject(db, res, user, classId, subjectId, access,
                             subject)) {
        return;
    }
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher homework create",
                  "INSERT INTO dbo.Homework (ClassId, SubjectId, TeacherId, "
                  "Description, AssignedDate, DueDate) "
                  "OUTPUT INSERTED.Id AS Id VALUES "
                  "(CAST(? AS INT), CAST(? AS INT), CAST(? AS INT), ?, "
                  "CAST(? AS DATE), CAST(? AS DATE))",
                  {std::to_string(classId), std::to_string(subjectId),
                   std::to_string(user.teacherId), description, today,
                   dueDate},
                  rows)) {
        return;
    }
    const long long homeworkId = rows.empty() ? 0 : rows[0].at("Id").asInt();
    writeAudit(db, user.userId, "CreateHomework", "Homework", homeworkId,
               {{"classId", classId},
                {"classLabel", access.label},
                {"subjectId", subjectId},
                {"subjectName", subject.name},
                {"assignedDate", today},
                {"dueDate", dueDate}});

    sendJson(res, 201,
             {{"message", "Homework added successfully."},
              {"id", homeworkId},
              {"homework",
               {{"id", homeworkId},
                {"classId", classId},
                {"classLabel", access.label},
                {"subjectId", subjectId},
                {"subjectName", subject.name},
                {"description", description},
                {"assignedDate", today},
                {"dueDate", dueDate},
                {"teacherId", user.teacherId},
                {"teacherName", user.displayName},
                {"isOwn", true},
                {"isOverdue", false}}}});
}

bool loadHomework(const Database& db, httplib::Response& res,
                  long long homeworkId, DbRow& row) {
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher homework lookup",
                  std::string(kHomeworkSelect) +
                      "WHERE h.Id = CAST(? AS INT)",
                  {std::to_string(homeworkId)}, rows)) {
        return false;
    }
    if (rows.empty()) {
        sendError(res, 404, "Homework not found.");
        return false;
    }
    row = rows[0];
    return true;
}

// PUT /api/teacher/homework/{id}
// {description?, dueDate?, classId?, subjectId?}
// Own only; omitted fields keep their value. The edit form may move
// the homework to another class/subject this teacher teaches. Due
// date must stay on or after the original assigned date.
void updateHomework(const Database& db, const httplib::Request& req,
                    httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;
    long long homeworkId = 0;
    if (!parsePathId(req, res, homeworkId)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    DbRow existing;
    if (!loadHomework(db, res, homeworkId, existing)) return;
    if (existing.at("TeacherId").asInt() != user.teacherId) {
        sendError(res, 403, "You can only edit homework added by you.");
        return;
    }
    const bool hasDescription =
        body.contains("description") && !body["description"].is_null();
    const bool hasDueDate =
        body.contains("dueDate") && !body["dueDate"].is_null();
    const bool hasClass =
        body.contains("classId") && !body["classId"].is_null();
    const bool hasSubject =
        body.contains("subjectId") && !body["subjectId"].is_null();
    if (!hasDescription && !hasDueDate && !hasClass && !hasSubject) {
        sendError(res, 400,
                  "Nothing to update. Send description, dueDate, "
                  "classId and/or subjectId.");
        return;
    }
    long long classId = existing.at("ClassId").asInt();
    long long subjectId = existing.at("SubjectId").asInt();
    std::string idError;
    if ((hasClass &&
         !requiredId(body, "classId", "Class", classId, idError)) ||
        (hasSubject &&
         !requiredId(body, "subjectId", "Subject", subjectId, idError))) {
        sendError(res, 400, idError);
        return;
    }
    ClassAccess access;
    SubjectInfo subject;
    if (!checkTeachesSubject(db, res, user, classId, subjectId, access,
                             subject)) {
        return;
    }
    std::string description = existing.at("Description").value;
    std::string dueDate = existing.at("DueDate").value;
    std::string error;
    if (hasDescription &&
        !requiredText(body, "description", "Description", 1000,
                      description, error)) {
        sendError(res, 400, error);
        return;
    }
    if (hasDueDate &&
        !requiredText(body, "dueDate", "Due date", 10, dueDate, error)) {
        sendError(res, 400, error);
        return;
    }
    if (!isValidDate(dueDate)) {
        sendError(res, 400, "Due date must be a valid date (YYYY-MM-DD).");
        return;
    }
    if (dueDate < existing.at("AssignedDate").value) {
        sendError(res, 400,
                  "Due date cannot be before the assigned date (" +
                      existing.at("AssignedDate").value + ").");
        return;
    }
    if (!runExecute(db, res, "Teacher homework update",
                    "UPDATE dbo.Homework SET ClassId = CAST(? AS INT), "
                    "SubjectId = CAST(? AS INT), Description = ?, "
                    "DueDate = CAST(? AS DATE) "
                    "WHERE Id = CAST(? AS INT) "
                    "AND TeacherId = CAST(? AS INT)",
                    {std::to_string(classId), std::to_string(subjectId),
                     description, dueDate, std::to_string(homeworkId),
                     std::to_string(user.teacherId)})) {
        return;
    }
    writeAudit(db, user.userId, "UpdateHomework", "Homework", homeworkId,
               {{"classId", classId},
                {"classLabel", access.label},
                {"subjectId", subjectId},
                {"subjectName", subject.name},
                {"dueDate", dueDate}});

    DbRow updated;
    if (!loadHomework(db, res, homeworkId, updated)) return;
    sendJson(res, 200,
             {{"message", "Homework updated successfully."},
              {"id", homeworkId},
              {"homework",
               homeworkJson(updated, user.teacherId, todayPkt())}});
}

// DELETE /api/teacher/homework/{id}  (own only)
void deleteHomework(const Database& db, const httplib::Request& req,
                    httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;
    long long homeworkId = 0;
    if (!parsePathId(req, res, homeworkId)) return;

    DbRow existing;
    if (!loadHomework(db, res, homeworkId, existing)) return;
    if (existing.at("TeacherId").asInt() != user.teacherId) {
        sendError(res, 403, "You can only delete homework added by you.");
        return;
    }
    if (!runExecute(db, res, "Teacher homework delete",
                    "DELETE FROM dbo.Homework WHERE Id = CAST(? AS INT) "
                    "AND TeacherId = CAST(? AS INT)",
                    {std::to_string(homeworkId),
                     std::to_string(user.teacherId)})) {
        return;
    }
    writeAudit(db, user.userId, "DeleteHomework", "Homework", homeworkId,
               {{"classId", existing.at("ClassId").asInt()},
                {"classLabel", existing.at("ClassLabel").value},
                {"subjectName", existing.at("SubjectName").value},
                {"dueDate", existing.at("DueDate").value}});
    sendJson(res, 200, {{"message", "Homework deleted successfully."}});
}

// ==================================================================
// Timetable
// ==================================================================

std::string dayName(int dayOfWeek) {
    static const char* kDays[] = {"",       "Monday", "Tuesday",
                                  "Wednesday", "Thursday", "Friday"};
    if (dayOfWeek < 1 || dayOfWeek > 5) return "Day " + std::to_string(dayOfWeek);
    return kDays[dayOfWeek];
}

// Strict "HH:MM" (a trailing ":00" seconds part is also accepted and
// dropped). Returns minutes since midnight, or -1 when invalid.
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

// GET /api/teacher/timetable/{classId}
// Assigned class only. Draft wins over Published when both exist
// (work in progress); status "None" when the class has no entries.
void getTimetable(const Database& db, const httplib::Request& req,
                  httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/false)) return;
    long long classId = 0;
    if (!parsePathId(req, res, classId)) return;
    ClassAccess access;
    if (!checkClassAccess(db, res, user, classId, access)) return;
    std::vector<AssignedClass> classes;
    if (!loadAssignedClasses(db, res, user.teacherId, classes)) return;

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher timetable entries",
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

    // Subjects linked to this class (the lesson subject choices).
    if (!runQuery(db, res, "Teacher timetable subjects",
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

    // Active teachers (the lesson teacher choices).
    if (!runQuery(db, res, "Teacher timetable teachers",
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

    sendJson(res, 200,
             {{"assignedClassCount", static_cast<long long>(classes.size())},
              {"classId", classId},
              {"classLabel", access.label},
              {"status", status},
              {"entries", entries},
              {"subjects", subjects},
              {"teachers", teachers}});
}

struct TimetableEntry {
    int dayOfWeek = 0;
    int periodNumber = 0;
    std::string entryType;  // Lesson / Break
    long long subjectId = 0;  // 0 = none (Break)
    long long teacherId = 0;  // 0 = none (Break)
    std::string startTime;    // HH:MM
    std::string endTime;      // HH:MM
    int startMinutes = 0;
    int endMinutes = 0;
    std::string room;  // empty = NULL
};

std::string describeEntry(const TimetableEntry& entry,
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

// PUT /api/teacher/timetable/{classId} {status, entries:[...]}
// Any teacher assigned to the class may edit its timetable. The whole
// set for that status is replaced in one transaction; the other
// status is left untouched (publishing does not delete the draft).
// Clashes: overlapping entries inside the submitted set, and a lesson
// teacher already teaching at an overlapping time in the Published
// timetable of another class. Draft saves anyway and returns the
// clashes as warnings; Publish with clashes is 409 and saves nothing.
void saveTimetable(const Database& db, const httplib::Request& req,
                   httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;
    long long classId = 0;
    if (!parsePathId(req, res, classId)) return;
    ClassAccess access;
    if (!checkClassAccess(db, res, user, classId, access)) return;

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

    // Subjects linked to the class and active teachers, for
    // validation and for readable clash messages.
    std::map<long long, std::string> subjectNames;
    std::map<long long, std::string> teacherNames;
    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher timetable save subjects",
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
    if (!runQuery(db, res, "Teacher timetable save teachers",
                  "SELECT Id AS Id, FullName AS FullName "
                  "FROM dbo.Teachers WHERE IsActive = 1",
                  {}, rows)) {
        return;
    }
    for (const DbRow& row : rows) {
        teacherNames[row.at("Id").asInt()] = row.at("FullName").value;
    }

    // Validate every submitted entry.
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
        if (!seenDayPeriod
                 .emplace(entry.dayOfWeek, entry.periodNumber)
                 .second) {
            sendError(res, 400,
                      "Duplicate entry for " + dayName(entry.dayOfWeek) +
                          " period " +
                          std::to_string(entry.periodNumber) + ".");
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
            !requiredText(item, "endTime", "End time", 8, endText,
                          error)) {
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
                              std::to_string(entry.periodNumber) +
                              ": " + error);
                return;
            }
            if (subjectNames.count(entry.subjectId) == 0) {
                sendError(res, 400,
                          dayName(entry.dayOfWeek) + " period " +
                              std::to_string(entry.periodNumber) +
                              ": that subject is not linked to class " +
                              access.label + ".");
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
        // Break entries always store subject/teacher as NULL, whatever
        // the client sent.
        entries.push_back(entry);
    }

    // ---- Clash detection -------------------------------------------
    json clashes = json::array();
    // (a) Overlaps inside the submitted set (same class, same day).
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
                          " in class " + access.label + "."}});
            }
        }
    }
    // (b) Lesson teacher already busy in another class's Published
    // timetable. This class's own Published set is excluded because
    // publishing replaces it.
    std::set<long long> lessonTeacherIds;
    for (const TimetableEntry& entry : entries) {
        if (entry.entryType == "Lesson") {
            lessonTeacherIds.insert(entry.teacherId);
        }
    }
    if (!lessonTeacherIds.empty()) {
        if (!runQuery(db, res, "Teacher timetable clash check",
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
            const int otherDay = static_cast<int>(row.at("DayOfWeek").asInt());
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
                              " in class " + access.label + "."}});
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

    // Replace the whole set for this status in one transaction batch.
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
        parameters.push_back(entry.subjectId > 0
                                 ? std::to_string(entry.subjectId)
                                 : "");
        parameters.push_back(entry.teacherId > 0
                                 ? std::to_string(entry.teacherId)
                                 : "");
        parameters.push_back(entry.startTime);
        parameters.push_back(entry.endTime);
        parameters.push_back(entry.room);
        parameters.push_back(status);
    }
    sql += "COMMIT TRANSACTION;";
    if (!runExecute(db, res, "Teacher timetable save", sql, parameters,
                    "The timetable was just saved by someone else. "
                    "Please refresh and try again.")) {
        return;
    }

    writeAudit(db, user.userId, "SaveTimetable", "Timetable", classId,
               {{"classId", classId},
                {"classLabel", access.label},
                {"status", status},
                {"entryCount", static_cast<long long>(entries.size())},
                {"clashCount", static_cast<long long>(clashes.size())}});

    sendJson(res, 200,
             {{"message", status == "Published"
                              ? "Timetable published successfully."
                              : "Timetable draft saved successfully."},
              {"saved", true},
              {"status", status},
              {"classId", classId},
              {"classLabel", access.label},
              {"entryCount", static_cast<long long>(entries.size())},
              {"warnings", clashes},
              {"clashes", clashes}});
}

// ==================================================================
// Announcements
// ==================================================================

json announcementJson(const DbRow& row, long long currentUserId) {
    const bool isSchoolWide = row.at("ClassId").isNull;
    return {{"id", row.at("Id").asInt()},
            {"classId", intOrNull(row.at("ClassId"))},
            {"classLabel", textOrNull(row.at("ClassLabel"))},
            {"isSchoolWide", isSchoolWide},
            {"message", row.at("Message").value},
            {"authorName", row.at("AuthorName").value},
            {"isOwn", row.at("AuthorUserId").asInt() == currentUserId},
            {"createdAtUtc", row.at("CreatedAtUtc").value},
            {"expiresAtUtc", row.at("ExpiresAtUtc").value},
            {"timeLeftMinutes", row.at("TimeLeftMinutes").asInt()}};
}

const char* kAnnouncementSelect =
    "SELECT a.Id AS Id, a.ClassId AS ClassId, "
    "CASE WHEN a.ClassId IS NULL THEN NULL "
    "ELSE c.Name + '-' + sec.Name END AS ClassLabel, "
    "a.Message AS Message, a.AuthorUserId AS AuthorUserId, "
    "COALESCE(t.FullName, CASE WHEN u.Role = 'Admin' "
    "THEN 'Administrator' ELSE u.LoginId END) AS AuthorName, "
    "CONVERT(VARCHAR(19), a.CreatedAtUtc, 126) + 'Z' AS CreatedAtUtc, "
    "CONVERT(VARCHAR(19), a.ExpiresAtUtc, 126) + 'Z' AS ExpiresAtUtc, "
    "(DATEDIFF(SECOND, SYSUTCDATETIME(), a.ExpiresAtUtc) + 59) / 60 "
    "AS TimeLeftMinutes "
    "FROM dbo.Announcements a "
    "JOIN dbo.Users u ON u.Id = a.AuthorUserId "
    "LEFT JOIN dbo.Teachers t ON t.Id = u.TeacherId "
    "LEFT JOIN dbo.Classes c ON c.Id = a.ClassId "
    "LEFT JOIN dbo.Sections sec ON sec.Id = c.SectionId ";

// GET /api/teacher/announcements
// Active only (not yet expired): school-wide plus assigned classes,
// newest first.
void listAnnouncements(const Database& db, const httplib::Request& req,
                       httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/false)) return;
    std::vector<AssignedClass> classes;
    if (!loadAssignedClasses(db, res, user.teacherId, classes)) return;

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher announcements list",
                  std::string(kAnnouncementSelect) +
                      "WHERE a.ExpiresAtUtc > SYSUTCDATETIME() "
                      "AND (a.ClassId IS NULL OR EXISTS ("
                      "  SELECT 1 FROM dbo.TeacherAssignments ta "
                      "  JOIN dbo.Classes ac ON ac.Id = ta.ClassId "
                      "    AND ac.IsActive = 1 "
                      "  WHERE ta.TeacherId = CAST(? AS INT) "
                      "    AND ta.ClassId = a.ClassId)) "
                      "ORDER BY a.CreatedAtUtc DESC, a.Id DESC",
                  {std::to_string(user.teacherId)}, rows)) {
        return;
    }
    json announcements = json::array();
    for (const DbRow& row : rows) {
        announcements.push_back(announcementJson(row, user.userId));
    }
    sendJson(res, 200,
             {{"assignedClassCount", static_cast<long long>(classes.size())},
              {"classes", classesJson(classes)},
              {"announcements", announcements}});
}

// POST /api/teacher/announcements {classId, message}
// Assigned class only, never school-wide; expires 24 hours from now.
void createAnnouncement(const Database& db, const httplib::Request& req,
                        httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;
    json body;
    if (!parseBody(req, res, body)) return;

    long long classId = 0;
    std::string message;
    std::string error;
    if (!requiredId(body, "classId", "Class", classId, error) ||
        !requiredText(body, "message", "Message", 1000, message, error)) {
        sendError(res, 400, error);
        return;
    }
    ClassAccess access;
    if (!checkClassAccess(db, res, user, classId, access)) return;

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher announcement create",
                  "INSERT INTO dbo.Announcements (AuthorUserId, ClassId, "
                  "Message, ExpiresAtUtc) OUTPUT INSERTED.Id AS Id "
                  "VALUES (CAST(? AS INT), CAST(? AS INT), ?, "
                  "DATEADD(HOUR, 24, SYSUTCDATETIME()))",
                  {std::to_string(user.userId), std::to_string(classId),
                   message},
                  rows)) {
        return;
    }
    const long long announcementId =
        rows.empty() ? 0 : rows[0].at("Id").asInt();
    writeAudit(db, user.userId, "CreateAnnouncement", "Announcement",
               announcementId,
               {{"classId", classId}, {"classLabel", access.label}});

    // Re-read so created/expires/time-left come from the database.
    if (!runQuery(db, res, "Teacher announcement read back",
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
              {"id", announcementId},
              {"announcement", announcement}});
}

// DELETE /api/teacher/announcements/{id}  (own author only)
void deleteAnnouncement(const Database& db, const httplib::Request& req,
                        httplib::Response& res) {
    CurrentUser user;
    if (!guardTeacher(db, req, res, user, /*needsCsrf=*/true)) return;
    long long announcementId = 0;
    if (!parsePathId(req, res, announcementId)) return;

    std::vector<DbRow> rows;
    if (!runQuery(db, res, "Teacher announcement lookup",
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
    if (rows[0].at("AuthorUserId").asInt() != user.userId) {
        sendError(res, 403,
                  "You can only delete announcements posted by you.");
        return;
    }
    const json classId = intOrNull(rows[0].at("ClassId"));
    if (!runExecute(db, res, "Teacher announcement delete",
                    "DELETE FROM dbo.Announcements "
                    "WHERE Id = CAST(? AS INT) "
                    "AND AuthorUserId = CAST(? AS INT)",
                    {std::to_string(announcementId),
                     std::to_string(user.userId)})) {
        return;
    }
    writeAudit(db, user.userId, "DeleteAnnouncement", "Announcement",
               announcementId, {{"classId", classId}});
    sendJson(res, 200, {{"message", "Announcement deleted successfully."}});
}

}  // namespace

void registerTeacherExtraRoutes(httplib::Server& server,
                                 const Database& db) {
    server.Get("/api/teacher/results/terms",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listResultTerms(db, req, res);
               });
    server.Get("/api/teacher/results/students",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listResultStudents(db, req, res);
               });
    server.Get("/api/teacher/results",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listResults(db, req, res);
               });
    server.Post("/api/teacher/results",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createResult(db, req, res);
                });
    server.Post("/api/teacher/results/publish",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    setResultsPublished(db, req, res, /*publish=*/true);
                });
    server.Post("/api/teacher/results/unpublish",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    setResultsPublished(db, req, res, /*publish=*/false);
                });
    server.Put(R"(/api/teacher/results/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   updateResult(db, req, res);
               });

    server.Get("/api/teacher/quizzes",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listQuizzes(db, req, res);
               });
    server.Post("/api/teacher/quizzes",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createQuiz(db, req, res);
                });
    server.Put(R"(/api/teacher/quizzes/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   updateQuiz(db, req, res);
               });
    server.Delete(R"(/api/teacher/quizzes/([^/]+))",
                  [&db](const httplib::Request& req,
                        httplib::Response& res) {
                      deleteQuiz(db, req, res);
                  });

    server.Get(R"(/api/teacher/timetable/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   getTimetable(db, req, res);
               });
    server.Put(R"(/api/teacher/timetable/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   saveTimetable(db, req, res);
               });

    server.Get("/api/teacher/homework",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listHomework(db, req, res);
               });
    server.Post("/api/teacher/homework",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createHomework(db, req, res);
                });
    server.Put(R"(/api/teacher/homework/([^/]+))",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   updateHomework(db, req, res);
               });
    server.Delete(R"(/api/teacher/homework/([^/]+))",
                  [&db](const httplib::Request& req,
                        httplib::Response& res) {
                      deleteHomework(db, req, res);
                  });

    server.Get("/api/teacher/announcements",
               [&db](const httplib::Request& req, httplib::Response& res) {
                   listAnnouncements(db, req, res);
               });
    server.Post("/api/teacher/announcements",
                [&db](const httplib::Request& req, httplib::Response& res) {
                    createAnnouncement(db, req, res);
                });
    server.Delete(R"(/api/teacher/announcements/([^/]+))",
                  [&db](const httplib::Request& req,
                        httplib::Response& res) {
                      deleteAnnouncement(db, req, res);
                  });
}
