#pragma once

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <array>
#include <chrono>
#include <stdexcept>
#include <string>
#include <string_view>

namespace remote::access {
inline bool validHex(std::string_view value) {
    if (value.size() != 64) return false;
    for (const char c : value) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}
inline std::string hex(const unsigned char* bytes, size_t length) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result(length * 2, '0');
    for (size_t i = 0; i < length; ++i) { result[2*i] = digits[bytes[i] >> 4]; result[2*i+1] = digits[bytes[i] & 15]; }
    return result;
}
inline std::string nonce() {
    std::array<unsigned char, 32> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) throw std::runtime_error("Secure nonce generation failed");
    return hex(bytes.data(), bytes.size());
}
inline std::string proof(std::string_view password, std::string_view requester, std::string_view target, std::string_view challenge) {
    if (password.empty() || password.size() > 4096 || !validHex(challenge)) throw std::invalid_argument("Invalid access authentication input");
    const std::string message = std::string("relay-control-auth-v1\n") + std::string(requester) + '\n' + std::string(target) + '\n' + std::string(challenge);
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    if (!HMAC(EVP_sha256(), password.data(), static_cast<int>(password.size()),
              reinterpret_cast<const unsigned char*>(message.data()), message.size(), digest.data(), &size) || size != 32)
        throw std::runtime_error("Access authentication failed");
    return hex(digest.data(), size);
}
inline bool verify(std::string_view expected, std::string_view supplied) {
    return validHex(expected) && validHex(supplied) && CRYPTO_memcmp(expected.data(), supplied.data(), 64) == 0;
}
}
