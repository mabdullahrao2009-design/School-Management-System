#include "util/Config.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {

// Folder containing the running .exe (empty when unknown).
fs::path executableFolder() {
#ifdef _WIN32
    char buffer[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return {};
    return fs::path(buffer).parent_path();
#else
    std::error_code ec;
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    return ec ? fs::path() : exe.parent_path();
#endif
}

// Places the project files may live, most likely first:
//  - current folder          (Visual Studio F5: SchoolPortal folder)
//  - .exe folder             (x64\Debug or x64\Release)
//  - .exe folder's parents   (..\.. reaches the SchoolPortal folder)
std::vector<fs::path> searchBases() {
    std::vector<fs::path> bases;
    std::error_code ec;
    bases.push_back(fs::current_path(ec));
    fs::path folder = executableFolder();
    for (int i = 0; i < 4 && !folder.empty(); ++i) {
        bases.push_back(folder);
        if (folder == folder.parent_path()) break;
        folder = folder.parent_path();
    }
    // Also try a SchoolPortal subfolder (running from solution root).
    bases.push_back(fs::current_path(ec) / "SchoolPortal");
    return bases;
}

// First existing "<base>/<relative>" across the search bases.
std::string findExisting(const std::string& relative) {
    const fs::path rel(relative);
    if (rel.is_absolute()) {
        return fs::exists(rel) ? relative : "";
    }
    for (const fs::path& base : searchBases()) {
        const fs::path candidate = base / rel;
        std::error_code ec;
        if (fs::exists(candidate, ec)) {
            return fs::weakly_canonical(candidate, ec).string();
        }
    }
    return "";
}

bool readConfigFile(const std::string& path, Config& config) {
    std::ifstream file(path);
    if (!file) return false;

    try {
        nlohmann::json j;
        file >> j;

        if (j.contains("server")) {
            const auto& server = j["server"];
            config.port = server.value("port", config.port);
            config.frontendPath =
                server.value("frontendPath", config.frontendPath);
            config.uploadsPath =
                server.value("uploadsPath", config.uploadsPath);
            config.openBrowserOnStart =
                server.value("openBrowserOnStart", config.openBrowserOnStart);
        }
        if (j.contains("database")) {
            config.connectionString =
                j["database"].value("connectionString", std::string());
        }
        if (j.contains("security")) {
            const auto& security = j["security"];
            config.secureCookie =
                security.value("secureCookie", config.secureCookie);
            config.sessionHours =
                security.value("sessionHours", config.sessionHours);
        }
        std::cout << "Loaded config: " << path << "\n";
        return true;
    } catch (const std::exception& e) {
        std::cerr << "Config file " << path << " is not valid JSON: "
                  << e.what() << "\n";
        return false;
    }
}

}  // namespace

Config loadConfig(const std::string& pathFromCommandLine) {
    Config config;

    bool loaded = false;
    if (!pathFromCommandLine.empty()) {
        loaded = readConfigFile(pathFromCommandLine, config);
    }
    if (!loaded) {
        const std::string found = findExisting("config.json");
        if (!found.empty()) loaded = readConfigFile(found, config);
    }
    if (!loaded) {
        std::cerr << "WARNING: config.json not found. Copy "
                     "config.example.json to config.json in the "
                     "SchoolPortal folder and set the SQL Server "
                     "connection string.\n";
    }

    // Resolve frontend/uploads so F5 and direct .exe runs both work.
    const std::string frontend = findExisting(config.frontendPath);
    if (!frontend.empty()) config.frontendPath = frontend;
    const std::string uploads = findExisting(config.uploadsPath);
    if (!uploads.empty()) {
        config.uploadsPath = uploads;
    } else {
        // Create uploads next to the frontend folder's parent (the
        // SchoolPortal folder) so timetable PDFs have a home.
        std::error_code ec;
        fs::path base = fs::path(config.frontendPath).parent_path();
        if (base.empty()) base = fs::current_path(ec);
        const fs::path target = base / config.uploadsPath;
        fs::create_directories(target, ec);
        if (!ec) config.uploadsPath = target.string();
    }
    return config;
}
