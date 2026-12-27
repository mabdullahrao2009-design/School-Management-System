#pragma once
#include <string>

// Settings loaded from SchoolPortal/config.json (git-ignored, see
// .gitignore in the project root). config.example.json shows the
// format. The connection string uses Windows Authentication and
// must never be committed to Git.
struct Config {
    int port = 8080;
    std::string frontendPath = "frontend";
    std::string uploadsPath = "uploads";
    std::string connectionString;   // empty = database not configured yet
    bool secureCookie = false;      // true only when served over HTTPS
    int sessionHours = 8;
    bool openBrowserOnStart = true; // open the login page on start
};

// Finds config.json next to the project (Visual Studio F5 runs with
// the SchoolPortal folder as working directory; running the built
// .exe directly from x64\Debug or x64\Release also works because
// the executable folder and its parents are searched too).
// Frontend/uploads paths from the config are resolved the same way,
// so the app runs with F5 and nothing else.
Config loadConfig(const std::string& pathFromCommandLine);
