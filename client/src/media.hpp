#pragma once

#ifndef _WIN32
#error The desktop media pipeline is currently Windows-only.
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace remote::media {

struct VideoConfig {
    // The source is the whole selected display, scaled to this output size.
    // 1920x1080@30 is a requested encoder mode, not a guarantee that the
    // display, GPU encoder, driver, or network can sustain it.
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t fps = 30;
    uint32_t bitrateBps = 8'000'000;
    uint32_t outputIndex = 0;
    // auto prefers an asynchronous hardware MFT, with software fallback.
    // hardware is strict (useful for diagnostics); software disables probing.
    std::string encoderMode = "auto";
};

struct EncodedVideoFrame {
    std::vector<uint8_t> annexB;
    int64_t pts100ns = 0;
    bool keyframe = false;
};

struct DecodedVideoFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    int64_t pts100ns = 0;
    // Packed top-down BGRA8, width * height * 4 bytes.
    std::vector<uint8_t> bgra;
};

using EncodedFrameCallback = std::function<void(EncodedVideoFrame)>;
using DecodedFrameCallback = std::function<void(DecodedVideoFrame)>;

struct CapturePerformanceStats {
    // Latest local work durations, not end-to-end or network latency.
    double captureConvertMs = 0;
    double encodeSubmitMs = 0;
    bool gpuConversion = false;
};

// Starts only when Start() is explicitly called by the owning remote session.
// DXGI Desktop Duplication captures one selected display; Media Foundation's
// H.264 encoder turns each captured frame into an Annex-B access unit.
class DesktopH264Capture final {
public:
    DesktopH264Capture();
    ~DesktopH264Capture();
    DesktopH264Capture(const DesktopH264Capture&) = delete;
    DesktopH264Capture& operator=(const DesktopH264Capture&) = delete;

    bool Start(VideoConfig config, EncodedFrameCallback callback, std::string* error = nullptr);
    void Stop();
    void RequestKeyframe();
    // Receiver backpressure: lower capture cadence without changing resolution
    // or reopening the codec. Zero restores the session's requested frame rate.
    void SetFrameRateLimit(uint32_t fps) noexcept;
    bool running() const noexcept;
    std::string LastError() const;
    std::string EncoderName() const;
    std::string EncoderFallbackReason() const;
    CapturePerformanceStats PerformanceStats() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Accepts complete H.264 access units as delivered by an ordered WebRTC video
// track. The callback receives BGRA frames suitable for a WinUI WriteableBitmap.
class H264VideoDecoder final {
public:
    H264VideoDecoder();
    ~H264VideoDecoder();
    H264VideoDecoder(const H264VideoDecoder&) = delete;
    H264VideoDecoder& operator=(const H264VideoDecoder&) = delete;

    bool Open(VideoConfig config, DecodedFrameCallback callback, std::string* error = nullptr);
    bool PushAccessUnit(const uint8_t* data, size_t size, int64_t pts100ns,
                        std::string* error = nullptr);
    void Close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace remote::media
