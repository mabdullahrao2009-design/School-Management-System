/* COMPLETE SETUP: stop app, run once in SSMS, then F5.
   Login: admin / Admin@123 (permanent password) */

/* ============================================================
   Reset SchoolPortalDB (only test data is in it).
   Run in SSMS, then run the NEW schema.sql and seed.sql from
   the School_Management_System_Visual_Studio ZIP, then run
   Fix_Database_Login.sql again, then press F5.
   ============================================================ */

USE master;
GO

IF DB_ID(N'SchoolPortalDB') IS NOT NULL
BEGIN
    ALTER DATABASE SchoolPortalDB
        SET SINGLE_USER WITH ROLLBACK IMMEDIATE;
    DROP DATABASE SchoolPortalDB;
    PRINT 'Old SchoolPortalDB dropped.';
END
ELSE
    PRINT 'SchoolPortalDB did not exist. Nothing to drop.';
GO


GO

/* ============================================================
   School Management System - SQL Server schema
   Run this file once in SSMS (just press Execute). It creates
   the SchoolPortalDB database if needed, then all tables.
   After this, run seed.sql once. That is the only setup outside
   Visual Studio.
   ============================================================ */
SET XACT_ABORT ON;
GO

IF DB_ID(N'SchoolPortalDB') IS NULL
    CREATE DATABASE SchoolPortalDB;
GO

USE SchoolPortalDB;
GO

IF OBJECT_ID(N'dbo.Users', N'U') IS NOT NULL
BEGIN
    PRINT 'SchoolPortalDB already has the schema. Nothing changed.';
    RETURN;
END

BEGIN TRANSACTION;

/* ---------- People and school structure ---------- */

CREATE TABLE dbo.Sections (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Sections PRIMARY KEY,
    Name NVARCHAR(20) NOT NULL CONSTRAINT UQ_Sections_Name UNIQUE,
    IsActive BIT NOT NULL CONSTRAINT DF_Sections_IsActive DEFAULT (1)
);

CREATE TABLE dbo.Classes (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Classes PRIMARY KEY,
    Name NVARCHAR(30) NOT NULL,                 -- e.g. 8 (displayed as 8-A)
    SectionId INT NOT NULL CONSTRAINT FK_Classes_Sections
        FOREIGN KEY REFERENCES dbo.Sections(Id),
    AcademicYear NVARCHAR(20) NOT NULL,         -- e.g. 2026-27
    IsActive BIT NOT NULL CONSTRAINT DF_Classes_IsActive DEFAULT (1),
    CONSTRAINT UQ_Classes_Name_Section_Year UNIQUE (Name, SectionId, AcademicYear)
);

CREATE TABLE dbo.Subjects (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Subjects PRIMARY KEY,
    Name NVARCHAR(100) NOT NULL,
    IsActive BIT NOT NULL CONSTRAINT DF_Subjects_IsActive DEFAULT (1)
);

CREATE TABLE dbo.Students (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Students PRIMARY KEY,
    FullName NVARCHAR(120) NOT NULL,
    FatherName NVARCHAR(120) NOT NULL,
    ContactNumber NVARCHAR(30) NULL,
    Address NVARCHAR(300) NULL,
    DateOfBirth DATE NULL,
    Gender NVARCHAR(20) NULL
        CONSTRAINT CK_Students_Gender CHECK (Gender IS NULL OR Gender IN ('Male','Female','Other')),
    RegistrationNumber NVARCHAR(50) NOT NULL
        CONSTRAINT UQ_Students_RegistrationNumber UNIQUE,
    AdmissionDate DATE NULL,
    IsActive BIT NOT NULL CONSTRAINT DF_Students_IsActive DEFAULT (1)
);

CREATE TABLE dbo.Teachers (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Teachers PRIMARY KEY,
    FullName NVARCHAR(120) NOT NULL,
    ContactNumber NVARCHAR(30) NULL,
    Email NVARCHAR(150) NULL,
    Qualification NVARCHAR(150) NULL,
    JoiningDate DATE NULL,
    IsActive BIT NOT NULL CONSTRAINT DF_Teachers_IsActive DEFAULT (1)
);
CREATE UNIQUE INDEX UX_Teachers_Email
    ON dbo.Teachers(Email) WHERE Email IS NOT NULL;

CREATE TABLE dbo.ClassSubjects (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_ClassSubjects PRIMARY KEY,
    ClassId INT NOT NULL CONSTRAINT FK_ClassSubjects_Classes
        FOREIGN KEY REFERENCES dbo.Classes(Id),
    SubjectId INT NOT NULL CONSTRAINT FK_ClassSubjects_Subjects
        FOREIGN KEY REFERENCES dbo.Subjects(Id),
    CONSTRAINT UQ_ClassSubjects UNIQUE (ClassId, SubjectId)
);

CREATE TABLE dbo.TeacherAssignments (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_TeacherAssignments PRIMARY KEY,
    TeacherId INT NOT NULL CONSTRAINT FK_TeacherAssignments_Teachers
        FOREIGN KEY REFERENCES dbo.Teachers(Id),
    ClassId INT NOT NULL CONSTRAINT FK_TeacherAssignments_Classes
        FOREIGN KEY REFERENCES dbo.Classes(Id),
    SubjectId INT NULL CONSTRAINT FK_TeacherAssignments_Subjects
        FOREIGN KEY REFERENCES dbo.Subjects(Id),
    IsClassTeacher BIT NOT NULL CONSTRAINT DF_TeacherAssignments_IsClassTeacher DEFAULT (0)
);
CREATE UNIQUE INDEX UX_TeacherAssignments_WithSubject
    ON dbo.TeacherAssignments(TeacherId, ClassId, SubjectId)
    WHERE SubjectId IS NOT NULL;
CREATE UNIQUE INDEX UX_TeacherAssignments_WithoutSubject
    ON dbo.TeacherAssignments(TeacherId, ClassId)
    WHERE SubjectId IS NULL;
/* Only one class teacher per class. */
CREATE UNIQUE INDEX UX_TeacherAssignments_OneClassTeacher
    ON dbo.TeacherAssignments(ClassId) WHERE IsClassTeacher = 1;

CREATE TABLE dbo.Enrollments (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Enrollments PRIMARY KEY,
    StudentId INT NOT NULL CONSTRAINT FK_Enrollments_Students
        FOREIGN KEY REFERENCES dbo.Students(Id),
    ClassId INT NOT NULL CONSTRAINT FK_Enrollments_Classes
        FOREIGN KEY REFERENCES dbo.Classes(Id),
    RollNumber INT NOT NULL CONSTRAINT CK_Enrollments_RollNumber CHECK (RollNumber > 0),
    Status NVARCHAR(20) NOT NULL CONSTRAINT DF_Enrollments_Status DEFAULT ('Active')
        CONSTRAINT CK_Enrollments_Status CHECK (Status IN ('Active','Promoted','Left')),
    EnrolledOn DATE NOT NULL CONSTRAINT DF_Enrollments_EnrolledOn DEFAULT (CAST(DATEADD(HOUR, 5, SYSUTCDATETIME()) AS DATE)),
    EndedOn DATE NULL
);
/* A student has only one active enrollment at a time. */
CREATE UNIQUE INDEX UX_Enrollments_OneActivePerStudent
    ON dbo.Enrollments(StudentId) WHERE Status = 'Active';
/* Roll numbers are unique inside a class for active students. */
CREATE UNIQUE INDEX UX_Enrollments_ClassRoll
    ON dbo.Enrollments(ClassId, RollNumber) WHERE Status = 'Active';

/* ---------- Identity, sessions, audit ---------- */

CREATE TABLE dbo.Users (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Users PRIMARY KEY,
    LoginId NVARCHAR(80) NOT NULL CONSTRAINT UQ_Users_LoginId UNIQUE,
    PasswordHash NVARCHAR(255) NOT NULL,        -- PBKDF2-HMAC-SHA256 hash (BCrypt)
    Role NVARCHAR(20) NOT NULL
        CONSTRAINT CK_Users_Role CHECK (Role IN ('Admin','Teacher','Student')),
    StudentId INT NULL CONSTRAINT FK_Users_Students
        FOREIGN KEY REFERENCES dbo.Students(Id),
    TeacherId INT NULL CONSTRAINT FK_Users_Teachers
        FOREIGN KEY REFERENCES dbo.Teachers(Id),
    MustChangePassword BIT NOT NULL CONSTRAINT DF_Users_MustChangePassword DEFAULT (0)  -- passwords are permanent; only Admin changes them,
    IsActive BIT NOT NULL CONSTRAINT DF_Users_IsActive DEFAULT (1),
    FailedLoginCount INT NOT NULL CONSTRAINT DF_Users_FailedLoginCount DEFAULT (0),
    LockedUntilUtc DATETIME2 NULL,
    CreatedAtUtc DATETIME2 NOT NULL CONSTRAINT DF_Users_CreatedAtUtc DEFAULT (SYSUTCDATETIME()),
    CONSTRAINT CK_Users_RoleOwner CHECK (
        (Role = 'Admin'   AND StudentId IS NULL AND TeacherId IS NULL) OR
        (Role = 'Student' AND StudentId IS NOT NULL AND TeacherId IS NULL) OR
        (Role = 'Teacher' AND TeacherId IS NOT NULL AND StudentId IS NULL)
    )
);
CREATE UNIQUE INDEX UX_Users_StudentId ON dbo.Users(StudentId) WHERE StudentId IS NOT NULL;
CREATE UNIQUE INDEX UX_Users_TeacherId ON dbo.Users(TeacherId) WHERE TeacherId IS NOT NULL;

CREATE TABLE dbo.Sessions (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Sessions PRIMARY KEY,
    TokenHash NVARCHAR(128) NOT NULL CONSTRAINT UQ_Sessions_TokenHash UNIQUE,
    UserId INT NOT NULL CONSTRAINT FK_Sessions_Users
        FOREIGN KEY REFERENCES dbo.Users(Id),
    CsrfTokenHash NVARCHAR(128) NOT NULL,
    ExpiresAtUtc DATETIME2 NOT NULL,
    CreatedAtUtc DATETIME2 NOT NULL CONSTRAINT DF_Sessions_CreatedAtUtc DEFAULT (SYSUTCDATETIME()),
    LastSeenAtUtc DATETIME2 NULL,
    RevokedAtUtc DATETIME2 NULL
);
CREATE INDEX IX_Sessions_UserId ON dbo.Sessions(UserId);

CREATE TABLE dbo.AuditLog (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_AuditLog PRIMARY KEY,
    UserId INT NOT NULL CONSTRAINT FK_AuditLog_Users
        FOREIGN KEY REFERENCES dbo.Users(Id),
    Action NVARCHAR(80) NOT NULL,
    EntityType NVARCHAR(80) NOT NULL,
    EntityId INT NULL,
    DetailsJson NVARCHAR(MAX) NULL,
    CreatedAtUtc DATETIME2 NOT NULL CONSTRAINT DF_AuditLog_CreatedAtUtc DEFAULT (SYSUTCDATETIME())
);
CREATE INDEX IX_AuditLog_Entity ON dbo.AuditLog(EntityType, EntityId, CreatedAtUtc);

/* ---------- Attendance, holidays, announcements, homework, quizzes ---------- */

CREATE TABLE dbo.Attendance (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Attendance PRIMARY KEY,
    StudentId INT NOT NULL CONSTRAINT FK_Attendance_Students
        FOREIGN KEY REFERENCES dbo.Students(Id),
    ClassId INT NOT NULL CONSTRAINT FK_Attendance_Classes
        FOREIGN KEY REFERENCES dbo.Classes(Id),
    AttendanceDate DATE NOT NULL,
    Status CHAR(1) NOT NULL CONSTRAINT CK_Attendance_Status CHECK (Status IN ('P','A')),
    MarkedByTeacherId INT NOT NULL CONSTRAINT FK_Attendance_Teachers
        FOREIGN KEY REFERENCES dbo.Teachers(Id),
    UpdatedAtUtc DATETIME2 NOT NULL CONSTRAINT DF_Attendance_UpdatedAtUtc DEFAULT (SYSUTCDATETIME()),
    CONSTRAINT UQ_Attendance_StudentDate UNIQUE (StudentId, AttendanceDate)
);
CREATE INDEX IX_Attendance_ClassDate ON dbo.Attendance(ClassId, AttendanceDate);
CREATE INDEX IX_Attendance_StudentDate ON dbo.Attendance(StudentId, AttendanceDate);

CREATE TABLE dbo.Holidays (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Holidays PRIMARY KEY,
    HolidayDate DATE NOT NULL,
    Title NVARCHAR(150) NOT NULL,
    ClassId INT NULL CONSTRAINT FK_Holidays_Classes
        FOREIGN KEY REFERENCES dbo.Classes(Id),   -- NULL = school-wide
    CreatedByUserId INT NOT NULL CONSTRAINT FK_Holidays_Users
        FOREIGN KEY REFERENCES dbo.Users(Id)
);
CREATE UNIQUE INDEX UX_Holidays_SchoolWide
    ON dbo.Holidays(HolidayDate) WHERE ClassId IS NULL;
CREATE UNIQUE INDEX UX_Holidays_PerClass
    ON dbo.Holidays(HolidayDate, ClassId) WHERE ClassId IS NOT NULL;

CREATE TABLE dbo.Announcements (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Announcements PRIMARY KEY,
    AuthorUserId INT NOT NULL CONSTRAINT FK_Announcements_Users
        FOREIGN KEY REFERENCES dbo.Users(Id),
    ClassId INT NULL CONSTRAINT FK_Announcements_Classes
        FOREIGN KEY REFERENCES dbo.Classes(Id),   -- NULL = school-wide
    Message NVARCHAR(1000) NOT NULL,
    CreatedAtUtc DATETIME2 NOT NULL CONSTRAINT DF_Announcements_CreatedAtUtc DEFAULT (SYSUTCDATETIME()),
    ExpiresAtUtc DATETIME2 NOT NULL,
    CONSTRAINT CK_Announcements_Expiry CHECK (ExpiresAtUtc > CreatedAtUtc)
);
CREATE INDEX IX_Announcements_ClassExpiry ON dbo.Announcements(ClassId, ExpiresAtUtc);

CREATE TABLE dbo.Homework (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Homework PRIMARY KEY,
    ClassId INT NOT NULL CONSTRAINT FK_Homework_Classes
        FOREIGN KEY REFERENCES dbo.Classes(Id),
    SubjectId INT NOT NULL CONSTRAINT FK_Homework_Subjects
        FOREIGN KEY REFERENCES dbo.Subjects(Id),
    TeacherId INT NOT NULL CONSTRAINT FK_Homework_Teachers
        FOREIGN KEY REFERENCES dbo.Teachers(Id),
    Description NVARCHAR(1000) NOT NULL,
    AssignedDate DATE NOT NULL CONSTRAINT DF_Homework_AssignedDate DEFAULT (CAST(DATEADD(HOUR, 5, SYSUTCDATETIME()) AS DATE)),
    DueDate DATE NOT NULL,
    CONSTRAINT CK_Homework_Dates CHECK (DueDate >= AssignedDate)
);
CREATE INDEX IX_Homework_ClassDue ON dbo.Homework(ClassId, DueDate);

CREATE TABLE dbo.Quizzes (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Quizzes PRIMARY KEY,
    ClassId INT NOT NULL CONSTRAINT FK_Quizzes_Classes
        FOREIGN KEY REFERENCES dbo.Classes(Id),
    SubjectId INT NOT NULL CONSTRAINT FK_Quizzes_Subjects
        FOREIGN KEY REFERENCES dbo.Subjects(Id),
    TeacherId INT NOT NULL CONSTRAINT FK_Quizzes_Teachers
        FOREIGN KEY REFERENCES dbo.Teachers(Id),
    QuizDate DATE NOT NULL,
    Topic NVARCHAR(200) NOT NULL,
    TotalMarks DECIMAL(8,2) NOT NULL CONSTRAINT CK_Quizzes_TotalMarks CHECK (TotalMarks > 0)
);
CREATE INDEX IX_Quizzes_ClassDate ON dbo.Quizzes(ClassId, QuizDate);

/* ---------- Results ---------- */

/* Exam terms are the fixed list 'Mid Term' / 'Final Term', stored
   as text in Results.ExamTerm together with the academic year, so
   next year's Mid Term never collides with this year's. */
CREATE TABLE dbo.Results (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Results PRIMARY KEY,
    StudentId INT NOT NULL CONSTRAINT FK_Results_Students
        FOREIGN KEY REFERENCES dbo.Students(Id),
    SubjectId INT NOT NULL CONSTRAINT FK_Results_Subjects
        FOREIGN KEY REFERENCES dbo.Subjects(Id),
    ExamTerm NVARCHAR(50) NOT NULL
        CONSTRAINT CK_Results_ExamTerm CHECK (ExamTerm IN ('Mid Term','Final Term')),
    AcademicYear NVARCHAR(20) NOT NULL,         -- e.g. 2026-27
    TeacherId INT NOT NULL CONSTRAINT FK_Results_Teachers
        FOREIGN KEY REFERENCES dbo.Teachers(Id),
    TotalMarks DECIMAL(8,2) NOT NULL CONSTRAINT CK_Results_TotalMarks CHECK (TotalMarks > 0),
    ObtainedMarks DECIMAL(8,2) NOT NULL,
    QuizMarks DECIMAL(8,2) NULL CONSTRAINT CK_Results_QuizMarks CHECK (QuizMarks IS NULL OR QuizMarks >= 0),
    IsPublished BIT NOT NULL CONSTRAINT DF_Results_IsPublished DEFAULT (0),
    PublishedAtUtc DATETIME2 NULL,
    UpdatedAtUtc DATETIME2 NOT NULL CONSTRAINT DF_Results_UpdatedAtUtc DEFAULT (SYSUTCDATETIME()),
    CONSTRAINT CK_Results_ObtainedMarks CHECK (ObtainedMarks >= 0 AND ObtainedMarks <= TotalMarks),
    CONSTRAINT UQ_Results UNIQUE (StudentId, SubjectId, ExamTerm, AcademicYear)
);
CREATE INDEX IX_Results_StudentTerm ON dbo.Results(StudentId, ExamTerm, AcademicYear, IsPublished);

/* ---------- Fees ---------- */

CREATE TABLE dbo.Fees (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Fees PRIMARY KEY,
    StudentId INT NOT NULL CONSTRAINT FK_Fees_Students
        FOREIGN KEY REFERENCES dbo.Students(Id),
    FeeMonth INT NOT NULL CONSTRAINT CK_Fees_Month CHECK (FeeMonth BETWEEN 1 AND 12),
    FeeYear INT NOT NULL CONSTRAINT CK_Fees_Year CHECK (FeeYear BETWEEN 2000 AND 2100),
    Amount DECIMAL(12,2) NOT NULL CONSTRAINT CK_Fees_Amount CHECK (Amount >= 0),
    DueDate DATE NOT NULL,
    CreatedAtUtc DATETIME2 NOT NULL CONSTRAINT DF_Fees_CreatedAtUtc DEFAULT (SYSUTCDATETIME()),
    CONSTRAINT UQ_Fees UNIQUE (StudentId, FeeMonth, FeeYear)
);
CREATE INDEX IX_Fees_YearMonth ON dbo.Fees(FeeYear, FeeMonth);

CREATE TABLE dbo.Payments (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_Payments PRIMARY KEY,
    FeeId INT NOT NULL CONSTRAINT FK_Payments_Fees
        FOREIGN KEY REFERENCES dbo.Fees(Id),
    AmountPaid DECIMAL(12,2) NOT NULL CONSTRAINT CK_Payments_AmountPaid CHECK (AmountPaid > 0),
    PaidOn DATE NOT NULL CONSTRAINT DF_Payments_PaidOn DEFAULT (CAST(DATEADD(HOUR, 5, SYSUTCDATETIME()) AS DATE)),
    Method NVARCHAR(50) NULL,                   -- Cash, Bank, etc.
    ReceivedByUserId INT NOT NULL CONSTRAINT FK_Payments_Users
        FOREIGN KEY REFERENCES dbo.Users(Id),
    Note NVARCHAR(300) NULL
);
CREATE INDEX IX_Payments_FeeId ON dbo.Payments(FeeId);

/* ---------- Timetable ---------- */

CREATE TABLE dbo.TimetableEntries (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_TimetableEntries PRIMARY KEY,
    ClassId INT NOT NULL CONSTRAINT FK_TimetableEntries_Classes
        FOREIGN KEY REFERENCES dbo.Classes(Id),
    DayOfWeek INT NOT NULL CONSTRAINT CK_TimetableEntries_Day CHECK (DayOfWeek BETWEEN 1 AND 5),
    PeriodNumber INT NOT NULL CONSTRAINT CK_TimetableEntries_Period CHECK (PeriodNumber > 0),
    EntryType NVARCHAR(20) NOT NULL
        CONSTRAINT CK_TimetableEntries_Type CHECK (EntryType IN ('Lesson','Break')),
    SubjectId INT NULL CONSTRAINT FK_TimetableEntries_Subjects
        FOREIGN KEY REFERENCES dbo.Subjects(Id),
    TeacherId INT NULL CONSTRAINT FK_TimetableEntries_Teachers
        FOREIGN KEY REFERENCES dbo.Teachers(Id),
    StartTime TIME NOT NULL,
    EndTime TIME NOT NULL,
    Room NVARCHAR(50) NULL,
    Status NVARCHAR(20) NOT NULL CONSTRAINT DF_TimetableEntries_Status DEFAULT ('Draft')
        CONSTRAINT CK_TimetableEntries_Status CHECK (Status IN ('Draft','Published')),
    CONSTRAINT CK_TimetableEntries_Time CHECK (EndTime > StartTime),
    CONSTRAINT CK_TimetableEntries_Lesson CHECK (
        EntryType = 'Break' OR (SubjectId IS NOT NULL AND TeacherId IS NOT NULL)
    ),
    CONSTRAINT UQ_TimetableEntries UNIQUE (ClassId, DayOfWeek, PeriodNumber, Status)
);
CREATE INDEX IX_TimetableEntries_Class ON dbo.TimetableEntries(ClassId, Status, DayOfWeek);
CREATE INDEX IX_TimetableEntries_Teacher ON dbo.TimetableEntries(TeacherId, DayOfWeek);

CREATE TABLE dbo.TimetableFiles (
    Id INT IDENTITY(1,1) NOT NULL CONSTRAINT PK_TimetableFiles PRIMARY KEY,
    ClassId INT NOT NULL CONSTRAINT FK_TimetableFiles_Classes
        FOREIGN KEY REFERENCES dbo.Classes(Id),
    OriginalFileName NVARCHAR(255) NOT NULL,
    StoredFileName NVARCHAR(255) NOT NULL,
    FileSizeBytes BIGINT NOT NULL CONSTRAINT CK_TimetableFiles_Size CHECK (FileSizeBytes > 0),
    UploadedByUserId INT NOT NULL CONSTRAINT FK_TimetableFiles_Users
        FOREIGN KEY REFERENCES dbo.Users(Id),
    UploadedAtUtc DATETIME2 NOT NULL CONSTRAINT DF_TimetableFiles_UploadedAtUtc DEFAULT (SYSUTCDATETIME()),
    IsActive BIT NOT NULL CONSTRAINT DF_TimetableFiles_IsActive DEFAULT (1)
);
/* One active official timetable PDF per class. */
CREATE UNIQUE INDEX UX_TimetableFiles_OneActive
    ON dbo.TimetableFiles(ClassId) WHERE IsActive = 1;

/* ---------- Helpful indexes ---------- */
CREATE INDEX IX_Enrollments_ClassStatus ON dbo.Enrollments(ClassId, Status);
CREATE INDEX IX_Enrollments_StudentStatus ON dbo.Enrollments(StudentId, Status);
CREATE INDEX IX_TeacherAssignments_Teacher ON dbo.TeacherAssignments(TeacherId);
CREATE INDEX IX_Homework_Subject ON dbo.Homework(SubjectId);
CREATE INDEX IX_Quizzes_Subject ON dbo.Quizzes(SubjectId);
CREATE INDEX IX_Announcements_Author ON dbo.Announcements(AuthorUserId);
CREATE INDEX IX_Results_Teacher ON dbo.Results(TeacherId);
CREATE INDEX IX_TeacherAssignments_Class ON dbo.TeacherAssignments(ClassId);

COMMIT TRANSACTION;
GO

PRINT 'SchoolPortalDB schema created successfully. Now run seed.sql.';
GO


/* ============================================================
   School Management System - seed data for testing
   Run AFTER schema.sql, once, in SSMS (just press Execute).
   It uses the SchoolPortalDB database created by schema.sql.

   Seed logins (all must change password on first login):
       Admin:    admin          / Admin@123
       Teacher:  teacher.ayesha / Teacher@123   (one class: 8-A)
       Teacher:  teacher.bilal  / Teacher@123   (two classes: 8-B, 9-A)
       Students: STU-001 ...    / Student@123
   The TEMP: values below are temporary passwords. On the first
   start the app replaces each one with a PBKDF2-HMAC-SHA256 hash
   (Windows BCrypt, fresh salt per user), so no plain password
   stays in the database. Passwords are permanent. Only the Admin can change a
   teacher/student password from the Admin panel.
   ============================================================ */
SET XACT_ABORT ON;
GO

USE SchoolPortalDB;
GO

IF EXISTS (SELECT 1 FROM dbo.Users WHERE LoginId = 'admin')
BEGIN
    PRINT 'Seed data already exists. Nothing inserted.';
END
ELSE
BEGIN

BEGIN TRANSACTION;

DECLARE @AdminTemp   NVARCHAR(255) = 'TEMP:Admin@123';
DECLARE @TeacherTemp NVARCHAR(255) = 'TEMP:Teacher@123';
DECLARE @StudentTemp NVARCHAR(255) = 'TEMP:Student@123';

/* Sections, classes, subjects */
INSERT INTO dbo.Sections (Name) VALUES ('A'), ('B');

DECLARE @SectionA INT = (SELECT Id FROM dbo.Sections WHERE Name = 'A');
DECLARE @SectionB INT = (SELECT Id FROM dbo.Sections WHERE Name = 'B');

INSERT INTO dbo.Classes (Name, SectionId, AcademicYear) VALUES
    ('8', @SectionA, '2026-27'),
    ('8', @SectionB, '2026-27'),
    ('9', @SectionA, '2026-27');

DECLARE @Class8A INT = (SELECT Id FROM dbo.Classes WHERE Name='8' AND SectionId=@SectionA AND AcademicYear='2026-27');
DECLARE @Class8B INT = (SELECT Id FROM dbo.Classes WHERE Name='8' AND SectionId=@SectionB AND AcademicYear='2026-27');
DECLARE @Class9A INT = (SELECT Id FROM dbo.Classes WHERE Name='9' AND SectionId=@SectionA AND AcademicYear='2026-27');

INSERT INTO dbo.Subjects (Name) VALUES
    ('Mathematics'), ('English'), ('Urdu'), ('Science'),
    ('Computer Science');

INSERT INTO dbo.ClassSubjects (ClassId, SubjectId)
SELECT c.Id, s.Id
FROM dbo.Classes c CROSS JOIN dbo.Subjects s
WHERE c.AcademicYear = '2026-27';

/* Teachers: Ayesha has ONE class, Bilal has TWO classes */
INSERT INTO dbo.Teachers (FullName, ContactNumber, Email, Qualification, JoiningDate) VALUES
    ('Ayesha Khan', '0300-1111111', 'ayesha@school.edu.pk', 'MSc Mathematics', '2024-08-01'),
    ('Bilal Ahmed', '0300-2222222', 'bilal@school.edu.pk', 'MSc Computer Science', '2023-08-01');

DECLARE @TeacherAyesha INT = (SELECT Id FROM dbo.Teachers WHERE Email = 'ayesha@school.edu.pk');
DECLARE @TeacherBilal  INT = (SELECT Id FROM dbo.Teachers WHERE Email = 'bilal@school.edu.pk');
DECLARE @Math INT = (SELECT Id FROM dbo.Subjects WHERE Name = 'Mathematics');
DECLARE @CS   INT = (SELECT Id FROM dbo.Subjects WHERE Name = 'Computer Science');
DECLARE @Eng  INT = (SELECT Id FROM dbo.Subjects WHERE Name = 'English');

INSERT INTO dbo.TeacherAssignments (TeacherId, ClassId, SubjectId, IsClassTeacher) VALUES
    (@TeacherAyesha, @Class8A, @Math, 1),   -- class teacher of 8-A (only class)
    (@TeacherBilal,  @Class8B, @CS,   1),   -- class teacher of 8-B
    (@TeacherBilal,  @Class9A, @CS,   1),   -- class teacher of 9-A
    (@TeacherAyesha, @Class8A, @Eng,  0);   -- Ayesha also teaches English in 8-A (still one class)

/* Students (12) */
INSERT INTO dbo.Students
    (FullName, FatherName, ContactNumber, Gender, RegistrationNumber, AdmissionDate)
VALUES
    ('Ali Hassan',    'Muhammad Hassan', '0301-1000001', 'Male',   'STU-001', '2026-04-01'),
    ('Fatima Noor',   'Ahmed Noor',      '0301-1000002', 'Female', 'STU-002', '2026-04-01'),
    ('Usman Tariq',   'Tariq Mehmood',   '0301-1000003', 'Male',   'STU-003', '2026-04-01'),
    ('Areeba Shahid', 'Shahid Iqbal',    '0301-1000004', 'Female', 'STU-004', '2026-04-01'),
    ('Hamza Sheikh',  'Imran Sheikh',    '0301-1000005', 'Male',   'STU-005', '2026-04-01'),
    ('Maryam Aslam',  'Aslam Khan',      '0301-1000006', 'Female', 'STU-006', '2026-04-01'),
    ('Bilal Hussain', 'Hussain Ahmed',   '0301-1000007', 'Male',   'STU-007', '2026-04-01'),
    ('Zainab Ali',    'Ali Raza',        '0301-1000008', 'Female', 'STU-008', '2026-04-01'),
    ('Ahmed Raza',    'Raza Khan',       '0301-1000009', 'Male',   'STU-009', '2026-04-01'),
    ('Hira Fatima',   'Fatima Bibi',     '0301-1000010', 'Female', 'STU-010', '2026-04-01'),
    ('Omar Farooq',   'Farooq Ahmed',    '0301-1000011', 'Male',   'STU-011', '2026-04-01'),
    ('Iqra Batool',   'Batool Khan',     '0301-1000012', 'Female', 'STU-012', '2026-04-01');

/* Enrollments: 8-A = STU-001..005, 8-B = STU-006..009, 9-A = STU-010..012 */
INSERT INTO dbo.Enrollments (StudentId, ClassId, RollNumber)
SELECT Id, @Class8A, CAST(RIGHT(RegistrationNumber, 3) AS INT)
FROM dbo.Students WHERE RegistrationNumber IN ('STU-001','STU-002','STU-003','STU-004','STU-005');

INSERT INTO dbo.Enrollments (StudentId, ClassId, RollNumber)
SELECT Id, @Class8B, CAST(RIGHT(RegistrationNumber, 3) AS INT) - 5
FROM dbo.Students WHERE RegistrationNumber IN ('STU-006','STU-007','STU-008','STU-009');

INSERT INTO dbo.Enrollments (StudentId, ClassId, RollNumber)
SELECT Id, @Class9A, CAST(RIGHT(RegistrationNumber, 3) AS INT) - 9
FROM dbo.Students WHERE RegistrationNumber IN ('STU-010','STU-011','STU-012');

/* Login accounts */
INSERT INTO dbo.Users (LoginId, PasswordHash, Role, MustChangePassword)
VALUES ('admin', @AdminTemp, 'Admin', 0);

INSERT INTO dbo.Users (LoginId, PasswordHash, Role, TeacherId, MustChangePassword) VALUES
    ('teacher.ayesha', @TeacherTemp, 'Teacher', @TeacherAyesha, 0),
    ('teacher.bilal',  @TeacherTemp, 'Teacher', @TeacherBilal, 0);

INSERT INTO dbo.Users (LoginId, PasswordHash, Role, StudentId, MustChangePassword)
SELECT RegistrationNumber, @StudentTemp, 'Student', Id, 0
FROM dbo.Students;

COMMIT TRANSACTION;

PRINT 'Seed data inserted: 1 admin, 2 teachers, 12 students.';

END
GO


/* ============================================================
   Fix: "Login failed for user 'SE-ABDULLAH\DELL'"
   Run this ONCE in SSMS (press Execute) with an account that
   can connect (for example the account you use in SSMS).
   It gives your Windows user access to SchoolPortalDB so the
   C++ app (Windows Authentication) can connect.
   ============================================================ */

USE master;
GO

/* 1. Make sure the database exists (schema.sql also does this). */
IF DB_ID(N'SchoolPortalDB') IS NULL
    CREATE DATABASE SchoolPortalDB;
GO

/* 2. Make sure your Windows user is a SQL Server login. */
IF NOT EXISTS (SELECT 1 FROM sys.server_principals
               WHERE name = N'SE-ABDULLAH\DELL')
    CREATE LOGIN [SE-ABDULLAH\DELL] FROM WINDOWS;
GO

/* 3. Give that login full rights inside SchoolPortalDB only. */
USE SchoolPortalDB;
GO

IF NOT EXISTS (SELECT 1 FROM sys.database_principals
               WHERE name = N'SE-ABDULLAH\DELL')
    CREATE USER [SE-ABDULLAH\DELL] FOR LOGIN [SE-ABDULLAH\DELL];
GO

ALTER ROLE db_owner ADD MEMBER [SE-ABDULLAH\DELL];
GO

PRINT 'Done. Now run schema.sql and seed.sql if you have not yet,';
PRINT 'then press F5 in Visual Studio and try login again.';
GO
