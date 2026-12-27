/* ============================================================
   Update an existing SchoolPortalDB for the v2 changes.
   Run ONCE in SSMS if your database was created with the
   previous version. Fresh installs do not need this file.
   - Subjects no longer have a code.
   - Passwords are permanent (no forced change).
   ============================================================ */
USE SchoolPortalDB;
GO

IF COL_LENGTH(N'dbo.Subjects', N'Code') IS NOT NULL
BEGIN
    DECLARE @constraint SYSNAME;
    SELECT @constraint = dc.name
    FROM sys.default_constraints dc
    JOIN sys.columns c
      ON c.object_id = dc.parent_object_id
     AND c.column_id = dc.parent_column_id
    WHERE dc.parent_object_id = OBJECT_ID(N'dbo.Subjects')
      AND c.name = N'Code';
    IF @constraint IS NOT NULL
        EXEC (N'ALTER TABLE dbo.Subjects DROP CONSTRAINT '
              + QUOTENAME(@constraint));

    SELECT @constraint = kc.name
    FROM sys.key_constraints kc
    JOIN sys.index_columns ic
      ON ic.object_id = kc.parent_object_id
     AND ic.index_id = kc.unique_index_id
    JOIN sys.columns c
      ON c.object_id = ic.object_id
     AND c.column_id = ic.column_id
    WHERE kc.parent_object_id = OBJECT_ID(N'dbo.Subjects')
      AND c.name = N'Code';
    IF @constraint IS NOT NULL
        EXEC (N'ALTER TABLE dbo.Subjects DROP CONSTRAINT '
              + QUOTENAME(@constraint));

    ALTER TABLE dbo.Subjects DROP COLUMN Code;
    PRINT 'Subject code column removed.';
END
GO

UPDATE dbo.Users SET MustChangePassword = 0;
PRINT 'All passwords are permanent now.';
GO
