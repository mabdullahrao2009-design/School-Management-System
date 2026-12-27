# School Management System

A school portal with three roles — **Admin**, **Teacher** and **Student** —
behind **one login page** (Login ID + password only; the server finds the
role from the account). There is no registration page. Passwords are
**permanent**: nobody can change their own password (not even the
Admin); only the Admin can change a teacher/student password from the
Admin panel (Students / Teachers list -> Set Password, or Portal
Accounts).

## Tech stack

- **Frontend:** HTML, CSS, vanilla JavaScript (no framework). Professional
  educational navy + teal + amber design, Plus Jakarta Sans font stored locally,
  jsPDF + jsPDF-AutoTable stored locally for PDF downloads.
- **Backend:** C++17 REST API with cpp-httplib 0.73.0 and
  nlohmann/json 3.12.0 (both single-header, kept in
  `SchoolPortal/include/`). The C++ app serves the frontend and the
  `/api` routes, and opens the browser automatically on start.
- **Database:** Microsoft SQL Server (managed with SSMS), connected
  through Windows ODBC (ODBC Driver 18 or 17 for SQL Server) with
  Windows Authentication.
- **Password hashing:** Windows BCrypt API, PBKDF2-HMAC-SHA256,
  600,000 iterations, a fresh random salt per user.
- **IDE:** Visual Studio 2022 or newer with the
  "Desktop development with C++" workload. Open the solution, press
  **F5**. No CMake, vcpkg, npm, Node.js or script files are used.

## Project structure

```
SchoolPortal.sln
SchoolPortal/
    SchoolPortal.vcxproj      (x64, C++17, include paths and
                               ws2_32 / odbc32 / bcrypt / shell32
                               libraries are set in the project)
    config.json               (your settings - not committed to Git)
    config.example.json       (same format, for reference)
    src/                      (C++ code)
    include/                  (project headers + httplib.h +
                               nlohmann/json.hpp)
    frontend/                 (login, admin/, teacher/, student/,
                               css/, js/, assets/)
    uploads/                  (official timetable PDFs land here)
database/
    schema.sql                (creates SchoolPortalDB + all tables)
    seed.sql                  (test data + test logins)
README.md
```

## Setup from zero

You need: Visual Studio 2022 or newer (Desktop development with C++),
SQL Server (Express is fine) and SSMS. That is all.

### Step 1 - Database (SSMS, once)

1. Open **SSMS** and connect to your SQL Server (for example
   `localhost\SQLEXPRESS`) with Windows Authentication.
2. Open `database/schema.sql` and press **Execute**. It creates the
   `SchoolPortalDB` database and all 21 tables. (Running it again is
   safe: it prints that the schema already exists and changes nothing.)
3. Open `database/seed.sql` and press **Execute**. It adds 1 admin,
   2 teachers and 12 students for testing.

### Step 2 - Check config.json

Open `SchoolPortal/config.json`. It is already set for a typical
SQL Server Express install:

```json
"connectionString": "Driver={ODBC Driver 18 for SQL Server};Server=localhost\\SQLEXPRESS;Database=SchoolPortalDB;Trusted_Connection=yes;Encrypt=yes;TrustServerCertificate=yes;"
```

Change only what is different on your PC:

- `Server=localhost` if your SQL Server is the default instance
  (no `\SQLEXPRESS`), or your own instance name.
- `ODBC Driver 17 for SQL Server` if you have Driver 17 instead of 18.
- `port` if 8080 is busy, `secureCookie: true` only when the app is
  served over HTTPS.

`config.json` is listed in `.gitignore` - never commit it.

### Step 3 - Run (Visual Studio)

1. Open **`SchoolPortal.sln`** in Visual Studio. (If Visual Studio
   asks to retarget the project, click OK.)
2. Press **F5**.
3. The console prints `Database: connected.` and the login page opens
   in your browser at `http://localhost:8080`.

On the **first run** the app replaces the seed temporary passwords in
the database with proper PBKDF2 hashes (you will see
"First run: hashed 15 seed temporary password(s)"), so no plain
password remains in the database.

### Test logins (from seed.sql)

Passwords are permanent; only the Admin can change a teacher/student password.

| Role    | Login ID         | Temporary password | Notes                    |
|---------|------------------|--------------------|--------------------------|
| Admin   | `admin`          | `Admin@123`        |                          |
| Teacher | `teacher.ayesha` | `Teacher@123`      | one class (8-A)          |
| Teacher | `teacher.bilal`  | `Teacher@123`      | two classes (8-B, 9-A)   |
| Student | `STU-001` … `STU-012` | `Student@123` | 8-A / 8-B / 9-A          |

Try it: log in as `teacher.ayesha` (no class dropdown anywhere - she
has one class), mark attendance, add a result and publish it; then log
in as `STU-001` and download the result card.

## What each portal does

**Student:** home (name, class, section, registration number, this
month's attendance as "N days present out of W working days" plus a
percentage ring, subjects, upcoming quizzes, fee status with voucher),
result card PDF (only after the teacher publishes; before that it says
"Result not available yet"), timetable with PDF download (official PDF
if the Admin uploaded one), monthly attendance calendar (P/A/H in
circles, legend, totals), announcements (24 hours), homework diary
with date/subject filters, fees.

**Teacher:** home ("Hi, name", assigned classes, quiz reminder such as
"You have to take a quiz on Monday in Class 8-A", today's attendance
status per class with a Mark Attendance button), class attendance
(red A squares that toggle to green P, Mark all present, live counts,
editing updates the same record, weekends/holidays/future blocked),
holidays for assigned classes (also Mark as Holiday (H) directly on the attendance sheet for off days like 25 December), results (custom student dropdown;
students whose result is added are highlighted light orange with a
"Result added" label; adding an existing result asks "This result
already exists. Do you want to edit it?"; Publish makes it visible),
student info with search, timetable editor (days as columns, periods
as rows, Add Period / Add Break / Copy Monday / Clear / Save Draft /
Publish, clash warnings), homework, announcements, quizzes.
A teacher with **one class never sees a class dropdown** - the class
loads directly on every page.

**Admin:** dashboard (students, teachers, classes, today's attendance
%, unpaid fees), students/teachers CRUD with deactivate, portal
accounts (Login ID + temporary password, reset, enable/disable),
classes/sections/subjects CRUD, assignments (teacher to class/subject,
one class teacher per class), fees (monthly, full/partial payments,
vouchers, unpaid list), timetable for any class plus official PDF
upload (PDF only, 5 MB), school-wide holidays and announcements,
subjects have no code (name only); assignments are Step 1 assign subjects to classes, Step 2 assign a teacher to one subject in many classes (for example Miss Laiba - Computer in 3-A, 4-A, 5-B); fee status is updated by Admin with Cash/Online + payment date, and a late voucher adds Rs. 50 per day fine after the due date (note printed on the voucher); search/filter/pagination, CSV student import with preview and error
report, promote students keeping old records, attendance/fee/result
reports (PDF or CSV), activity log.

## Security notes

- One login form; Login IDs are unique across all roles; no
  registration. Temporary passwords must be changed at first login.
- Server-side sessions with an HttpOnly, SameSite cookie, expiry and
  logout; the `Secure` flag is used when `secureCookie` is true
  (HTTPS). Only SHA-256 hashes of session/CSRF tokens are stored.
- Role and ownership are checked in C++ on **every** API request, and
  the `/admin`, `/teacher`, `/student` pages themselves are guarded by
  the server too. A student cannot open teacher/admin pages or another
  student's data, even by calling the API directly.
- Parameterized SQL only, input validation on frontend and backend,
  escaped user text (XSS), CSRF token required on state-changing
  requests, login locked for 15 minutes after 5 wrong attempts.
- The server listens on `127.0.0.1` only (this computer).

## Database

21 tables: Users, Sessions, Students, Teachers, Classes, Sections,
Subjects, ClassSubjects, TeacherAssignments, Enrollments, Attendance,
Holidays, Quizzes, Results, Fees, Payments, TimetableEntries,
TimetableFiles, Announcements, Homework, AuditLog — with primary
keys, foreign keys, unique/check constraints and indexes. One
attendance record per student per date; one result per student,
subject, exam term and academic year. Users are deactivated instead
of deleted when they have history. Dates follow Pakistan Standard
Time; fees are in Rs.

Choices made where the requirements were open:

- **Exam terms** are the fixed list "Mid Term" / "Final Term", stored
  as text in `Results.ExamTerm` together with `Results.AcademicYear`
  (taken from the class), so there is no separate exam-terms table
  and next year's Mid Term never collides with this year's.
- **Classes:** one `Classes` row is one class-section (for example
  Name `8` + Section `A` = 8-A) for one academic year.
- **Fee overpayment** is rejected with the remaining amount shown.
- **Official timetable PDF** limit is 5 MB.
- A result card can show the subjects published so far; the page says
  how many of the class's subjects are published.

## API routes

JSON in/out. Status codes: 200, 201, 400, 401, 403, 404, 409
(plus 413 for an oversized PDF upload, 423 for a locked account and
500 for server/database errors). `{id}` means a numeric id.

### Auth and health

```
GET    /api/health
GET    /api/health/db
POST   /api/auth/login              {loginId, password}
GET    /api/auth/me
POST   /api/auth/logout
```

### Admin (`/api/admin`, Admin role + CSRF on writes)

```
GET    /api/admin/dashboard
GET    /api/admin/students            POST /api/admin/students
GET    /api/admin/students/{id}       PUT  /api/admin/students/{id}
PUT    /api/admin/students/{id}/password  {password} (Admin only)
PUT    /api/admin/students/{id}/status
DELETE /api/admin/students/{id}
POST   /api/admin/students/import     (CSV preview + import)
GET    /api/admin/students/promote-candidates
POST   /api/admin/students/promote
GET    /api/admin/teachers            POST /api/admin/teachers
GET    /api/admin/teachers/{id}       PUT  /api/admin/teachers/{id}
PUT    /api/admin/teachers/{id}/password  {password} (Admin only)
PUT    /api/admin/teachers/{id}/status
DELETE /api/admin/teachers/{id}
GET    /api/admin/accounts            POST /api/admin/accounts
POST   /api/admin/accounts/{id}/reset-password
PUT    /api/admin/accounts/{id}/status
GET    /api/admin/classes             POST /api/admin/classes
PUT    /api/admin/classes/{id}        PUT  /api/admin/classes/{id}/status
DELETE /api/admin/classes/{id}
GET    /api/admin/sections            POST /api/admin/sections
PUT    /api/admin/sections/{id}       PUT  /api/admin/sections/{id}/status
DELETE /api/admin/sections/{id}
GET    /api/admin/subjects            POST /api/admin/subjects
PUT    /api/admin/subjects/{id}       PUT  /api/admin/subjects/{id}/status
DELETE /api/admin/subjects/{id}
GET    /api/admin/class-subjects      POST /api/admin/class-subjects
DELETE /api/admin/class-subjects/{id}
GET    /api/admin/teacher-assignments POST /api/admin/teacher-assignments
PUT    /api/admin/teacher-assignments/{id}
DELETE /api/admin/teacher-assignments/{id}
GET    /api/admin/fees                POST /api/admin/fees
GET    /api/admin/fees/unpaid
GET    /api/admin/fees/{id}           PUT  /api/admin/fees/{id}
DELETE /api/admin/fees/{id}
POST   /api/admin/fees/{id}/payments
GET    /api/admin/timetable/{id}      PUT  /api/admin/timetable/{id}
GET    /api/admin/timetable/{id}/file POST /api/admin/timetable/{id}/file
DELETE /api/admin/timetable/{id}/file
GET    /api/admin/holidays            POST /api/admin/holidays
DELETE /api/admin/holidays/{id}
GET    /api/admin/announcements       POST /api/admin/announcements
DELETE /api/admin/announcements/{id}
GET    /api/admin/reports/meta
GET    /api/admin/reports/attendance
GET    /api/admin/reports/fees
GET    /api/admin/reports/results
GET    /api/admin/audit-log
```

### Teacher (`/api/teacher`, Teacher role + CSRF on writes)

```
GET    /api/teacher/home
GET    /api/teacher/classes
GET    /api/teacher/classes/{id}/students
GET    /api/teacher/attendance        POST /api/teacher/attendance
GET    /api/teacher/holidays          POST /api/teacher/holidays
DELETE /api/teacher/holidays/{id}
GET    /api/teacher/results/terms
GET    /api/teacher/results/students
GET    /api/teacher/results           POST /api/teacher/results
PUT    /api/teacher/results/{id}
POST   /api/teacher/results/publish
POST   /api/teacher/results/unpublish
GET    /api/teacher/quizzes           POST /api/teacher/quizzes
PUT    /api/teacher/quizzes/{id}      DELETE /api/teacher/quizzes/{id}
GET    /api/teacher/timetable/{id}    PUT  /api/teacher/timetable/{id}
GET    /api/teacher/homework          POST /api/teacher/homework
PUT    /api/teacher/homework/{id}     DELETE /api/teacher/homework/{id}
GET    /api/teacher/announcements     POST /api/teacher/announcements
DELETE /api/teacher/announcements/{id}
```

### Student (`/api/student`, Student role, read-only)

```
GET    /api/student/home
GET    /api/student/result            (?examTerm=Mid Term)
GET    /api/student/timetable
GET    /api/student/timetable/file
GET    /api/student/attendance        (?year=&month=)
GET    /api/student/announcements
GET    /api/student/homework
GET    /api/student/fees
```

## Troubleshooting

- **"Cannot connect to SQL Server" in the console:** check SQL Server
  is running, you ran `schema.sql` + `seed.sql`, and `Server=` in
  `config.json` matches your instance (`localhost\SQLEXPRESS` for
  Express). Open `http://localhost:8080/api/health/db` to test.
- **Login says invalid for a seed account:** the database was seeded
  but the app has not run yet, or the password was already changed.
  Seed passwords work once, then must be changed.
- **Port 8080 busy:** change `port` in `config.json` and press F5 again.
- **Build error about a missing toolset:** install "Desktop
  development with C++" from the Visual Studio Installer, then reopen
  the solution.

## Third-party libraries (all local, no downloads at build time)

- cpp-httplib 0.73.0 (`SchoolPortal/include/httplib.h`, MIT)
- nlohmann/json 3.12.0 (`SchoolPortal/include/nlohmann/json.hpp`, MIT)
- jsPDF 2.5.2 + jsPDF-AutoTable 3.8.2
  (`SchoolPortal/frontend/assets/vendor/`, MIT)
- Plus Jakarta Sans (`SchoolPortal/frontend/assets/fonts/`, OFL)
