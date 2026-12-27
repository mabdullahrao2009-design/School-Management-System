#pragma once
#include <httplib.h>

#include "db/Database.h"

// Teacher routes (home, attendance) (Teacher role only, CSRF on every write,
// Cache-Control: no-store on every response):
//   GET    /api/teacher/home
//   GET    /api/teacher/classes
//   GET    /api/teacher/attendance?classId=&date=YYYY-MM-DD
//   POST   /api/teacher/attendance
//   GET    /api/teacher/holidays
//   POST   /api/teacher/holidays
//   DELETE /api/teacher/holidays/{id}
//   GET    /api/teacher/classes/{classId}/students?search=
//
// Conventions (the frontend is built against exactly these):
//   - The teacher is identified ONLY from the session
//     (CurrentUser.teacherId); a teacherId sent by the browser is
//     never trusted. A Teacher account with no teacher record
//     (teacherId 0) gets 403 on every route.
//   - "Assigned class" = a TeacherAssignments row for this teacher in
//     an active class, with the teacher record itself active.
//     assignedClassCount counts those distinct classes and is
//     included in most responses so the layout can show/hide menus.
//   - Attendance is class-teacher work: GET/POST attendance require
//     IsClassTeacher for that class. A class that does not exist is
//     404; a teacher who is not assigned to the class at all, or who
//     is assigned but is not its class teacher, is 403 with a message
//     saying which. (403 rather than hiding the class as 404, because
//     the teacher legitimately knows the school's classes; the clear
//     message tells them why they cannot mark that sheet.)
//   - Holidays: a teacher may add/delete holidays only for classes
//     assigned to them (any assignment, not only class teacher) and
//     never school-wide ones. The list is ordered upcoming first
//     (today onwards, soonest first), then past holidays newest
//     first. canDelete is true only for the teacher's own
//     assigned-class holidays.
//   - Dates are Pakistan Standard Time school dates (YYYY-MM-DD).
//     Saturday/Sunday are weekends. Errors: {error: "..."} with
//     400 validation, 401 not logged in, 403 wrong role / CSRF /
//     not assigned, 404 not found, 409 conflict (duplicate holiday,
//     attendance already marked on a holiday date, ...).
void registerTeacherRoutes(httplib::Server& server, const Database& db);

// Teacher routes (results, quizzes, timetable) (Teacher role only, CSRF on every write,
// Cache-Control: no-store on every response; same conventions as
// above, implemented in src/routes/TeacherExtraRoutes.cpp):
//   GET    /api/teacher/results/terms
//   GET    /api/teacher/results/students?classId=&examTerm=&subjectId=
//   GET    /api/teacher/results?classId=&subjectId=&examTerm=
//   POST   /api/teacher/results
//   PUT    /api/teacher/results/{id}
//   POST   /api/teacher/results/publish
//   POST   /api/teacher/results/unpublish
//   GET    /api/teacher/quizzes?classId=
//   POST   /api/teacher/quizzes
//   PUT    /api/teacher/quizzes/{id}
//   DELETE /api/teacher/quizzes/{id}
//   GET    /api/teacher/timetable/{classId}
//   PUT    /api/teacher/timetable/{classId}
//   GET    /api/teacher/homework?classId=&subjectId=&date=
//   POST   /api/teacher/homework
//   PUT    /api/teacher/homework/{id}
//   DELETE /api/teacher/homework/{id}
//   GET    /api/teacher/announcements
//   POST   /api/teacher/announcements
//   DELETE /api/teacher/announcements/{id}
//
// decisions:
//   - Results/quizzes/homework require the teacher to teach that
//     subject in that class; editing/deleting them is own-only.
//     Announcements are deleted only by their author and are never
//     school-wide from a teacher. Any teacher assigned to a class
//     may edit that class's timetable.
//   - A duplicate result is 409 with {error, existing:{...}} so the
//     UI can offer to edit. Editing a published result keeps it
//     published. Publish/unpublish act on the teacher's own results
//     for the class's active students; none at all is 400.
//   - Quiz dates must be today/future (Pakistan); editing a past
//     quiz is allowed when the date itself is not changed.
//   - Timetable: Draft wins over Published on read. Saving replaces
//     only that status's set (publishing keeps the draft). Draft
//     saves even with clashes and returns them as warnings;
//     publishing with clashes is 409 {error, clashes:[{dayOfWeek,
//     message}]} and saves nothing.
//   - GET quizzes/homework/announcements include `classes`, each with
//     `subjects:[{id,name,code}]` this teacher teaches in that class.
void registerTeacherExtraRoutes(httplib::Server& server,
                                 const Database& db);
