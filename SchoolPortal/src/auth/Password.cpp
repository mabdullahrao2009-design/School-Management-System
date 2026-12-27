#include "auth/Password.h"

#include <cctype>
#include <cstdlib>
#include <vector>

#include "auth/Crypto.h"

namespace {

// OWASP-recommended iteration count for PBKDF2-HMAC-SHA256.
constexpr int kIterations = 600000;
constexpr size_t kSaltBytes = 16;
constexpr size_t kKeyBytes = 32;
const char* kPrefix = "pbkdf2-sha256$";
const char* kTempPrefix = "TEMP:";

// Splits "a$b$c$d" into parts. Returns false when the shape is wrong.
bool splitHash(const std::string& stored, std::vector<std::string>& parts) {
    parts.clear();
    size_t start = 0;
    while (true) {
        const size_t pos = stored.find('$', start);
        if (pos == std::string::npos) {
            parts.push_back(stored.substr(start));
            break;
        }
        parts.push_back(stored.substr(start, pos - start));
        start = pos + 1;
    }
    return parts.size() == 4 && parts[0] == "pbkdf2-sha256";
}

}  // namespace

std::string hashPassword(const std::string& password) {
    std::vector<unsigned char> salt(kSaltBytes);
    if (!crypto::randomBytes(salt)) return "";
    const auto key =
        crypto::pbkdf2Sha256(password, salt, kIterations, kKeyBytes);
    if (key.size() != kKeyBytes) return "";
    return std::string(kPrefix) + std::to_string(kIterations) + "$" +
           crypto::toHex(salt) + "$" + crypto::toHex(key);
}

bool verifyPassword(const std::string& storedHash,
                    const std::string& password) {
    std::vector<std::string> parts;
    if (!splitHash(storedHash, parts)) return false;

    const int iterations = std::atoi(parts[1].c_str());
    // Reject absurd values from a tampered row (DoS guard), but
    // accept older/lower counts so hashes stay verifiable.
    if (iterations < 1000 || iterations > 5000000) return false;

    std::vector<unsigned char> salt;
    std::vector<unsigned char> expected;
    if (!crypto::fromHex(parts[2], salt) || salt.empty()) return false;
    if (!crypto::fromHex(parts[3], expected) || expected.empty()) return false;

    const auto actual =
        crypto::pbkdf2Sha256(password, salt, iterations, expected.size());
    return crypto::secureEquals(actual, expected);
}

bool isTemporarySeedPassword(const std::string& storedValue) {
    return storedValue.rfind(kTempPrefix, 0) == 0 &&
           storedValue.size() > 5;
}

std::string temporarySeedPasswordText(const std::string& storedValue) {
    if (!isTemporarySeedPassword(storedValue)) return "";
    return storedValue.substr(5);
}

std::string validateNewPassword(const std::string& password) {
    if (password.size() < 8) {
        return "Password must be at least 8 characters long.";
    }
    if (password.size() > 128) {
        return "Password must be at most 128 characters long.";
    }
    bool hasLetter = false;
    bool hasDigit = false;
    for (unsigned char c : password) {
        if (std::isalpha(c)) hasLetter = true;
        if (std::isdigit(c)) hasDigit = true;
    }
    if (!hasLetter || !hasDigit) {
        return "Password must contain at least one letter and one number.";
    }
    return "";
}
