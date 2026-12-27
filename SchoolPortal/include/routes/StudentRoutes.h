#pragma once
#include <httplib.h>

#include "db/Database.h"
#include "util/Config.h"

// Student routes (Student role only, read-only, so no CSRF
// header is needed; Cache-Control: no-store on every response,
// including the timetable PDF download):
//   GET /api/student/home
//   GET /api/student/result?examTerm=
//   GET /api/student/timetable
//   GET /api/student/timetable/file
//   GET /api/student/attendance?year=&month=
//   GET /api/student/announcements
//   GET /api/student/homework?date=&subjectId=
//   GET /api/student/fees
//
// Conventions (the frontend is built against exactly these):
//   - The student is identified ONLY from the session
//     (CurrentUser.studentId). A studentId sent by the browser is
//     ignored completely, so one student can never read another
//     student's data. A Student account with no student record
//     (studentId 0), a missing student record, or an inactive
//     student record gets 403 on every route.
//   - "Own class" = the class of the student's active enrollment,
//     and that class must itself be active. A student with NO active
//     enrollment is not an error: the profile is still returned with
//     classId/className/sectionName/classLabel/rollNumber/
//     academicYear all null, subjects/quizzes/homework/timetable
//     empty, attendance totals zero, and only school-wide
//     announcements visible. Results and fees do not depend on the
//     enrollment and are still returned.
//   - Dates are Pakistan Standard Time school dates (YYYY-MM-DD).
//     Saturday/Sunday are weekends. Errors: {error: "..."} with
//     400 validation, 401 not logged in, 403 wrong role / inactive
//     student, 404 not found, 500 server error. DECIMAL columns
//     (marks, money) are returned as JSON numbers rounded to
//     2 decimals; percentages are numbers rounded to 1 decimal, or
//     null when nothing is marked / no total exists.
//
// Route decisions:
//   - Home: attendance is the current Pakistan month.
//     workingDaysInMonth = Mon-Fri days of the month minus weekday
//     holidays (school-wide or own class). Upcoming quizzes are own
//     class, QuizDate from today to today+14 days inclusive. The fee
//     shown is simply the latest fee period (FeeYear/FeeMonth desc);
//     status is calculated from payments: Paid when paid >= amount
//     (an amount of 0 is Paid), Partially Paid when some but not all
//     is paid, otherwise Unpaid; no fee row at all is
//     "No Fee Record" with null ids/dates and zero amounts.
//     latestPublishedTerm is the highest-id exam term that has at
//     least one published result for this student (null if none).
//   - Result: only IsPublished = 1 rows for the session student and
//     the selected term are ever returned; unpublished marks never
//     leave the server. With no published row: available=false,
//     subjects=[], totals zero, percentage/grade null. The default
//     term is the latest term (highest id) with a published result
//     for this student, else the latest active term, else null.
//     `terms` lists active terms plus any term with a published
//     result for this student, newest first. A examTerm that is not a
//     positive integer is 400; a term that does not exist is 404.
//     Percentage = obtained/total * 100; quiz marks are shown
//     separately per subject and in totals.quizMarks but are NOT
//     added into the percentage. Grade from the rounded percentage:
//     A+ >= 90, A >= 80, B >= 70, C >= 60, D >= 50, else F.
//   - Timetable: Published entries of the own class only, times as
//     HH:MM. officialFile is the active TimetableFiles row for the
//     own class (null when none). The /file route serves that PDF
//     from config.uploadsPath: the stored name must be a plain file
//     name (no path separators, drive or ".."), the file must start
//     with %PDF-, and it is sent as an attachment with a sanitized
//     original file name. No active row, no class, or a missing file
//     on disk is 404 {error}; a stored file that is not really a PDF
//     is 500 {error} (server data problem, nothing is sent).
//   - Attendance: year/month default to the current Pakistan month;
//     year must be 2000-2100 and month 1-12, else 400. Each day's
//     status precedence: a saved P/A mark wins over everything,
//     then WEEKEND, then H (holiday, including future holidays),
//     then FUTURE, else UNMARKED. holidayTitle is set whenever a
//     holiday exists that day, even when the status is WEEKEND or
//     P/A; a class holiday's title wins over a school-wide one on
//     the same date. totals.holidays counts weekday holidays only
//     and workingDays = Mon-Fri days minus weekday holidays.
//   - Announcements: active only, enforced in SQL
//     (ExpiresAtUtc > SYSUTCDATETIME()); school-wide plus own class,
//     newest first. Author name: teacher/student name, else
//     "Administrator" for an Admin author, else the login id.
//   - Homework: own class only, ordered by dueDate ascending.
//     `date` filters the due date and must be a valid YYYY-MM-DD
//     (400 otherwise); `subjectId` must be a positive integer (400
//     otherwise) and filtering by a subject that is not linked to
//     the own class returns an empty list (not an error).
//     isOverdue = dueDate before today; isUpcoming = dueDate today
//     or later. `subjects` is the own class's linked subjects, for
//     the filter dropdown.
//   - Fees: newest fee period first; each fee carries its payments
//     in chronological order and the same calculated status as home.
//     monthLabel looks like "December 2026".
void registerStudentRoutes(httplib::Server& server, const Database& db,
                           const Config& config);
