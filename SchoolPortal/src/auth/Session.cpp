#include "auth/Session.h"

#include "auth/Crypto.h"

#include <iostream>

#include "util/Json.h"

namespace {

// Constant-time comparison so token hashes cannot be guessed byte by
// byte through response timing.
bool secureEquals(const std::string& a, const std::string& b) {
    return crypto::secureEquals(a, b);
}

std::string trim(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t");
    if (first == std::string::npos) return "";
    const size_t last = text.find_last_not_of(" \t");
    return text.substr(first, last - first + 1);
}

}  // namespace

std::string randomTokenHex() {
    // 32 random bytes from the Windows BCrypt RNG, shown as hex.
    std::vector<unsigned char> bytes(32);
    if (!crypto::randomBytes(bytes)) return "";
    return crypto::toHex(bytes);
}

std::string sha256Hex(const std::string& text) {
    return crypto::toHex(crypto::sha256(text));
}

std::string deriveCsrfToken(const std::string& sessionToken) {
    // See the CSRF explanation in Session.h.
    return sha256Hex("csrf:" + sessionToken);
}

std::string sessionTokenFromRequest(const httplib::Request& req) {
    const std::string cookieHeader = req.get_header_value("Cookie");
    const std::string prefix = std::string(kSessionCookieName) + "=";

    size_t start = 0;
    while (start < cookieHeader.size()) {
        const size_t end = cookieHeader.find(';', start);
        const std::string part = trim(cookieHeader.substr(
            start, end == std::string::npos ? std::string::npos : end - start));
        if (part.rfind(prefix, 0) == 0) {
            return part.substr(prefix.size());
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return "";
}

std::string sessionCookieHeader(const std::string& token, const Config& config) {
    // HttpOnly: JavaScript cannot read the cookie (XSS protection).
    // SameSite=Lax: the cookie is not sent on cross-site POSTs.
    // Secure: only over HTTPS, enabled from config when deployed.
    std::string header = std::string(kSessionCookieName) + "=" + token +
                         "; HttpOnly; SameSite=Lax; Path=/; Max-Age=" +
                         std::to_string(config.sessionHours * 3600);
    if (config.secureCookie) header += "; Secure";
    return header;
}

std::string clearSessionCookieHeader(const Config& config) {
    std::string header = std::string(kSessionCookieName) +
                         "=; HttpOnly; SameSite=Lax; Path=/; Max-Age=0; "
                         "Expires=Thu, 01 Jan 1970 00:00:00 GMT";
    if (config.secureCookie) header += "; Secure";
    return header;
}

bool loadCurrentUser(const Database& db, const httplib::Request& req,
                     CurrentUser& user, int& status, std::string& error) {
    const std::string token = sessionTokenFromRequest(req);
    if (token.empty()) {
        status = 401;
        error = "Not logged in.";
        return false;
    }

    // One query: session (not revoked, not expired) + user + name.
    // Expiry is checked in SQL against the database clock (UTC).
    std::vector<DbRow> rows;
    std::string dbError;
    const bool ok = db.query(
        "SELECT s.Id AS SessionId, s.CsrfTokenHash AS CsrfTokenHash, "
        "CONVERT(VARCHAR(30), s.ExpiresAtUtc, 126) AS ExpiresAtUtc, "
        "u.Id AS UserId, u.LoginId AS LoginId, u.Role AS Role, "
        "u.StudentId AS StudentId, u.TeacherId AS TeacherId, "
        "u.MustChangePassword AS MustChangePassword, "
        "u.IsActive AS IsActive, "
        "COALESCE(t.FullName, st.FullName, 'Administrator') AS DisplayName "
        "FROM dbo.Sessions s "
        "JOIN dbo.Users u ON u.Id = s.UserId "
        "LEFT JOIN dbo.Teachers t ON t.Id = u.TeacherId "
        "LEFT JOIN dbo.Students st ON st.Id = u.StudentId "
        "WHERE s.TokenHash = ? AND s.RevokedAtUtc IS NULL "
        "AND s.ExpiresAtUtc > SYSUTCDATETIME()",
        {sha256Hex(token)}, rows, dbError);
    if (!ok) {
        std::cerr << "Session lookup failed: " << dbError << "\n";
        status = 500;
        error = "Server error. Please try again.";
        return false;
    }
    if (rows.empty()) {
        status = 401;
        error = "Session expired. Please log in again.";
        return false;
    }

    const DbRow& row = rows[0];
    if (!row.at("IsActive").asBool(false)) {
        status = 403;
        error = "This account is disabled. Please contact the school office.";
        return false;
    }

    // The stored CSRF hash must match the token derived from this
    // cookie; otherwise the session row does not belong to this token.
    const std::string csrfToken = deriveCsrfToken(token);
    if (!secureEquals(sha256Hex(csrfToken), row.at("CsrfTokenHash").value)) {
        status = 401;
        error = "Session expired. Please log in again.";
        return false;
    }

    user.sessionId = row.at("SessionId").asInt();
    user.userId = row.at("UserId").asInt();
    user.loginId = row.at("LoginId").value;
    user.role = row.at("Role").value;
    user.displayName = row.at("DisplayName").value;
    user.studentId = row.at("StudentId").asInt(0);
    user.teacherId = row.at("TeacherId").asInt(0);
    user.mustChangePassword = row.at("MustChangePassword").asBool(false);
    user.csrfToken = csrfToken;
    user.csrfTokenHash = row.at("CsrfTokenHash").value;
    user.sessionExpiresAtUtc = row.at("ExpiresAtUtc").value + "Z";

    // Remember activity. A failure here must not break the request.
    long long affected = 0;
    std::string updateError;
    db.execute("UPDATE dbo.Sessions SET LastSeenAtUtc = SYSUTCDATETIME() "
               "WHERE Id = ?",
               {std::to_string(user.sessionId)}, affected, updateError);
    return true;
}

bool requireAuth(const Database& db, const httplib::Request& req,
                 httplib::Response& res, CurrentUser& user,
                 bool allowMustChangePassword) {
    int status = 401;
    std::string error;
    if (!loadCurrentUser(db, req, user, status, error)) {
        sendError(res, status, error);
        return false;
    }
    (void)allowMustChangePassword;  // passwords are permanent now
    return true;
}

bool requireRole(const Database& db, const httplib::Request& req,
                 httplib::Response& res, CurrentUser& user,
                 std::initializer_list<const char*> roles) {
    if (!requireAuth(db, req, res, user)) return false;
    for (const char* role : roles) {
        if (user.role == role) return true;
    }
    sendError(res, 403, "You do not have access to this page.");
    return false;
}

bool requireCsrf(const httplib::Request& req, httplib::Response& res,
                 const CurrentUser& user) {
    const std::string sent = req.get_header_value("X-CSRF-Token");
    if (sent.empty() || !secureEquals(sha256Hex(sent), user.csrfTokenHash)) {
        sendError(res, 403,
                  "Security check failed. Please refresh the page and try again.");
        return false;
    }
    return true;
}
