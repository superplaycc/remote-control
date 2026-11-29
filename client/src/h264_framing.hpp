#pragma once
#include <cstdint>
#include <cstddef>
#include <stdexcept>
#include <vector>

namespace remote::media::detail {
inline bool IsAnnexB(const std::vector<uint8_t>& bytes) {
    return bytes.size() >= 4 && bytes[0] == 0 && bytes[1] == 0 &&
        (bytes[2] == 1 || (bytes[2] == 0 && bytes[3] == 1));
}
inline std::vector<uint8_t> NormalizeH264AccessUnit(std::vector<uint8_t> bytes,
    bool lengthPrefixed, uint32_t lengthBytes) {
    // avcC is authoritative: e.g. AVCC length 300 (00 00 01 2c)
    // resembles an Annex-B start code but must still be parsed as a length.
    if (bytes.empty() || (!lengthPrefixed && IsAnnexB(bytes))) return bytes;
    if (lengthBytes < 1 || lengthBytes > 4) throw std::runtime_error("Invalid H264 NAL length size");
    std::vector<uint8_t> result; std::size_t p = 0;
    while (p < bytes.size()) {
        if (p + lengthBytes > bytes.size()) throw std::runtime_error("Truncated H264 NAL length");
        std::size_t n = 0;
        for (uint32_t i = 0; i < lengthBytes; ++i) n = (n << 8) | bytes[p++];
        if (!n || n > bytes.size() - p) throw std::runtime_error("Invalid H264 NAL length");
        result.insert(result.end(), {0, 0, 0, 1});
        result.insert(result.end(), bytes.begin() + p, bytes.begin() + p + n); p += n;
    }
    return result;
}
} // namespace remote::media::detail
