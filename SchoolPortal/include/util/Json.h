#pragma once
#include <httplib.h>
#include <nlohmann/json.hpp>

// Small helper so every API route replies with JSON and a status code.
inline void sendJson(httplib::Response& res, int status,
                     const nlohmann::json& body) {
    res.status = status;
    res.set_content(body.dump(), "application/json; charset=utf-8");
}

inline void sendError(httplib::Response& res, int status,
                      const std::string& message) {
    sendJson(res, status, {{"error", message}});
}
