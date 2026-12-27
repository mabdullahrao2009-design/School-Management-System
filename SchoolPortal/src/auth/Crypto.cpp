#include "auth/Crypto.h"

#include <cstdint>
#include <cstring>

#ifdef _WIN32
// Windows BCrypt (CNG). bcrypt.lib is linked from the .vcxproj.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#include <random>
#endif

namespace crypto {

bool randomBytes(std::vector<unsigned char>& bytes) {
    if (bytes.empty()) return true;
#ifdef _WIN32
    const NTSTATUS status = BCryptGenRandom(
        nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return status == 0;  // STATUS_SUCCESS
#else
    std::random_device device;
    for (auto& byte : bytes) byte = static_cast<unsigned char>(device());
    return true;
#endif
}

#ifdef _WIN32
std::vector<unsigned char> sha256(const unsigned char* data, size_t size) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
                                    nullptr, 0) != 0) {
        return {};
    }
    std::vector<unsigned char> hash(32);
    const NTSTATUS status = BCryptHash(
        algorithm, nullptr, 0, const_cast<PUCHAR>(data),
        static_cast<ULONG>(size), hash.data(),
        static_cast<ULONG>(hash.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status != 0) return {};
    return hash;
}

std::vector<unsigned char> pbkdf2Sha256(
    const std::string& password, const std::vector<unsigned char>& salt,
    int iterations, size_t keyLength) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
                                    nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) {
        return {};
    }
    std::vector<unsigned char> key(keyLength);
    const NTSTATUS status = BCryptDeriveKeyPBKDF2(
        algorithm,
        reinterpret_cast<PUCHAR>(const_cast<char*>(password.data())),
        static_cast<ULONG>(password.size()),
        const_cast<PUCHAR>(salt.data()), static_cast<ULONG>(salt.size()),
        static_cast<ULONGLONG>(iterations), key.data(),
        static_cast<ULONG>(key.size()), 0);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status != 0) return {};
    return key;
}
#else
// ---- Portable fallback (non-Windows test builds only) -------------
// Plain SHA-256 + HMAC + PBKDF2, written from the public specs so
// the password/session logic can be tested off Windows. The shipped
// Visual Studio build uses the BCrypt versions above instead.
namespace {

struct Sha256 {
    uint32_t state[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                         0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint64_t bitLength = 0;
    unsigned char block[64] = {};
    size_t blockSize = 0;

    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void transform(const unsigned char* data) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b,
            0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
            0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7,
            0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
            0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152,
            0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
            0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
            0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
            0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
            0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
            0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(data[i * 4]) << 24) | (uint32_t(data[i * 4 + 1]) << 16) |
                   (uint32_t(data[i * 4 + 2]) << 8) | uint32_t(data[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
        uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ (~e & g);
            const uint32_t t1 = h + s1 + ch + k[i] + w[i];
            const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = s0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
        state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    }

    void update(const unsigned char* data, size_t size) {
        for (size_t i = 0; i < size; ++i) {
            block[blockSize++] = data[i];
            if (blockSize == 64) {
                transform(block);
                bitLength += 512;
                blockSize = 0;
            }
        }
    }

    std::vector<unsigned char> finish() {
        const uint64_t totalBits = bitLength + blockSize * 8;
        block[blockSize++] = 0x80;
        if (blockSize > 56) {
            while (blockSize < 64) block[blockSize++] = 0;
            transform(block);
            blockSize = 0;
        }
        while (blockSize < 56) block[blockSize++] = 0;
        for (int i = 7; i >= 0; --i) {
            block[blockSize++] = static_cast<unsigned char>(totalBits >> (i * 8));
        }
        transform(block);
        std::vector<unsigned char> hash(32);
        for (int i = 0; i < 8; ++i) {
            hash[i * 4] = static_cast<unsigned char>(state[i] >> 24);
            hash[i * 4 + 1] = static_cast<unsigned char>(state[i] >> 16);
            hash[i * 4 + 2] = static_cast<unsigned char>(state[i] >> 8);
            hash[i * 4 + 3] = static_cast<unsigned char>(state[i]);
        }
        return hash;
    }
};

std::vector<unsigned char> hmacSha256(const std::string& key,
                                      const unsigned char* data, size_t size) {
    std::vector<unsigned char> keyBlock(64, 0);
    if (key.size() > 64) {
        const auto hashed = sha256(key);
        std::memcpy(keyBlock.data(), hashed.data(), hashed.size());
    } else if (!key.empty()) {
        std::memcpy(keyBlock.data(), key.data(), key.size());
    }
    std::vector<unsigned char> inner(64), outer(64);
    for (int i = 0; i < 64; ++i) {
        inner[i] = keyBlock[i] ^ 0x36;
        outer[i] = keyBlock[i] ^ 0x5c;
    }
    Sha256 innerHash;
    innerHash.update(inner.data(), inner.size());
    innerHash.update(data, size);
    const auto innerDigest = innerHash.finish();
    Sha256 outerHash;
    outerHash.update(outer.data(), outer.size());
    outerHash.update(innerDigest.data(), innerDigest.size());
    return outerHash.finish();
}

}  // namespace

std::vector<unsigned char> sha256(const unsigned char* data, size_t size) {
    Sha256 hasher;
    if (size > 0) hasher.update(data, size);
    return hasher.finish();
}

std::vector<unsigned char> pbkdf2Sha256(
    const std::string& password, const std::vector<unsigned char>& salt,
    int iterations, size_t keyLength) {
    std::vector<unsigned char> key;
    uint32_t blockIndex = 1;
    while (key.size() < keyLength) {
        std::vector<unsigned char> message = salt;
        message.push_back(static_cast<unsigned char>(blockIndex >> 24));
        message.push_back(static_cast<unsigned char>(blockIndex >> 16));
        message.push_back(static_cast<unsigned char>(blockIndex >> 8));
        message.push_back(static_cast<unsigned char>(blockIndex));
        auto u = hmacSha256(password, message.data(), message.size());
        std::vector<unsigned char> t = u;
        for (int i = 1; i < iterations; ++i) {
            u = hmacSha256(password, u.data(), u.size());
            for (size_t j = 0; j < t.size(); ++j) t[j] ^= u[j];
        }
        key.insert(key.end(), t.begin(), t.end());
        ++blockIndex;
    }
    key.resize(keyLength);
    return key;
}
#endif

std::vector<unsigned char> sha256(const std::string& text) {
    return sha256(reinterpret_cast<const unsigned char*>(text.data()),
                  text.size());
}

std::string toHex(const std::vector<unsigned char>& bytes) {
    static const char* digits = "0123456789abcdef";
    std::string hex;
    hex.reserve(bytes.size() * 2);
    for (unsigned char byte : bytes) {
        hex += digits[byte >> 4];
        hex += digits[byte & 0x0f];
    }
    return hex;
}

bool fromHex(const std::string& hex, std::vector<unsigned char>& bytes) {
    if (hex.size() % 2 != 0) return false;
    bytes.clear();
    bytes.reserve(hex.size() / 2);
    auto value = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < hex.size(); i += 2) {
        const int high = value(hex[i]);
        const int low = value(hex[i + 1]);
        if (high < 0 || low < 0) return false;
        bytes.push_back(static_cast<unsigned char>((high << 4) | low));
    }
    return true;
}

bool secureEquals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i]) ^
                static_cast<unsigned char>(b[i]);
    }
    return diff == 0;
}

bool secureEquals(const std::vector<unsigned char>& a,
                  const std::vector<unsigned char>& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff |= a[i] ^ b[i];
    return diff == 0;
}

}  // namespace crypto
