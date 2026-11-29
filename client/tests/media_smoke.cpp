#include "../src/media.hpp"
#include "../src/pixel_conversion.hpp"
#include "../src/h264_framing.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <thread>
#include <string_view>

namespace {
bool framingRegression() {
    using remote::media::detail::NormalizeH264AccessUnit;
    unsigned checks = 0;
    const auto expect = [&](bool passed, const char* label) {
        if (!passed) throw std::runtime_error(label);
        ++checks;
    };
    const auto rejects = [&](std::vector<uint8_t> bytes, uint32_t lengthBytes, const char* label) {
        bool rejected = false;
        try { (void)NormalizeH264AccessUnit(std::move(bytes), true, lengthBytes); }
        catch (const std::runtime_error&) { rejected = true; }
        expect(rejected, label);
    };
    try {
        // AVCC's big-endian length 300 starts with 00 00 01, which must
        // not be mistaken for an Annex-B start code when avcC says AVCC.
        std::vector<uint8_t> avcc300{0, 0, 1, 0x2c};
        avcc300.insert(avcc300.end(), 300, 0xaa);
        avcc300[4] = 0x65;
        std::vector<uint8_t> expected300{0, 0, 0, 1};
        expected300.insert(expected300.end(), avcc300.begin() + 4, avcc300.end());
        expect(NormalizeH264AccessUnit(avcc300, true, 4) == expected300, "AVCC length 300 / Annex-B collision");
        const std::vector<uint8_t> annexB4{0, 0, 0, 1, 0x65, 0xaa};
        const std::vector<uint8_t> annexB3{0, 0, 1, 0x65, 0xaa};
        expect(NormalizeH264AccessUnit(annexB4, false, 4) == annexB4, "four-byte Annex-B passthrough");
        expect(NormalizeH264AccessUnit(annexB3, false, 4) == annexB3, "three-byte Annex-B passthrough");
        const std::vector<uint8_t> twoNals{0, 0, 0, 1, 0x67, 0xaa, 0, 0, 0, 1, 0x65};
        expect(NormalizeH264AccessUnit({2, 0x67, 0xaa, 1, 0x65}, true, 1) == twoNals, "one-byte AVCC lengths");
        expect(NormalizeH264AccessUnit({0, 2, 0x67, 0xaa, 0, 1, 0x65}, true, 2) == twoNals, "two-byte AVCC lengths");
        expect(NormalizeH264AccessUnit({0, 0, 0, 2, 0x67, 0xaa, 0, 0, 0, 1, 0x65}, true, 4) == twoNals, "four-byte AVCC lengths");
        rejects({0, 0}, 4, "truncated AVCC length must fail");
        rejects({0, 0, 0, 4, 0x65}, 4, "truncated AVCC payload must fail");
        rejects({0, 0, 0, 0}, 4, "zero AVCC length must fail");
        rejects({1, 0x65}, 0, "zero-byte length field must fail");
        rejects({1, 0x65}, 5, "oversized length field must fail");
        expect(NormalizeH264AccessUnit({}, true, 4).empty(), "empty access unit");
        std::cout << "PASS H264 framing regression checks=" << checks << '\n';
        return true;
    } catch (const std::exception& error) {
        std::cerr << "FAIL H264 framing regression: " << error.what() << '\n';
        return false;
    }
}

bool isIdr(const std::vector<uint8_t>& bytes) {
    for (size_t i = 0; i + 3 < bytes.size(); ++i) {
        if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1 &&
            (bytes[i + 3] & 0x1fU) == 5) return true;
    }
    return false;
}

int roundtrip(const std::string& encoderMode) {
    remote::media::DesktopH264Capture capture;
    remote::media::VideoConfig config{640, 360, 30, 2'000'000, 0};
    config.encoderMode = encoderMode;
    std::atomic<unsigned> frames{0};
    std::mutex encodedMutex;
    std::vector<remote::media::EncodedVideoFrame> encoded;
    std::string error;
    if (!capture.Start(config, [&](remote::media::EncodedVideoFrame frame) {
            if (!frame.annexB.empty()) {
                ++frames;
                std::lock_guard lock(encodedMutex);
                encoded.push_back(std::move(frame));
            }
        }, &error)) {
        std::cerr << "FAIL mode=" << encoderMode << " capture/encoder start failed: " << error << '\n';
        return 2;
    }
    std::cout << "requested_encoder=" << encoderMode << " actual_encoder=" << capture.EncoderName()
              << " fallback_reason=" << capture.EncoderFallbackReason() << '\n';
    std::this_thread::sleep_for(std::chrono::seconds(1));
    const auto framesBeforeKeyframeRequest = frames.load();
    capture.RequestKeyframe();
    std::this_thread::sleep_for(std::chrono::seconds(2));
    capture.Stop();
    const auto performance = capture.PerformanceStats();
    std::cout << "gpu_nv12=" << performance.gpuConversion
              << " capture_convert_ms=" << performance.captureConvertMs
              << " encode_submit_ms=" << performance.encodeSubmitMs << '\n';
    const auto actualEncoder = capture.EncoderName();
    if ((encoderMode == "hardware" && !actualEncoder.starts_with("Hardware:")) ||
        (encoderMode == "software" && !actualEncoder.starts_with("Software:")) || actualEncoder.empty()) {
        std::cerr << "encoder selection mismatch: requested=" << encoderMode
                  << " actual=" << actualEncoder << '\n';
        return 11;
    }
    std::cout << "mode=" << encoderMode << " encoded access units=" << frames.load()
              << " actual_encoder=" << capture.EncoderName()
              << " fallback_reason=" << capture.EncoderFallbackReason() << '\n';
    if (!capture.LastError().empty()) {
        std::cerr << "capture runtime failure: " << capture.LastError() << '\n';
        return 8;
    }
    if (frames.load() < 10) return 3;
    const auto& first = encoded.front().annexB;
    const bool threeByteStart = first.size() >= 4 && first[0] == 0 && first[1] == 0 && first[2] == 1;
    const bool fourByteStart = first.size() >= 5 && first[0] == 0 && first[1] == 0 && first[2] == 0 && first[3] == 1;
    if (!threeByteStart && !fourByteStart) {
        std::cerr << "encoder did not produce Annex-B H264\n";
        return 7;
    }
    if (std::none_of(encoded.begin(), encoded.end(), [](const auto& frame) { return isIdr(frame.annexB); })) {
        std::cerr << "encoder produced no H264 IDR access unit\n";
        return 9;
    }
    const auto afterRequest = encoded.begin() + std::min<size_t>(framesBeforeKeyframeRequest, encoded.size());
    if (std::none_of(afterRequest, encoded.end(), [](const auto& frame) { return isIdr(frame.annexB); })) {
        std::cerr << "no IDR received after keyframe request\n";
        return 10;
    }

    remote::media::H264VideoDecoder decoder;
    std::atomic<unsigned> decoded{0};
    if (!decoder.Open(config, [&](remote::media::DecodedVideoFrame frame) {
            if (frame.width == config.width && frame.height == config.height && !frame.bgra.empty()) ++decoded;
        }, &error)) {
        std::cerr << "decoder open failed: " << error << '\n';
        return 4;
    }
    for (const auto& frame : encoded) {
        if (!decoder.PushAccessUnit(frame.annexB.data(), frame.annexB.size(), frame.pts100ns, &error)) {
            std::cerr << "decoder input failed: " << error << '\n';
            return 5;
        }
    }
    decoder.Close();
    std::cout << "mode=" << encoderMode << " decoded frames=" << decoded.load() << '\n';
    return decoded.load() >= 10 ? 0 : 6;
}
} // namespace

bool pixelConversionRegression() {
    unsigned checks = 0; uint32_t random = 0x12345678;
    for (const uint32_t width : {2U, 6U, 8U, 10U, 16U, 18U, 128U}) {
        constexpr uint32_t height = 4; const uint32_t stride = width + 16;
        std::vector<uint8_t> nv12(static_cast<size_t>(stride) * height * 3 / 2);
        for (auto& value : nv12) { random = random * 1664525U + 1013904223U; value = static_cast<uint8_t>(random >> 24); }
        std::vector<uint8_t> converted;
        remote::media::detail::Nv12ToBgra(nv12.data(), width, height, stride, converted);
        for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) {
            const int yy = std::max(0, static_cast<int>(nv12[static_cast<size_t>(y) * stride + x]) - 16);
            const auto chroma = static_cast<size_t>(stride) * height + static_cast<size_t>(y / 2) * stride + (x & ~1U);
            const int u = nv12[chroma] - 128, v = nv12[chroma + 1] - 128;
            const uint8_t expected[4] = {
                static_cast<uint8_t>(std::clamp((298 * yy + 516 * u + 128) >> 8, 0, 255)),
                static_cast<uint8_t>(std::clamp((298 * yy - 100 * u - 208 * v + 128) >> 8, 0, 255)),
                static_cast<uint8_t>(std::clamp((298 * yy + 409 * v + 128) >> 8, 0, 255)), 255};
            for (unsigned channel = 0; channel < 4; ++channel) {
                ++checks;
                if (converted[(static_cast<size_t>(y) * width + x) * 4 + channel] != expected[channel]) {
                    std::cerr << "FAIL SIMD NV12 conversion width=" << width << " x=" << x << " y=" << y << '\n'; return false;
                }
            }
        }
    }
    std::cout << "PASS bit-exact NV12/BGRA conversion channels=" << checks << '\n'; return true;
}

int main(int argc, char** argv) {
    if (!pixelConversionRegression()) return 13;
    if (!framingRegression()) return 12;
    if (argc == 2 && std::string_view(argv[1]) == "--framing-only") return 0;
    if (argc == 1) {
        for (const auto& mode : {"auto", "software"}) {
            if (const auto status = roundtrip(mode); status != 0) return status;
        }
        std::cout << "PASS automatic selection and forced software encode/decode\n";
        return 0;
    }
    if (argc == 2) {
        const std::string_view argument(argv[1]);
        constexpr std::string_view prefix = "--encoder=";
        if (argument.starts_with(prefix)) {
            const auto mode = argument.substr(prefix.size());
            if (mode == "auto" || mode == "software" || mode == "hardware")
                return roundtrip(std::string(mode));
        }
    }
    std::cerr << "Usage: media-smoke [--encoder=auto|software|hardware] [--framing-only]\n"
              << "The hardware probe fails explicitly if no usable hardware encoder exists.\n";
    return 64;
}
