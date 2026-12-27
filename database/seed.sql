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
