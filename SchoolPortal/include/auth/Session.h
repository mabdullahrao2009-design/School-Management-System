#pragma once
#include <httplib.h>

#include <initializer_list>
#include <string>

#include "db/Database.h"
#include "util/Config.h"

// Server-side sessions, cookies, CSRF and the reusable route guards.
//
// How a session works:
//  - On login the server creates a random 32-byte token and sends it
//    to the browser in an HttpOnly cookie named "session".
//  - Only the SHA-256 hash of the token is stored in Sessions, so a
//    leaked database cannot be used to log in as someone.
//  - Logout and password change revoke rows in Sessions, which ends
//    the session immediately even if the cookie still exists.
//
// CSRF approach (important detail):
//  - The CSRF token is derived from the session token:
//        csrfToken = SHA256("csrf:" + sessionToken)
//    Only SHA256(csrfToken) is stored in Sessions.CsrfTokenHash.
//  - Because it is derived, GET /api/auth/me can recompute the same
//    CSRF token from the cookie and return it to the frontend,
//    without ever storing the plain token in the database.
//  - A cross-site attacker does not know the HttpOnly session cookie,
//    so they cannot derive the CSRF token or send the required
//    X-CSRF-Token header. Leaking a CSRF token does not reveal the
//    session token because SHA-256 cannot be reversed.

constexpr const char* kSessionCookieName = "session";
constexpr int kMaxFailedLogins = 5;     // wrong attempts before lockout
constexpr int kLockoutMinutes = 15;     // how long the lockout lasts

// The logged-in user, loaded from the session cookie on each request.
struct CurrentUser {
    long long userId = 0;
    long long sessionId = 0;
    std::string loginId;
    std::string role;          // Admin / Teacher / Student
    std::string displayName;   // teacher/student name, or Administrator
    long long studentId = 0;   // 0 when not a student
    long long teacherId = 0;   // 0 when not a teacher
    bool mustChangePassword = false;
    std::string csrfToken;          // plain token for the frontend
    std::string csrfTokenHash;      // hash stored in the database
    std::string sessionExpiresAtUtc;  // ISO text, e.g. 2026-12-26T10:00:00Z
};

// Random token (hex) and hashing helpers, built on the Windows BCrypt API.
std::string randomTokenHex();
std::string sha256Hex(const std::string& text);
std::string deriveCsrfToken(const std::string& sessionToken);

// Reads the session cookie from a request. Empty when absent.
std::string sessionTokenFromRequest(const httplib::Request& req);

// Builds the Set-Cookie header values for login and logout.
std::string sessionCookieHeader(const std::string& token, const Config& config);
std::string clearSessionCookieHeader(const Config& config);

// Loads the session + user for a request. Returns false and fills
// status/error when there is no valid session (401), the account is
// disabled (403) or the database failed (500). On success it also
// updates Sessions.LastSeenAtUtc.
bool loadCurrentUser(const Database& db, const httplib::Request& req,
                     CurrentUser& user, int& status, std::string& error);

// ---- Reusable guards for every protected route  -------
// Each guard writes the JSON error response itself and returns false
// when the request must stop. Hiding a button in the frontend is
// never security - these checks run on the server for every request.

// Requires a valid session. Unless allowMustChangePassword is true,
// a user who still has a temporary password is blocked with 403 so
// the only things they can do are /me, change-password and logout.
bool requireAuth(const Database& db, const httplib::Request& req,
                 httplib::Response& res, CurrentUser& user,
                 bool allowMustChangePassword = false);

// requireAuth + the user's role must be one of the given roles,
// otherwise 403. Example: requireRole(db, req, res, user, {"Admin"})
bool requireRole(const Database& db, const httplib::Request& req,
                 httplib::Response& res, CurrentUser& user,
                 std::initializer_list<const char*> roles);

// State-changing requests (POST/PUT/DELETE) must send the session's
// CSRF token in the X-CSRF-Token header, otherwise 403.
bool requireCsrf(const httplib::Request& req, httplib::Response& res,
                 const CurrentUser& user);
