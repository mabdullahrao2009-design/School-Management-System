#include "routes/AuthRoutes.h"

#include <nlohmann/json.hpp>

#include <cctype>
#include <iostream>

#include "auth/Password.h"
#include "auth/Session.h"
#include "util/Json.h"

namespace {

using nlohmann::json;

// Auth responses must never be cached by the browser or a proxy.
void noStore(httplib::Response& res) {
    res.set_header("Cache-Control", "no-store");
}

// Parses the JSON request body. Returns false (and sends 400) when
// the body is missing or not a JSON object.
bool parseBody(const httplib::Request& req, httplib::Response& res, json& body) {
    try {
        body = json::parse(req.body);
    } catch (...) {
        sendError(res, 400, "Invalid request. Please refresh the page and try again.");
        return false;
    }
    if (!body.is_object()) {
        sendError(res, 400, "Invalid request. Please refresh the page and try again.");
        return false;
    }
    return true;
}

// Reads a required string field. Returns false when missing/not text.
bool stringField(const json& body, const char* name, std::string& value) {
    if (!body.contains(name) || !body[name].is_string()) return false;
    value = body[name].get<std::string>();
    return true;
}

std::string trim(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "";
    const size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

// The JSON shape shared by login and /me. It never contains password
// hashes or token hashes.
json userJson(const CurrentUser& user) {
    json body = {{"userId", user.userId},
                 {"loginId", user.loginId},
                 {"role", user.role},
                 {"displayName", user.displayName},
                 {"mustChangePassword", user.mustChangePassword},
                 {"csrfToken", user.csrfToken},
                 {"sessionExpiresAtUtc", user.sessionExpiresAtUtc}};
    if (user.studentId > 0) body["studentId"] = user.studentId;
    if (user.teacherId > 0) body["teacherId"] = user.teacherId;
    return body;
}

void serverError(httplib::Response& res, const char* where,
                 const std::string& dbError) {
    std::cerr << where << " failed: " << dbError << "\n";
    sendError(res, 500, "Server error. Please try again.");
}


// Audit trail for security events (final audit: login and
// password change previously wrote no AuditLog row). Details never
// contain passwords or hashes. A failed audit insert is logged, not
// fatal - the login/password change itself already succeeded.
void writeAuthAudit(const Database& db, long long userId,
                    const std::string& action, const json& details) {
    long long affected = 0;
    std::string dbError;
    const bool ok = db.execute(
        "INSERT INTO dbo.AuditLog (UserId, Action, EntityType, EntityId, "
        "DetailsJson) VALUES (?, ?, 'User', ?, ?)",
        {std::to_string(userId), action, std::to_string(userId),
         details.dump()},
        affected, dbError);
    if (!ok) std::cerr << "Audit log write failed: " << dbError << "\n";
}

}  // namespace

void registerAuthRoutes(httplib::Server& server, const Database& db,
                        const Config& config) {
    // ---------------- POST /api/auth/login -------------------------
    server.Post("/api/auth/login",
                [&db, &config](const httplib::Request& req, httplib::Response& res) {
        noStore(res);
        json body;
        if (!parseBody(req, res, body)) return;

        // One login form for everyone: only Login ID + password.
        // The server finds the role from the account itself.
        std::string loginId, password;
        if (!stringField(body, "loginId", loginId) ||
            !stringField(body, "password", password)) {
            sendError(res, 400, "Login ID and password are required.");
            return;
        }
        loginId = trim(loginId);
        if (loginId.empty() || loginId.size() > 80) {
            sendError(res, 400, "Please enter your Login ID.");
            return;
        }
        if (password.empty() || password.size() > 200) {
            sendError(res, 400, "Please enter your password.");
            return;
        }

        // Find the account. Lock state is calculated in SQL so the
        // database clock (UTC) decides, not the browser clock.
        std::vector<DbRow> rows;
        std::string dbError;
        const bool ok = db.query(
            "SELECT u.Id AS UserId, u.LoginId AS LoginId, "
            "u.PasswordHash AS PasswordHash, u.Role AS Role, "
            "u.StudentId AS StudentId, u.TeacherId AS TeacherId, "
            "u.MustChangePassword AS MustChangePassword, "
            "u.IsActive AS IsActive, u.FailedLoginCount AS FailedLoginCount, "
            "CASE WHEN u.LockedUntilUtc > SYSUTCDATETIME() THEN 1 ELSE 0 END "
            "AS IsLocked, "
            "CASE WHEN u.LockedUntilUtc IS NOT NULL "
            "AND u.LockedUntilUtc <= SYSUTCDATETIME() THEN 1 ELSE 0 END "
            "AS LockExpired, "
            "CASE WHEN u.LockedUntilUtc > SYSUTCDATETIME() "
            "THEN DATEDIFF(MINUTE, SYSUTCDATETIME(), u.LockedUntilUtc) + 1 "
            "ELSE 0 END AS LockMinutesLeft, "
            "COALESCE(t.FullName, st.FullName, 'Administrator') AS DisplayName "
            "FROM dbo.Users u "
            "LEFT JOIN dbo.Teachers t ON t.Id = u.TeacherId "
            "LEFT JOIN dbo.Students st ON st.Id = u.StudentId "
            "WHERE u.LoginId = ?",
            {loginId}, rows, dbError);
        if (!ok) { serverError(res, "Login lookup", dbError); return; }

        // Generic message for every credential problem, so the page
        // never reveals whether a Login ID exists.
        const char* kInvalid = "Invalid Login ID or password.";

        if (rows.empty()) {
            // Verify against a dummy hash anyway, so "no such user"
            // takes about as long as "wrong password" (timing attacks
            // cannot easily list valid Login IDs). This is a hash of
            // a throwaway dummy password, not a real secret.
            verifyPassword(
                "pbkdf2-sha256$600000$00112233445566778899aabbccddeeff$"
                "b4dd602dd37ca03fa19bff1f45b45cd47f0e2b4fa0e6de636e2a3a08a307b5fc",
                password);
            sendError(res, 401, kInvalid);
            return;
        }

        const DbRow& account = rows[0];
        const long long userId = account.at("UserId").asInt();
        const std::string userIdText = std::to_string(userId);

        // Locked: answer 423 without checking the password, so the
        // response never reveals whether the password was correct.
        if (account.at("IsLocked").asBool(false)) {
            const long long minutes = account.at("LockMinutesLeft").asInt(1);
            sendError(res, 423,
                      "This account is temporarily locked after too many "
                      "wrong attempts. Please try again in " +
                          std::to_string(minutes) +
                          (minutes == 1 ? " minute." : " minutes."));
            return;
        }

        // An old lock has expired: start the failure counter again.
        long long failedCount = account.at("FailedLoginCount").asInt(0);
        if (account.at("LockExpired").asBool(false) && failedCount > 0) {
            long long affected = 0;
            db.execute("UPDATE dbo.Users SET FailedLoginCount = 0, "
                       "LockedUntilUtc = NULL WHERE Id = ?",
                       {userIdText}, affected, dbError);
            failedCount = 0;
        }

        if (!verifyPassword(account.at("PasswordHash").value, password)) {
            // Wrong password: count it, and lock for 15 minutes on
            // the 5th wrong attempt. SQL uses the old counter value
            // on the right-hand side, which is exactly what we want.
            long long affected = 0;
            const bool counted = db.execute(
                "UPDATE dbo.Users SET "
                "FailedLoginCount = FailedLoginCount + 1, "
                "LockedUntilUtc = CASE WHEN FailedLoginCount + 1 >= CAST(? AS INT) "
                "THEN DATEADD(MINUTE, CAST(? AS INT), SYSUTCDATETIME()) "
                "ELSE LockedUntilUtc END "
                "WHERE Id = ?",
                {std::to_string(kMaxFailedLogins),
                 std::to_string(kLockoutMinutes), userIdText},
                affected, dbError);
            if (!counted) { serverError(res, "Login lockout update", dbError); return; }

            if (failedCount + 1 >= kMaxFailedLogins) {
                sendError(res, 423,
                          "This account is temporarily locked after too many "
                          "wrong attempts. Please try again in " +
                              std::to_string(kLockoutMinutes) + " minutes.");
            } else {
                sendError(res, 401, kInvalid);
            }
            return;
        }

        // Password is correct from here. The role comes from the
        // account row; disabled accounts cannot log in.
        if (!account.at("IsActive").asBool(false)) {
            sendError(res, 403,
                      "This account is disabled. Please contact the school office.");
            return;
        }

        // Success: clear the failure counter and create the session.
        // Only hashes of the session token and CSRF token are stored.
        long long affected = 0;
        if (!db.execute("UPDATE dbo.Users SET FailedLoginCount = 0, "
                        "LockedUntilUtc = NULL WHERE Id = ?",
                        {userIdText}, affected, dbError)) {
            serverError(res, "Login counter reset", dbError);
            return;
        }

        const std::string token = randomTokenHex();
        if (token.empty()) {
            sendError(res, 500, "Server error. Please try again.");
            return;
        }
        const std::string csrfToken = deriveCsrfToken(token);
        if (!db.execute(
                "INSERT INTO dbo.Sessions "
                "(TokenHash, UserId, CsrfTokenHash, ExpiresAtUtc, LastSeenAtUtc) "
                "VALUES (?, ?, ?, DATEADD(HOUR, CAST(? AS INT), SYSUTCDATETIME()), "
                "SYSUTCDATETIME())",
                {sha256Hex(token), userIdText, sha256Hex(csrfToken),
                 std::to_string(config.sessionHours)},
                affected, dbError)) {
            serverError(res, "Session create", dbError);
            return;
        }

        // Read back the expiry so the frontend can show it.
        std::vector<DbRow> sessionRows;
        std::string expiresAtUtc;
        if (db.query("SELECT CONVERT(VARCHAR(30), ExpiresAtUtc, 126) "
                     "AS ExpiresAtUtc FROM dbo.Sessions WHERE TokenHash = ?",
                     {sha256Hex(token)}, sessionRows, dbError) &&
            !sessionRows.empty()) {
            expiresAtUtc = sessionRows[0].at("ExpiresAtUtc").value + "Z";
        }

        CurrentUser user;
        user.userId = userId;
        user.loginId = account.at("LoginId").value;
        user.role = account.at("Role").value;
        user.displayName = account.at("DisplayName").value;
        user.studentId = account.at("StudentId").asInt(0);
        user.teacherId = account.at("TeacherId").asInt(0);
        user.mustChangePassword = account.at("MustChangePassword").asBool(false);
        user.csrfToken = csrfToken;
        user.sessionExpiresAtUtc = expiresAtUtc;

        writeAuthAudit(db, userId, "Login", {{"role", user.role}});

        res.set_header("Set-Cookie", sessionCookieHeader(token, config));
        sendJson(res, 200, userJson(user));
    });

    // ---------------- GET /api/auth/me -----------------------------
    server.Get("/api/auth/me",
               [&db](const httplib::Request& req, httplib::Response& res) {
        noStore(res);
        CurrentUser user;
        // /me stays available during a forced password change so the
        // frontend knows who is logged in and gets the CSRF token.
        if (!requireAuth(db, req, res, user, /*allowMustChangePassword=*/true)) {
            return;
        }
        sendJson(res, 200, userJson(user));
    });

    // ---------------- POST /api/auth/logout ------------------------
    server.Post("/api/auth/logout",
                [&db, &config](const httplib::Request& req, httplib::Response& res) {
        noStore(res);
        CurrentUser user;
        if (!requireAuth(db, req, res, user, /*allowMustChangePassword=*/true)) {
            return;
        }
        if (!requireCsrf(req, res, user)) return;

        long long affected = 0;
        std::string dbError;
        if (!db.execute("UPDATE dbo.Sessions SET RevokedAtUtc = SYSUTCDATETIME() "
                        "WHERE Id = ? AND RevokedAtUtc IS NULL",
                        {std::to_string(user.sessionId)}, affected, dbError)) {
            serverError(res, "Logout", dbError);
            return;
        }
        res.set_header("Set-Cookie", clearSessionCookieHeader(config));
        sendJson(res, 200, {{"status", "ok"}, {"message", "Logged out."}});
    });

    // No self-service password change: passwords are permanent
    // and only the Admin can change a teacher/student password.
}
