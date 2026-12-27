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
