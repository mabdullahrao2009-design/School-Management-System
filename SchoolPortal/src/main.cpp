// School Management System - C++ backend (Visual Studio, F5 to run)
//
// One C++ program does everything:
//   1. Serves the frontend (HTML/CSS/JS) from the frontend folder.
//   2. Answers the REST API under /api/... with JSON.
//   3. Talks to Microsoft SQL Server through ODBC (Windows Auth).
//   4. Opens the login page in the default browser on start.
//
// Portals: Admin, Teacher and Student, all behind one login page.
// The server finds the role from the account - there are no role
// tabs. Role and ownership are checked on every API request, and
// the /admin, /teacher and /student pages themselves are also
// guarded here, so a student cannot even open a teacher page.
//
// Route groups (see README for the full list):
//   /api/auth     login, me, logout
//   /api/admin    dashboard, people, structure, fees, timetable,
//                 holidays, announcements, import, promote,
//                 reports, activity log
//   /api/teacher  home, attendance, holidays, student info,
//                 results, quizzes, timetable, homework,
//                 announcements
//   /api/student  home, result card, timetable, attendance,
//                 announcements, homework, fees (read-only)

#include <httplib.h>

#include <chrono>
#include <iostream>
#include <string>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include "auth/Password.h"
#include "auth/Session.h"
#include "db/Database.h"
#include "routes/AdminRoutes.h"
#include "routes/AuthRoutes.h"
#include "routes/StudentRoutes.h"
#include "routes/TeacherRoutes.h"
#include "util/Config.h"
#include "util/Json.h"

namespace {

// seed.sql inserts temporary passwords as "TEMP:<password>" so the
// script stays readable. On the first start the app replaces every
// such value with a proper PBKDF2 hash (fresh salt per user), so no
// plain password remains in the database after that.
void hashSeedTemporaryPasswords(const Database& database) {
    if (!database.isConfigured()) return;
    std::vector<DbRow> rows;
    std::string error;
    if (!database.query(
            "SELECT Id AS Id, LoginId AS LoginId, "
            "PasswordHash AS PasswordHash FROM dbo.Users "
            "WHERE PasswordHash LIKE 'TEMP:%'",
            {}, rows, error)) {
        std::cerr << "Note: could not check seed passwords (" << error
                  << "). Is the database created and seeded? "
                     "See README (SSMS steps).\n";
        return;
    }
    int hashed = 0;
    for (const DbRow& row : rows) {
        const std::string plain =
            temporarySeedPasswordText(row.at("PasswordHash").value);
        const std::string hash = hashPassword(plain);
        long long affected = 0;
        if (!hash.empty() &&
            database.execute(
                "UPDATE dbo.Users SET PasswordHash = ? WHERE Id = ? "
                "AND PasswordHash LIKE 'TEMP:%'",
                {hash, std::to_string(row.at("Id").asInt())}, affected,
                error)) {
            ++hashed;
        } else {
            std::cerr << "Warning: could not hash the seed password for "
                      << row.at("LoginId").value << ".\n";
        }
    }
    if (hashed > 0) {
        std::cout << "First run: hashed " << hashed
                  << " seed temporary password(s). "
                     "No plain passwords remain in the database.\n";
    }
}

// Opens the login page in the default browser (Windows only).
void openBrowser(const std::string& url) {
#ifdef _WIN32
    ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr,
                  SW_SHOWNORMAL);
#else
    (void)url;
#endif
}

// True for paths that belong to one portal, e.g. /admin/students.html
bool portalPath(const std::string& path, const char* portal) {
    const std::string prefix = std::string("/") + portal + "/";
    return path.rfind(prefix, 0) == 0;
}

}  // namespace

int main(int argc, char* argv[]) {
    const std::string configPath = argc > 1 ? argv[1] : "";
    const Config config = loadConfig(configPath);
    Database database(config.connectionString);

    if (!database.isConfigured()) {
        std::cerr << "WARNING: no database connection string in "
                     "config.json. Copy config.example.json to "
                     "config.json and check the README SSMS steps.\n";
    } else {
        std::string error;
        if (database.testConnection(error)) {
            std::cout << "Database: connected.\n";
            hashSeedTemporaryPasswords(database);
        } else {
            std::cerr << "WARNING: cannot connect to SQL Server: " << error
                      << "\nCheck that SQL Server is running, the "
                         "database exists (database/schema.sql + "
                         "seed.sql in SSMS) and config.json matches "
                         "your instance (for example "
                         "localhost\\SQLEXPRESS).\n";
        }
    }

    httplib::Server server;

    // Basic security headers on every response.
    server.set_default_headers(
        {{"X-Content-Type-Options", "nosniff"},
         {"X-Frame-Options", "DENY"},
         {"Referrer-Policy", "same-origin"}});

    // The official timetable PDF may be up to 5 MB; allow a little
    // more for the multipart wrapping. The upload handler itself
    // answers JSON 413 above 5 MB.
    server.set_payload_max_length(7 * 1024 * 1024);

    // Guard the portal pages themselves: /admin/* needs an Admin
    // session, /teacher/* a Teacher session, /student/* a Student
    // session. Everyone else is sent back to the login page. (The
    // API routes check role and ownership again on every request.)
    server.set_pre_routing_handler(
        [&database](const httplib::Request& req, httplib::Response& res) {
            const char* neededRole = nullptr;
            if (portalPath(req.path, "admin")) neededRole = "Admin";
            if (portalPath(req.path, "teacher")) neededRole = "Teacher";
            if (portalPath(req.path, "student")) neededRole = "Student";
            if (neededRole == nullptr) {
                return httplib::Server::HandlerResponse::Unhandled;
            }
            CurrentUser user;
            int status = 401;
            std::string error;
            if (!loadCurrentUser(database, req, user, status, error) ||
                user.role != neededRole) {
                res.set_redirect("/");
                return httplib::Server::HandlerResponse::Handled;
            }
            return httplib::Server::HandlerResponse::Unhandled;
        });

    // ---- Health ---------------------------------------------------
    server.Get("/api/health", [](const httplib::Request&, httplib::Response& res) {
        sendJson(res, 200, {{"status", "ok"},
                            {"service", "School Management System"}});
    });
    server.Get("/api/health/db",
               [&database](const httplib::Request&, httplib::Response& res) {
                   std::string error;
                   if (database.testConnection(error)) {
                       sendJson(res, 200, {{"status", "ok"},
                                           {"database", "connected"}});
                   } else {
                       sendJson(res, 500,
                                {{"status", "error"},
                                 {"database", "not connected"},
                                 {"error", error}});
                   }
               });

    // ---- API routes -------------------------------------------------
    registerAuthRoutes(server, database, config);
    // Admin extra routes (fees, reports, ...) are registered BEFORE
    // the main admin routes so that, for example,
    // GET /api/admin/students/promote-candidates is not captured by
    // GET /api/admin/students/{id}.
    registerAdminExtraRoutes(server, database, config);
    registerAdminRoutes(server, database);
    registerTeacherRoutes(server, database);
    registerTeacherExtraRoutes(server, database);
    registerStudentRoutes(server, database, config);

    // Unknown API routes return JSON, not an HTML error page.
    server.set_error_handler([](const httplib::Request& req,
                                httplib::Response& res) {
        if (req.path.rfind("/api/", 0) == 0 && res.status == 404) {
            sendError(res, 404, "API route not found");
        }
    });

    // ---- Frontend files ---------------------------------------------
    if (!server.set_mount_point("/", config.frontendPath)) {
        std::cerr << "WARNING: frontend folder not found: "
                  << config.frontendPath << "\n";
    }

    const std::string url =
        "http://localhost:" + std::to_string(config.port);
    std::cout << "School Management System\n"
              << "Open: " << url << "\n"
              << "Press Ctrl+C to stop.\n";

    if (config.openBrowserOnStart) {
        // Give the server a moment to start listening, then open
        // the login page in the default browser.
        std::thread([url] {
            std::this_thread::sleep_for(std::chrono::milliseconds(700));
            openBrowser(url);
        }).detach();
    }

    // Local app: listen on this computer only.
    if (!server.listen("127.0.0.1", config.port)) {
        std::cerr << "Could not start the server on port " << config.port
                  << ". Is the app already running, or is another "
                     "program using this port?\n";
        return 1;
    }
    return 0;
}
