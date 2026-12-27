#pragma once
#include <cstddef>
#include <string>
#include <vector>

// Small crypto helpers built on the Windows BCrypt API (bcrypt.lib).
// No third-party crypto library is needed on Windows.
//
//  - Passwords: PBKDF2-HMAC-SHA256, 600,000 iterations, a fresh
//    16-byte random salt per user (see Password.cpp).
//  - Session/CSRF tokens: 32 random bytes from BCryptGenRandom.
//  - Token storage: only the SHA-256 hash is kept in the database.
//
// A portable fallback (same algorithms, plain C++) is compiled only
// on non-Windows systems so the logic can be unit-tested there.
// The Visual Studio build always uses BCrypt.

namespace crypto {

// Fills `bytes` with cryptographically secure random bytes.
bool randomBytes(std::vector<unsigned char>& bytes);

// SHA-256 of the input bytes. Returns 32 bytes, empty on failure.
std::vector<unsigned char> sha256(const unsigned char* data, size_t size);
std::vector<unsigned char> sha256(const std::string& text);

// PBKDF2-HMAC-SHA256. Returns `keyLength` bytes, empty on failure.
std::vector<unsigned char> pbkdf2Sha256(const std::string& password,
                                        const std::vector<unsigned char>& salt,
                                        int iterations, size_t keyLength);

// Hex helpers (lowercase).
std::string toHex(const std::vector<unsigned char>& bytes);
bool fromHex(const std::string& hex, std::vector<unsigned char>& bytes);

// Constant-time comparison (lengths must already match to be equal).
bool secureEquals(const std::string& a, const std::string& b);
bool secureEquals(const std::vector<unsigned char>& a,
                  const std::vector<unsigned char>& b);

}  // namespace crypto
