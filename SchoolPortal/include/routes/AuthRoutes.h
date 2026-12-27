#pragma once
#include <httplib.h>

#include "db/Database.h"
#include "util/Config.h"

// Auth routes:
//   POST /api/auth/login            Login ID + password (role from account)
//   GET  /api/auth/me               current user + CSRF token
//   POST /api/auth/logout           revoke session, clear cookie
//   POST /api/auth/change-password  change own password
//
// Status codes: 200 ok, 400 invalid input, 401 wrong credentials or
// no session, 403 disabled account / wrong role / CSRF failure /
// must-change-password, 423 account locked after 5 wrong attempts,
// 500 database/server error.
void registerAuthRoutes(httplib::Server& server, const Database& db,
                        const Config& config);
