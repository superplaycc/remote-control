#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace remote::media::detail {
// BT.601 limited-range NV12 -> opaque BGRA. SSE2 is baseline on Windows x64;
// retain bit-exact scalar tails/fallback for arbitrary even widths.
inline void Nv12ToBgra(const uint8_t* src, uint32_t width, uint32_t height,
                      uint32_t stride, std::vector<uint8_t>& bgra) {
    bgra.resize(static_cast<size_t>(width) * height * 4);
    const auto* uv = src + static_cast<size_t>(stride) * height;
    for (uint32_t y = 0; y < height; ++y) {
        const auto* luma = src + static_cast<size_t>(y) * stride;
        const auto* chroma = uv + static_cast<size_t>(y / 2) * stride;
        auto* target = bgra.data() + static_cast<size_t>(y) * width * 4;
        uint32_t x = 0;
#if defined(_M_X64) || defined(__SSE2__)
        const auto zero = _mm_setzero_si128();
        const auto offset = _mm_set1_epi16(128);
        const auto rounding = _mm_set1_epi32(128);
        const auto blueCoefficients = _mm_set1_epi32((516 << 16) | 298);
        const auto redCoefficients = _mm_set1_epi32((409 << 16) | 298);
        const auto greenCoefficients = _mm_set1_epi32((static_cast<uint32_t>(static_cast<uint16_t>(-100)) << 16) | 298);
        const auto greenVCoefficients = _mm_set1_epi32(static_cast<uint16_t>(-208));
        for (; x + 8 <= width; x += 8) {
            const auto yy = _mm_unpacklo_epi8(_mm_subs_epu8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(luma + x)), _mm_set1_epi8(16)), zero);
            const auto pairs = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(chroma + x));
            const auto us = _mm_and_si128(pairs, _mm_set1_epi16(255));
            const auto vs = _mm_srli_epi16(pairs, 8);
            const auto u = _mm_sub_epi16(_mm_unpacklo_epi16(us, us), offset);
            const auto v = _mm_sub_epi16(_mm_unpacklo_epi16(vs, vs), offset);
            const auto yuLow = _mm_unpacklo_epi16(yy, u), yuHigh = _mm_unpackhi_epi16(yy, u);
            const auto yvLow = _mm_unpacklo_epi16(yy, v), yvHigh = _mm_unpackhi_epi16(yy, v);
            const auto b = _mm_packs_epi32(
                _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(yuLow, blueCoefficients), rounding), 8),
                _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(yuHigh, blueCoefficients), rounding), 8));
            const auto r = _mm_packs_epi32(
                _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(yvLow, redCoefficients), rounding), 8),
                _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(yvHigh, redCoefficients), rounding), 8));
            const auto g = _mm_packs_epi32(
                _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(yuLow, greenCoefficients),
                    _mm_madd_epi16(_mm_unpacklo_epi16(v, zero), greenVCoefficients)), rounding), 8),
                _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(yuHigh, greenCoefficients),
                    _mm_madd_epi16(_mm_unpackhi_epi16(v, zero), greenVCoefficients)), rounding), 8));
            const auto bg = _mm_unpacklo_epi8(_mm_packus_epi16(b, zero), _mm_packus_epi16(g, zero));
            const auto ra = _mm_unpacklo_epi8(_mm_packus_epi16(r, zero), _mm_set1_epi8(-1));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(target + x * 4), _mm_unpacklo_epi16(bg, ra));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(target + x * 4 + 16), _mm_unpackhi_epi16(bg, ra));
        }
#endif
        for (; x < width; ++x) {
            const int yy = std::max(0, static_cast<int>(luma[x]) - 16);
            const int u = chroma[x & ~1U] - 128, v = chroma[(x & ~1U) + 1] - 128;
            auto* p = target + x * 4;
            p[0] = static_cast<uint8_t>(std::clamp((298 * yy + 516 * u + 128) >> 8, 0, 255));
            p[1] = static_cast<uint8_t>(std::clamp((298 * yy - 100 * u - 208 * v + 128) >> 8, 0, 255));
            p[2] = static_cast<uint8_t>(std::clamp((298 * yy + 409 * v + 128) >> 8, 0, 255)); p[3] = 255;
        }
    }
}
}
