#pragma once
#include <httplib.h>

#include "db/Database.h"
#include "util/Config.h"

// Admin routes (people and structure) (Admin role only, CSRF on every write):
//   GET    /api/admin/dashboard
//   GET/POST        /api/admin/students
//   GET/PUT/DELETE  /api/admin/students/{id}
//   PUT             /api/admin/students/{id}/status
//   (same shape for /api/admin/teachers)
//   GET/POST        /api/admin/accounts
//   POST            /api/admin/accounts/{userId}/reset-password
//   PUT             /api/admin/accounts/{userId}/status
//   GET/POST        /api/admin/classes   (+ PUT/DELETE /{id}, PUT /{id}/status)
//   GET/POST        /api/admin/sections  (+ PUT/DELETE /{id}, PUT /{id}/status)
//   GET/POST        /api/admin/subjects  (+ PUT/DELETE /{id}, PUT /{id}/status)
//   GET/POST        /api/admin/class-subjects        DELETE /{id}
//   GET/POST        /api/admin/teacher-assignments   DELETE /{id}
//
// Conventions (the frontend is built against exactly these):
//   - Lists: {items, total, page, pageSize, totalPages}; query params
//     search, page (default 1), pageSize (default 10, max 100) and
//     includeInactive=true where the entity has an IsActive flag.
//   - Create: 201 {message, <entity>: {...}}; update: 200 same shape.
//   - Delete/status: {message}. Errors: {error: "..."} with
//     400 validation, 401 not logged in, 403 wrong role / CSRF,
//     404 not found, 409 conflict (duplicate, inactive, has history).
//   - Password hashes and token hashes are never returned. A generated
//     temporary password is returned exactly once, in the response of
//     the request that created/reset it, and is never stored in plain
//     text or written to the audit log.
//   - Records with history are deactivated, not deleted: DELETE only
//     hard-deletes a record that nothing references yet, otherwise it
//     answers 409 telling the admin to deactivate instead.
void registerAdminRoutes(httplib::Server& server, const Database& db);

// Admin routes (fees, timetable, reports) (AdminExtraRoutes.cpp; Admin role
// only, CSRF on every write including the multipart upload). The
// Config is needed for config.uploadsPath (official timetable PDFs).
// IMPORTANT: register these BEFORE registerAdminRoutes, otherwise
// GET /api/admin/students/promote-candidates is captured by the
// GET /api/admin/students/{id} route.
//
//   Fees (item: {id, studentId, studentName, registrationNumber,
//     classId, classLabel, feeMonth, feeYear, monthLabel, amount,
//     paid, remaining, status Unpaid|Partially Paid|Paid, dueDate};
//     classId/classLabel come from the active enrollment, null when
//     the student has none; amount 0 is allowed and reads "Paid"):
//   GET    /api/admin/fees?search=&classId=&month=&year=&status=
//          &page=&pageSize=
//          list + summary{count,totalBilled,totalCollected,
//          totalOutstanding} over the full filter. status accepts
//          Unpaid / Partially Paid / Paid and unpaid/partial/paid.
//   POST   /api/admin/fees  {studentId,...} single, or {classId,...}
//          bulk for active enrolled students (skips existing fees):
//          201 {message,created,skipped,skippedStudents:[...]}.
//          Single: 201 {message,fee}; duplicate month 409; unknown
//          student 404, inactive student 409. Both/neither id 400.
//   GET    /api/admin/fees/unpaid?month=&year=&classId=&search=
//          unpaid + partially paid only, due-date order, same
//          list + summary shape. (Registered before /fees/{id}.)
//   GET    /api/admin/fees/{id}   {fee:{...item,payments:[{id,
//          amountPaid,paidOn,method,note,receivedByName}]}}
//   PUT    /api/admin/fees/{id}   {amount,dueDate}; amount below
//          what is already paid is 409.
//   DELETE /api/admin/fees/{id}   409 when payments exist.
//   POST   /api/admin/fees/{id}/payments {amountPaid,paidOn?,
//          method,note?} 201 {message,fee,payment}; overpayment
//          (more than the remaining amount) is 409; paidOn defaults
//          to today (PKT).
//
//   Admin timetable (any active class; GET also works for an
//   inactive class, writes then answer 409):
//   GET    /api/admin/timetable/{classId}
//          teacher GET shape {assignedClassCount (= active class
//          count for admin), classId, classLabel, status, entries,
//          subjects, teachers} + academicYear, isActive and
//          officialFile:{originalFileName,fileSizeBytes,
//          uploadedAtUtc,downloadUrl}|null.
//   PUT    /api/admin/timetable/{classId} {status,entries:[...]}
//          same semantics as the teacher save: Draft saves with
//          warnings[], Publish with clashes is 409 {error,clashes}
//          and saves nothing; success {message,status,warnings:[]}
//          (plus saved/classId/classLabel/entryCount/clashes).
//   POST   /api/admin/timetable/{classId}/file  multipart field
//          "file": PDF only (.pdf name + %PDF- magic), max 5 MB
//          (413). Stored under a generated name in uploadsPath,
//          previous active file deactivated and removed from disk
//          best-effort. 201 {message,officialFile}.
//   GET    /api/admin/timetable/{classId}/file  PDF attachment,
//          404 when none.
//   DELETE /api/admin/timetable/{classId}/file  deactivates the row
//          and removes the physical file; 404 when none.
//
//   Holidays: GET /api/admin/holidays {items:[{id,date,title,
//     classId,classLabel,scope School-wide|Class,isSchoolWide,
//     canDelete:true}]} upcoming first, then past newest first.
//   POST {date,title} school-wide only (a non-null classId is 400);
//     weekend 400; duplicate school-wide date 409; attendance
//     already marked that date (any class) 409.
//   DELETE /api/admin/holidays/{id}  admin may delete any holiday.
//
//   Announcements: GET /api/admin/announcements {items:[{id,
//     message,classId,classLabel,scope,isSchoolWide,authorName,
//     authorUserId,isOwn,createdAtUtc,expiresAtUtc,
//     timeLeftMinutes,canDelete:true}]} active only, newest first.
//   POST {message} school-wide (non-null classId is 400), expires
//     exactly 24 hours after creation. DELETE /{id} any, even
//     expired.
//
//   Import/promote:
//   POST   /api/admin/students/import {csvText,dryRun}
//          Header exactly FullName,FatherName,ContactNumber,
//          Address,DateOfBirth,Gender,RegistrationNumber,
//          AdmissionDate,ClassLabel,RollNumber (case-insensitive).
//          200 {dryRun,totalRows,validRows,errorRows,preview:
//          [{rowNumber,...,classId,rollNumber,errors:[]}],imported,
//          message}; malformed CSV/header or >1000 rows is 400.
//          dryRun defaults to true; a real import is all-or-nothing.
//          ClassLabel matches one active class (spaces/case
//          ignored); a label active in two academic years is a row
//          error. No login accounts are created.
//   GET    /api/admin/students/promote-candidates?classId=
//          {classId,classLabel,academicYear,items:[{studentId,
//          studentName,registrationNumber,rollNumber}]}.
//   POST   /api/admin/students/promote {fromClassId,toClassId,
//          studentIds? (empty/missing = all active),rollMode
//          keep|resequence (default keep)}
//          {message,promoted,students:[{studentId,studentName,
//          oldRollNumber,newRollNumber}]}. Ids outside the
//          from-class: 400 {error,invalidStudentIds}. keep with a
//          taken target roll: 409 {error,conflicts}, nothing
//          changed. resequence assigns after the target maximum in
//          old-roll order (gaps not filled). One transaction.
//
//   Reports (JSON, no pagination):
//   GET /api/admin/reports/meta {classes:[{id,label,name,
//     sectionName,academicYear}] active, subjects:[{id,name,code}]
//     active, terms:[{id,name,academicYear,isActive}] all}.
//   GET /api/admin/reports/attendance?classId=&from=&to=
//     defaults first of current PKT month..today, range max 366
//     days; {from,to,classId,classLabel,items:[{studentId,
//     studentName,registrationNumber,classLabel,rollNumber,
//     present,absent,marked,percentage|null}],totals:{students,
//     present,absent,marked,percentage}}.
//   GET /api/admin/reports/fees?month=&year=&classId=&status=
//     defaults current PKT month/year; {month,year,monthLabel,
//     classId,classLabel,items:[fee items],totals:{count,
//     totalBilled,totalCollected,totalOutstanding,paidCount,
//     partialCount,unpaidCount}}.
//   GET /api/admin/reports/results?classId=&examTerm=&subjectId=
//     defaults latest active term; includes unpublished results
//     (isPublished flag); {examTerm,termName,termAcademicYear,items:
//     [{studentId,studentName,registrationNumber,classLabel,
//     rollNumber,subjectId,subjectName,totalMarks,obtainedMarks,
//     quizMarks,percentage,grade,isPublished}],averages:{count,
//     averagePercentage,highestPercentage,lowestPercentage}}.
//
//   Audit: GET /api/admin/audit-log?search=&entityType=&action=
//     &userId=&from=&to=&page=&pageSize= list of {id,userId,
//     loginId,role,displayName,action,entityType,entityId,details
//     (parsed JSON or null),detailsText,createdAtUtc,createdAtPkt}
//     newest first; from/to are inclusive PKT dates.
void registerAdminExtraRoutes(httplib::Server& server, const Database& db,
                               const Config& config);
