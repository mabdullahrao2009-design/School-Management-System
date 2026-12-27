#pragma once
#include <string>

// Password hashing with the Windows BCrypt API:
// PBKDF2-HMAC-SHA256, 600,000 iterations, a fresh 16-byte random
// salt for every password. Only the formatted hash is stored in
// Users.PasswordHash - never a plain password.
//
// Stored format:
//   pbkdf2-sha256$600000$<salt as hex>$<derived key as hex>

// Hashes a new password. Returns an empty string on failure.
std::string hashPassword(const std::string& password);

// Checks a password against a stored pbkdf2-sha256 hash.
// Returns false for any other/unknown format.
bool verifyPassword(const std::string& storedHash,
                    const std::string& password);

// True when the stored value is a seed temporary password that the
// app must hash on first run (seed.sql writes "TEMP:<password>").
// After the first start no plain password remains in the database.
bool isTemporarySeedPassword(const std::string& storedValue);
std::string temporarySeedPasswordText(const std::string& storedValue);

// Password rule for new passwords: at least 8 characters with at
// least one letter and one number. Returns an empty string when
// acceptable, otherwise a message for the user.
std::string validateNewPassword(const std::string& password);
