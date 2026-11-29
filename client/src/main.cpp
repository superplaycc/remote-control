#include <rtc/rtc.hpp>
#include <rtc/h264rtpdepacketizer.hpp>
#include <rtc/h264rtppacketizer.hpp>
#include <rtc/rtcpnackresponder.hpp>
#include <rtc/rtcpreceivingsession.hpp>
#include <rtc/rtcpsrreporter.hpp>
#include <nlohmann/json.hpp>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <shlobj.h>
#include "media.hpp"
#include "session_io.hpp"
#include "peer_lifecycle.hpp"
#include "access_auth.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <deque>
#include <string>
#include <syncstream>
#include <thread>
#include <vector>

using json = nlohmann::json;
using namespace std::chrono_literals;

namespace {
static std::string b64Encode(const std::string& input) {
    static constexpr char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out; out.reserve((input.size() + 2) / 3 * 4);
    uint32_t value = 0; int bits = -6;
    for (unsigned char c : input) { value = (value << 8) | c; bits += 8; while (bits >= 0) { out.push_back(table[(value >> bits) & 63]); bits -= 6; } }
    if (bits > -6) out.push_back(table[((value << 8) >> (bits + 8)) & 63]);
    while (out.size() % 4) out.push_back('=');
    return out;
}
static std::string b64Decode(const std::string& input) {
    const auto decode = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string out;
    out.reserve(input.size() * 3 / 4);
    uint32_t val = 0;
    int bits = -8;
    for (const unsigned char c : input) {
        if (c == '=') break;
        const int digit = decode(c);
        if (digit < 0) throw std::invalid_argument("invalid base64 file chunk");
        val = (val << 6U) | static_cast<uint32_t>(digit);
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<char>((val >> bits) & 0xffU));
            bits -= 8;
        }
    }
    return out;
}
static std::optional<std::string> safeFileName(std::string name) {
    // Preserve valid names exactly; reject unsafe names instead of silently
    // changing them or allowing a path component to escape the Desktop.
    if (name.empty() || name.size() > 180 || name == "." || name == ".." ||
        name.find_first_of("/\\:*?\"<>|") != std::string::npos ||
        name.find('\0') != std::string::npos || name.back() == '.' || name.back() == ' ')
        return std::nullopt;
    auto stem = name.substr(0, name.find('.'));
    std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
        (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) &&
         stem[3] >= '1' && stem[3] <= '9')) return std::nullopt;
    return name;
}
static std::filesystem::path desktopDirectory() {
    // Test harnesses can isolate output; normal clients use Windows' actual
    // Desktop known folder (including OneDrive/redirected Desktop locations).
    if (const char* overridePath = std::getenv("REMOTE_TEST_DESKTOP_DIR"); overridePath && *overridePath)
        return std::filesystem::u8path(overridePath);
    PWSTR knownFolder = nullptr;
    const auto result = SHGetKnownFolderPath(FOLDERID_Desktop, KF_FLAG_DEFAULT, nullptr, &knownFolder);
    if (SUCCEEDED(result) && knownFolder) {
        std::filesystem::path path(knownFolder);
        CoTaskMemFree(knownFolder);
        return path;
    }
    if (knownFolder) CoTaskMemFree(knownFolder);
    if (const char* profile = std::getenv("USERPROFILE"); profile && *profile)
        return std::filesystem::u8path(profile) / "Desktop";
    return std::filesystem::current_path();
}
static std::string utf8Path(const std::filesystem::path& path) {
    const auto value = path.u8string();
    return std::string(value.begin(), value.end());
}
}

// OpenSSL file loading uses a narrow Windows path. Stage public CA material
// under an ASCII temporary filename when the install directory is Unicode.
class SignalingCaBundle {
    std::filesystem::path temporary_;
    static std::string asciiPath(const std::filesystem::path& path) {
        std::string result;
        for (const wchar_t c : path.native()) {
            if (c > 127) return {};
            result.push_back(static_cast<char>(c));
        }
        return result;
    }
public:
    ~SignalingCaBundle() {
        if (!temporary_.empty()) { std::error_code ignored; std::filesystem::remove(temporary_, ignored); }
    }
    std::string prepare() {
        std::filesystem::path source;
        if (const wchar_t* configured = _wgetenv(L"REMOTE_TLS_CA_FILE"); configured && *configured) {
            source = std::filesystem::absolute(configured);
        } else {
            std::wstring executable(32768, L'\0');
            const DWORD count = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
            if (!count || count >= executable.size()) throw std::runtime_error("Cannot locate engine directory for TLS CA bundle");
            executable.resize(count);
            source = std::filesystem::path(executable).parent_path() / L"cacert.pem";
        }
        if (!std::filesystem::is_regular_file(source))
            throw std::runtime_error("TLS CA bundle missing: export cacert.pem beside remote-client.exe or set REMOTE_TLS_CA_FILE");
        if (auto ascii = asciiPath(source); !ascii.empty()) return ascii;
        std::wstring tempDirectory(32768, L'\0');
        const DWORD count = GetTempPathW(static_cast<DWORD>(tempDirectory.size()), tempDirectory.data());
        if (!count || count >= tempDirectory.size()) throw std::runtime_error("Cannot locate TLS CA temporary directory");
        tempDirectory.resize(count);
        wchar_t filename[MAX_PATH]{};
        if (!GetTempFileNameW(tempDirectory.c_str(), L"rca", 0, filename))
            throw std::runtime_error("Cannot create temporary TLS CA file");
        temporary_ = filename;
        std::filesystem::copy_file(source, temporary_, std::filesystem::copy_options::overwrite_existing);
        if (auto ascii = asciiPath(temporary_); !ascii.empty()) return ascii;
        std::wstring shortName(32768, L'\0');
        const DWORD shortCount = GetShortPathNameW(temporary_.c_str(), shortName.data(), static_cast<DWORD>(shortName.size()));
        if (shortCount && shortCount < shortName.size()) {
            shortName.resize(shortCount);
            if (auto ascii = asciiPath(shortName); !ascii.empty()) return ascii;
        }
        throw std::runtime_error("OpenSSL needs an ASCII CA path: set REMOTE_TLS_CA_FILE to an ASCII file location");
    }
};

static std::vector<std::string> splitList(const char* value) {
    std::vector<std::string> out;
    if (!value) return out;
    std::string item;
    for (char c : std::string(value)) {
        if (c == ';' || c == ',' || c == '\n' || c == '\r') {
            if (!item.empty()) out.push_back(item);
            item.clear();
        } else if (c != ' ' && c != '\t') item.push_back(c);
    }
    if (!item.empty()) out.push_back(item);
    return out;
}

static const char* candidateType(rtc::Candidate::Type type) {
    switch (type) {
        case rtc::Candidate::Type::Host: return "host";
        case rtc::Candidate::Type::ServerReflexive: return "srflx";
        case rtc::Candidate::Type::PeerReflexive: return "prflx";
        case rtc::Candidate::Type::Relayed: return "relay";
    }
    return "unknown";
}

int main(int argc, char** argv) {
    if (argc < 4) {
        std::osyncstream(std::cerr) << "Usage: remote-client <ws-url> <device-id> <agent-token> <peer-id> [stun-url]\n"
                     "   or: remote-client <ws-url> <device-id> <peer-id> with REMOTE_AGENT_TOKEN set\n";
        return 2;
    }
    const std::string wsUrl = argv[1], deviceId = argv[2];
    const char* envToken = std::getenv("REMOTE_AGENT_TOKEN");
    const bool tokenFromEnvironment = argc == 4 && envToken && *envToken;
    if (argc < 5 && !tokenFromEnvironment) {
        std::osyncstream(std::cerr) << "Missing agent token: pass it as argument 3 or set REMOTE_AGENT_TOKEN.\n";
        return 2;
    }
    const std::string token = tokenFromEnvironment ? envToken : argv[3];
    const std::string requestedPeer = tokenFromEnvironment ? argv[3] : argv[4];
    const std::string localPassword = std::getenv("REMOTE_LOCAL_ACCESS_PASSWORD") ? std::getenv("REMOTE_LOCAL_ACCESS_PASSWORD") : "";
    const std::string peerPassword = std::getenv("REMOTE_PEER_ACCESS_PASSWORD") ? std::getenv("REMOTE_PEER_ACCESS_PASSWORD") : "";
    if (!requestedPeer.empty() && peerPassword.empty()) {
        std::osyncstream(std::cerr) << "LOG: a target device access password is required\n";
        return 2;
    }
    if (localPassword.size() > 4096 || peerPassword.size() > 4096 || requestedPeer == deviceId) return 2;
    rtc::Configuration config;

    auto stunServers = splitList(std::getenv("REMOTE_STUN_SERVERS"));
    if (argc > 5 && std::string(argv[5]).size()) stunServers.insert(stunServers.begin(), argv[5]);
    if (stunServers.empty()) stunServers.emplace_back("stun:stun.l.google.com:19302");
    for (const auto& server : stunServers) config.iceServers.emplace_back(server);

    auto turnServers = splitList(std::getenv("REMOTE_TURN_SERVERS"));
    if (turnServers.empty()) {
        if (const char* legacy = std::getenv("REMOTE_TURN_URL")) turnServers.emplace_back(legacy);
    }
    const std::string turnUser = std::getenv("REMOTE_TURN_USER") ? std::getenv("REMOTE_TURN_USER") : "";
    const std::string turnPass = std::getenv("REMOTE_TURN_PASS") ? std::getenv("REMOTE_TURN_PASS") : "";
    for (const auto& url : turnServers) {
        rtc::IceServer server(url);
        server.username = turnUser;
        server.password = turnPass;
        config.iceServers.emplace_back(server);
    }
    config.enableIceTcp = false;
    config.disableAutoNegotiation = true;

    SignalingCaBundle signalingCa;
    rtc::WebSocketConfiguration wsConfig;
    wsConfig.disableTlsVerification = false;
    wsConfig.connectionTimeout = 10s;
    wsConfig.pingInterval = 5s;
    wsConfig.maxOutstandingPings = 3;
    if (wsUrl.starts_with("wss://")) {
        try { wsConfig.caCertificatePemFile = signalingCa.prepare(); }
        catch (const std::exception& error) {
            std::osyncstream(std::cerr) << "LOG: signaling TLS configuration failed: " << error.what() << "\n";
            return 2;
        }
    }
    auto pc = std::make_shared<rtc::PeerConnection>(config);
    auto ws = std::make_shared<rtc::WebSocket>(wsConfig);
    std::atomic<bool> registered{false}, running{true}, peerConnected{false}, offerSent{false};
    // ICE's Disconnected state is recoverable. Keep the session alive briefly
    // so a short network stall during an SCTP file transfer does not tear down
    // the controlled client; Failed/Closed and explicit signaling disconnects
    // still revoke access immediately.
    std::atomic<int64_t> peerDisconnectedAtMs{0};
    std::mutex wsSendMutex;
    std::atomic<bool> accessAuthorized{false};
    std::mutex accessMutex;
    std::string activePeer, controllerNonce, pendingPeer, pendingNonce;
    auto challengeTime = std::chrono::steady_clock::time_point{};
    auto attemptWindow = std::chrono::steady_clock::now();
    unsigned int authAttempts = 0;
    const auto currentPeer = [&] { std::lock_guard<std::mutex> lock(accessMutex); return activePeer; };
    const auto accessState = [&](const char* status, const std::string& peer, const char* role) {
        std::osyncstream(std::cout) << json{{"type","access_state"},{"status",status},{"peer_id",peer},{"role",role}}.dump() << std::endl;
    };
    const auto accessFailure = [&](const char* status, const std::string& error) {
        std::osyncstream(std::cout) << json{{"type","access_state"},{"status",status},
            {"peer_id",requestedPeer},{"role",requestedPeer.empty() ? "host" : "controller"},
            {"error",error}}.dump() << std::endl;
    };
    const auto envEnabled = [](const char* name) {
        const char* value = std::getenv(name);
        return value && (std::string(value) == "1" || std::string(value) == "true");
    };
    const bool hostRole = requestedPeer.empty();
    const bool managedClient = envEnabled("REMOTE_MANAGED_CLIENT");
    const bool shareDesktop = hostRole && envEnabled("REMOTE_SHARE_DESKTOP");
    // WinUI's file pipe is optional so the standalone CLI and older launchers
    // continue using the original stdin/control-channel transfer path.
    const char* filePipeEnv = std::getenv("REMOTE_FILE_PIPE");
    const std::string filePipeName = filePipeEnv ? filePipeEnv : "";
    const bool filePipeConfigured = !filePipeName.empty();
    remote::InputController inputController(hostRole && envEnabled("REMOTE_ALLOW_INPUT"));
    const char* videoPipeEnv = std::getenv("REMOTE_VIDEO_PIPE");
    auto framePipe = std::make_shared<remote::FramePipeWriter>(videoPipeEnv ? videoPipeEnv : "");
    remote::media::VideoConfig videoConfig;
    auto readVideoOption = [](const char* name, uint32_t fallback, uint32_t min, uint32_t max) {
        const char* value = std::getenv(name);
        if (!value || !*value) return fallback;
        char* end = nullptr;
        const auto parsed = std::strtoul(value, &end, 10);
        return end && *end == '\0' && parsed >= min && parsed <= max ? static_cast<uint32_t>(parsed) : fallback;
    };
    videoConfig.width = readVideoOption("REMOTE_VIDEO_WIDTH", 1920, 16, 7680) & ~1U;
    videoConfig.height = readVideoOption("REMOTE_VIDEO_HEIGHT", 1080, 16, 4320) & ~1U;
    videoConfig.fps = readVideoOption("REMOTE_VIDEO_FPS", 30, 1, 240);
    videoConfig.bitrateBps = readVideoOption("REMOTE_VIDEO_BITRATE", 8'000'000, 100'000, 100'000'000);
    videoConfig.outputIndex = readVideoOption("REMOTE_VIDEO_OUTPUT", 0, 0, 32);
    if (const char* mode = std::getenv("REMOTE_VIDEO_ENCODER")) {
        const std::string value(mode);
        if (value == "auto" || value == "software" || value == "hardware") videoConfig.encoderMode = value;
    }

    const uint32_t videoSsrc = static_cast<uint32_t>(std::hash<std::string>{}(deviceId)) | 1U;
    constexpr uint8_t videoPayloadType = 96;
    rtc::Description::Video videoDescription("desktop", rtc::Description::Direction::SendRecv);
    videoDescription.addH264Codec(videoPayloadType, "profile-level-id=42e034;packetization-mode=1;level-asymmetry-allowed=1");
    videoDescription.addSSRC(videoSsrc, deviceId);
    videoDescription.setBitrate(videoConfig.bitrateBps / 1000);
    auto videoTrack = pc->addTrack(videoDescription);
    auto rtpConfig = std::make_shared<rtc::RtpPacketizationConfig>(videoSsrc, deviceId, videoPayloadType,
                                                                   rtc::H264RtpPacketizer::ClockRate);
    auto h264Packetizer = std::make_shared<rtc::H264RtpPacketizer>(rtc::NalUnit::Separator::StartSequence, rtpConfig);
    h264Packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(rtpConfig));
    videoTrack->setMediaHandler(h264Packetizer);

    auto decoder = std::make_shared<remote::media::H264VideoDecoder>();
    std::atomic<uint64_t> encodedFrames{0}, decodedFrames{0}, videoDrops{0};
    std::atomic<int64_t> controlRttMs{-1}, outstandingPingMs{0};
    std::atomic<int64_t> decodeQueueUs{0}, decodeUs{0};
    std::atomic<int64_t> decodeAverageUs{0};
    std::atomic<uint32_t> remoteRequestedFps{30}, effectiveFrameRateLimit{0};
    std::atomic<uint64_t> decoderGeneration{0};
    struct VideoAccessUnit { rtc::binary bytes; int64_t pts; std::chrono::steady_clock::time_point received; uint64_t generation; };
    constexpr auto maxDecodeQueueAge = 50ms;
    constexpr size_t maxDecodeQueueFrames = 3;
    std::mutex decodeQueueMutex;
    std::condition_variable_any decodeQueueReady;
    std::deque<VideoAccessUnit> decodeQueue;
    std::atomic<bool> needsKeyframe{true};
    std::mutex decoderMutex;
    auto decodedFrame = [&, framePipe](remote::media::DecodedVideoFrame frame) {
        ++decodedFrames;
        if (accessAuthorized && !frame.bgra.empty()) framePipe->submit(std::move(frame.bgra), frame.width, frame.height, frame.width * 4);
    };
    std::atomic<bool> controlReady{false}, videoReady{false}, decoderReady{false};
    std::atomic<bool> captureAttempted{false};
    std::mutex captureMutex;
    std::mutex videoConfigMutex;
    auto capture = std::make_shared<remote::media::DesktopH264Capture>();
    std::mutex remoteEncoderMutex;
    std::string remoteEncoderName = "waiting for remote encoder";
    std::string remoteEncoderFallback;
    const auto currentVideoConfig = [&] {
        std::lock_guard lock(videoConfigMutex);
        return videoConfig;
    };
    const auto encodedFrameCallback = [&, videoTrack](remote::media::EncodedVideoFrame frame) {
        if (!accessAuthorized || !videoTrack->isOpen() || frame.annexB.empty()) return;
        ++encodedFrames;
        // RTP is sent directly by this libdatachannel version. Track's
        // bufferedAmount is always zero, not a usable video backlog metric.
        // Bound the receiver's decode queue by age instead of pretending this
        // SCTP-only counter applies to RTP.
        const auto timestamp = static_cast<uint32_t>((static_cast<uint64_t>(frame.pts100ns) * 9U) / 1000U);
        rtc::binary bytes(frame.annexB.size());
        std::memcpy(bytes.data(), frame.annexB.data(), frame.annexB.size());
        try { videoTrack->sendFrame(std::move(bytes), rtc::FrameInfo(timestamp)); }
        catch (const std::exception& error) { ++videoDrops; std::osyncstream(std::cerr) << "LOG: RTP send failed: " << error.what() << "\n"; }
    };
    auto revokeAccess = [&] {
        accessAuthorized = false;
        inputController.releaseAll();
        decoderReady = false;
        { std::lock_guard<std::mutex> lock(decodeQueueMutex); decodeQueue.clear(); }
        running = false;
    };
    std::mutex channelMutex;
    std::shared_ptr<rtc::DataChannel> controlChannel;
    std::shared_ptr<rtc::DataChannel> fileTransferChannel;
    std::atomic<bool> fileTransferChannelClosed{false};
    auto sendControl = [&](const std::string& payload) {
        std::lock_guard<std::mutex> lock(channelMutex);
        try { if (accessAuthorized && controlChannel && controlChannel->isOpen()) controlChannel->send(payload); }
        catch (const std::exception& error) { std::osyncstream(std::cerr) << "LOG: control send failed: " << error.what() << "\n"; }
    };
    std::mutex fileSendMutex;
    const auto sendFileChunk = [&](const std::string& payload) {
        // Prefer a separate SCTP stream so a large file cannot sit ahead of
        // mouse/key messages on the ordered control channel. Older/CLI peers
        // without the file channel retain the existing control-channel path.
        std::lock_guard sendLock(fileSendMutex);
        for (;;) {
            if (!running || !accessAuthorized) return false;
            if (filePipeConfigured && !hostRole && fileTransferChannelClosed.load()) return false;
            std::shared_ptr<rtc::DataChannel> channel;
            {
                std::lock_guard<std::mutex> lock(channelMutex);
                if (filePipeConfigured && !hostRole) {
                    // The managed controller created this stream before SDP
                    // negotiation. Wait for it rather than falling back to
                    // control and making pointer/key traffic wait behind data.
                    channel = fileTransferChannel;
                } else if (fileTransferChannel && fileTransferChannel->isOpen()) {
                    channel = fileTransferChannel;
                } else {
                    channel = controlChannel;
                }
            }
            if (!channel) {
                std::this_thread::sleep_for(5ms);
                continue;
            }
            if (!channel->isOpen()) {
                if (channel->isClosed()) return false;
                std::this_thread::sleep_for(5ms);
                continue;
            }
            // Keep only a short file burst in flight. The file channel can
            // refill independently while control input stays immediately
            // writable; the 512 KiB cap also limits legacy-control fallback.
            if (channel->bufferedAmount() <= 512 * 1024) {
                try { if (channel->send(payload)) return true; }
                catch (const std::exception& error) { std::osyncstream(std::cerr) << "LOG: file send failed: " << error.what() << "\n"; return false; }
            }
            std::this_thread::sleep_for(5ms);
        }
    };
    // If decoding falls behind, dependent H.264 frames must be skipped until
    // the next IDR. Ask the sender for one, rate-limited to avoid keyframe storms.
    std::atomic<int64_t> lastRemoteKeyframeRequestMs{0};
    std::atomic<int64_t> lastHostKeyframeRequestMs{0};
    const auto monotonicMilliseconds = [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    const auto requestRemoteKeyframe = [&] {
        if (hostRole || !accessAuthorized) return;
        const auto now = monotonicMilliseconds();
        auto previous = lastRemoteKeyframeRequestMs.load();
        while (now - previous >= 250) {
            if (lastRemoteKeyframeRequestMs.compare_exchange_weak(previous, now)) {
                sendControl(R"({"type":"keyframe_request"})");
                return;
            }
        }
    };
    auto videoConfigMessage = [&] {
        const auto current = currentVideoConfig();
        return json{{"type","video_config"},{"codec","H264"},{"width",current.width},
                    {"height",current.height},{"fps",current.fps},
                    {"bitrate_bps",current.bitrateBps},{"encoder",capture->EncoderName()}}.dump();
    };
    auto ensureCaptureStarted = [&] {
        if (!accessAuthorized || !shareDesktop || !controlReady || !videoReady || captureAttempted) return;
        std::lock_guard lock(captureMutex);
        if (!accessAuthorized || !shareDesktop || !controlReady || !videoReady || captureAttempted) return;
        captureAttempted = true;
        sendControl(videoConfigMessage());
        const auto current = currentVideoConfig();
        std::string error;
        const bool started = capture->Start(current, encodedFrameCallback, &error);
        if (!started) {
            captureAttempted = false;
            std::osyncstream(std::cerr) << "LOG: desktop capture/encoder unavailable: " << error << "\n";
        } else {
            capture->SetFrameRateLimit(effectiveFrameRateLimit.load());
            std::osyncstream(std::cout) << "LOG: desktop capture started at requested " << current.width << "x"
                      << current.height << "@" << current.fps
                      << " using " << capture->EncoderName() << "\n";
        }
    };
    const auto boundedVideoValue = [](const json& message, const char* key,
                                      uint32_t minimum, uint32_t maximum) -> std::optional<uint32_t> {
        const auto it = message.find(key);
        if (it == message.end() || !it->is_number_integer()) return std::nullopt;
        if (it->is_number_unsigned()) {
            const auto value = it->get<uint64_t>();
            if (value < minimum || value > maximum) return std::nullopt;
            return static_cast<uint32_t>(value);
        }
        const auto value = it->get<int64_t>();
        if (value < minimum || value > maximum) return std::nullopt;
        return static_cast<uint32_t>(value);
    };
    auto applyDisplayResolution = [&](const json& message) {
        if (!hostRole || !shareDesktop || !accessAuthorized) return;
        const auto width = boundedVideoValue(message, "width", 640, 2560);
        const auto height = boundedVideoValue(message, "height", 360, 1600);
        const auto fps = boundedVideoValue(message, "fps", 1, 120);
        const auto bitrate = boundedVideoValue(message, "bitrate_bps", 100'000, 40'000'000);
        if (!width || !height || !fps || !bitrate || (*width & 1U) || (*height & 1U)) {
            std::osyncstream(std::cerr) << "LOG: invalid remote display resolution request\n";
            return;
        }
        remote::media::VideoConfig next = currentVideoConfig();
        next.width = *width;
        next.height = *height;
        next.fps = *fps;
        next.bitrateBps = *bitrate;
        {
            std::lock_guard lock(captureMutex);
            if (!running || !accessAuthorized) return;
            if (capture->running()) capture->Stop();
            {
                std::lock_guard configLock(videoConfigMutex);
                videoConfig = next;
            }
            captureAttempted = false;
            // Reopen the remote decoder before the new encoder begins emitting
            // frames, then restart capture/encoding with the requested mode.
            sendControl(videoConfigMessage());
        }
        ensureCaptureStarted();
        if (capture->running()) capture->RequestKeyframe();
        std::osyncstream(std::cout) << "LOG: remote capture resolution applied "
                    << next.width << "x" << next.height << "@" << next.fps << "\n";
    };
    auto sendWs = [&](const std::string& payload) {
        std::lock_guard<std::mutex> lock(wsSendMutex);
        try { if (running && ws->isOpen()) ws->send(payload); }
        catch (const std::exception& error) { std::osyncstream(std::cerr) << "LOG: signaling send failed: " << error.what() << "\n"; }
    };
    struct IncomingFile {
        std::string id;
        std::string name;
        std::filesystem::path path;
        std::ofstream stream;
        uint64_t expected = 0;
        uint64_t received = 0;
        std::chrono::steady_clock::time_point lastProgressAt{};
    };
    std::mutex fileMutex;
    std::unordered_map<std::string, std::shared_ptr<IncomingFile>> incomingFiles;
    const auto emitFileEvent = [&](const json& event) {
        std::osyncstream(std::cout) << event.dump() << std::endl;
    };

    auto receiveFileChunk = [&](const json& message) {
        if (!hostRole || !accessAuthorized) return;
        const auto id = message.value("id", std::string{});
        const auto encoded = message.value("data", std::string{});
        if (encoded.size() > 256 * 1024) return;
        auto bytes = b64Decode(encoded);
        if (bytes.empty() && !encoded.empty()) return;
        std::shared_ptr<IncomingFile> file;
        bool completed = false;
        bool writeFailed = false;
        bool reportProgress = false;
        uint64_t received = 0;
        uint64_t expected = 0;
        std::filesystem::path path;
        {
            std::lock_guard lock(fileMutex);
            auto it = incomingFiles.find(id);
            if (it == incomingFiles.end()) return;
            file = it->second;
            if (!file || file->received + bytes.size() > file->expected) return;
            file->stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            if (!file->stream) {
                writeFailed = true;
                std::error_code ec;
                file->stream.close();
                path = file->path;
                incomingFiles.erase(it);
                std::filesystem::remove(path, ec);
            } else {
                file->received += bytes.size();
                received = file->received;
                expected = file->expected;
                path = file->path;
                const auto now = std::chrono::steady_clock::now();
                if (file->lastProgressAt.time_since_epoch().count() == 0 ||
                    now - file->lastProgressAt >= 200ms || file->received == file->expected) {
                    file->lastProgressAt = now;
                    reportProgress = true;
                }
                if (file->received == file->expected) {
                    file->stream.close();
                    incomingFiles.erase(it);
                    completed = true;
                }
            }
        }
        if (!file) return;
        if (writeFailed) {
            const auto event = json{{"type","file_error"},{"id",id},{"error","write_failed"}};
            sendControl(event.dump());
            emitFileEvent(event);
            return;
        }
        if (reportProgress) {
            const auto event = json{{"type","file_progress"},{"id",id},{"received",received},{"size",expected}};
            sendControl(event.dump());
            emitFileEvent(event);
        }
        if (completed) {
            sendControl(json{{"type","file_complete"},{"id",id}}.dump());
            emitFileEvent(json{{"type","file_complete"},{"id",id},{"path",utf8Path(path)},{"size",received}});
        }
    };

    auto wireChannel = [&](const std::shared_ptr<rtc::DataChannel>& channel) {
        const bool isFileTransfer = channel->label() == "file-transfer";
        {
            std::lock_guard<std::mutex> lock(channelMutex);
            if (isFileTransfer) {
                fileTransferChannel = channel;
                fileTransferChannelClosed = false;
            }
            else controlChannel = channel;
        }
        channel->onOpen([&, channel] {
            if (!accessAuthorized) { channel->close(); return; }
            if (channel->label() == "file-transfer") {
                std::osyncstream(std::cout) << "LOG: secure WebRTC file-transfer channel open\n";
                return;
            }
            // A reopened control channel means the session transport recovered;
            // do not let a stale close timer tear down an otherwise live peer.
            peerDisconnectedAtMs = 0;
            controlReady = true;
            std::osyncstream(std::cout) << "LOG: secure WebRTC control channel open\n";
            sendControl("remote-control-ready");
        });
        channel->onClosed([&] {
            if (channel->label() == "file-transfer") {
                std::lock_guard<std::mutex> lock(channelMutex);
                if (fileTransferChannel == channel) {
                    fileTransferChannel.reset();
                    fileTransferChannelClosed = true;
                }
                std::osyncstream(std::cerr) << "LOG: file-transfer data channel closed\n";
                return;
            }
            controlReady = false;
            inputController.releaseAll();
            if (accessAuthorized) {
                peerDisconnectedAtMs = monotonicMilliseconds();
                std::osyncstream(std::cerr) << "LOG: control data channel closed; awaiting recovery\n";
            }
        });
        channel->onMessage([&, channel](auto data) {
            try {
            if (!accessAuthorized || !std::holds_alternative<std::string>(data)) return;
            const auto text = std::get<std::string>(data);
            auto message = json::parse(text, nullptr, false);
            if (!message.is_object()) return;
            const auto kind = message.value("type", "");
            if (channel->label() == "file-transfer") {
                if (kind == "file_chunk") receiveFileChunk(message);
                return; // Keep events and input on the control stream.
            }
            if (kind == "latency_ping") {
                sendControl(json{{"type","latency_pong"},{"sent_ms",message.value("sent_ms", int64_t{0})}}.dump());
            } else if (kind == "latency_pong") {
                const auto sent = message.value("sent_ms", int64_t{0});
                const auto now = monotonicMilliseconds();
                auto expected = sent;
                if (sent > 0 && now >= sent && now - sent < 5'000 &&
                    outstandingPingMs.compare_exchange_strong(expected, 0))
                    controlRttMs = now - sent;
            } else if (kind == "input") {
                inputController.apply(message);
            } else if (kind == "receiver_feedback") {
                const auto fps = boundedVideoValue(message, "fps_limit", 1, 240);
                if (hostRole && shareDesktop && fps && accessAuthorized) {
                    const auto limited = std::min(*fps, currentVideoConfig().fps);
                    effectiveFrameRateLimit = limited;
                    capture->SetFrameRateLimit(limited);
                }
            } else if (kind == "display_resolution") {
                applyDisplayResolution(message);
            } else if (kind == "keyframe_request") {
                if (hostRole && shareDesktop && accessAuthorized && capture->running()) {
                    const auto now = monotonicMilliseconds();
                    auto previous = lastHostKeyframeRequestMs.load();
                    while (now - previous >= 250) {
                        if (lastHostKeyframeRequestMs.compare_exchange_weak(previous, now)) {
                            capture->RequestKeyframe();
                            break;
                        }
                    }
                }
            } else if (kind == "encoder_status") {
                if (!hostRole) {
                    std::lock_guard lock(remoteEncoderMutex);
                    remoteEncoderName = message.value("encoder", std::string{"unknown"}).substr(0, 512);
                    remoteEncoderFallback = message.value("encoder_fallback", std::string{}).substr(0, 2048);
                    if (const auto fps = boundedVideoValue(message, "effective_fps_limit", 1, 240)) effectiveFrameRateLimit = *fps;
                }
            } else if (kind == "file_offer") {
                // Save under the original file name on the controlled user's
                // Desktop; never prefix it with a transfer ID or overwrite an
                // existing Desktop file.
                if (!hostRole || !accessAuthorized) return;
                const auto id = message.value("id", std::string{});
                const auto name = safeFileName(message.value("name", std::string{}));
                const auto size = message.value("size", uint64_t{0});
                if (id.empty() || id.size() > 96 || id.find_first_not_of("0123456789abcdefABCDEF-_") != std::string::npos ||
                    size > 4ull * 1024 * 1024 * 1024) return;
                if (!name) {
                    const auto event = json{{"type","file_error"},{"id",id},{"error","invalid_filename"}};
                    sendControl(event.dump()); emitFileEvent(event); return;
                }
                auto file = std::make_shared<IncomingFile>();
                file->id = id; file->name = *name; file->expected = size;
                std::error_code ec;
                const auto base = desktopDirectory();
                std::filesystem::create_directories(base, ec);
                if (ec) {
                    const auto event = json{{"type","file_error"},{"id",id},{"error","desktop_unavailable"}};
                    sendControl(event.dump()); emitFileEvent(event); return;
                }
                file->path = base / std::filesystem::u8path(file->name);
                if (std::filesystem::exists(file->path, ec) && !ec) {
                    const auto event = json{{"type","file_error"},{"id",id},{"error","file_already_exists"}};
                    sendControl(event.dump()); emitFileEvent(event); return;
                }
                if (ec) {
                    const auto event = json{{"type","file_error"},{"id",id},{"error","desktop_unavailable"}};
                    sendControl(event.dump()); emitFileEvent(event); return;
                }
                file->stream.open(file->path, std::ios::binary | std::ios::trunc);
                if (!file->stream) {
                    const auto event = json{{"type","file_error"},{"id",id},{"error","open_failed"}};
                    sendControl(event.dump()); emitFileEvent(event); return;
                }
                { std::lock_guard lock(fileMutex); incomingFiles[id] = file; }
                sendControl(json{{"type","file_accept"},{"id",id}}.dump());
                emitFileEvent(json{{"type","file_offer"},{"id",id},{"name",file->name},{"size",size},{"path",utf8Path(file->path)}});
                if (size == 0) {
                    {
                        std::lock_guard lock(fileMutex);
                        file->stream.close();
                        incomingFiles.erase(id);
                    }
                    sendControl(json{{"type","file_complete"},{"id",id}}.dump());
                    emitFileEvent(json{{"type","file_complete"},{"id",id},{"path",file->path.string()},{"size",0}});
                }
            } else if (kind == "file_chunk") {
                // Compatibility path for older or CLI clients which only
                // provide stdin and the original control DataChannel.
                std::shared_ptr<rtc::DataChannel> fileChannel;
                { std::lock_guard<std::mutex> lock(channelMutex); fileChannel = fileTransferChannel; }
                if (!filePipeConfigured || !fileChannel || !fileChannel->isOpen()) receiveFileChunk(message);
            } else if (kind == "file_cancel") {
                const auto id = message.value("id", std::string{});
                {
                    std::lock_guard lock(fileMutex);
                    auto it = incomingFiles.find(id);
                    if (it != incomingFiles.end()) {
                        auto file = it->second;
                        incomingFiles.erase(it);
                        if (file) {
                            file->stream.close();
                            std::error_code ec;
                            std::filesystem::remove(file->path, ec);
                        }
                    }
                }
            } else if (kind == "file_accept" || kind == "file_progress" ||
                       kind == "file_complete" || kind == "file_error") {
                // Surface transfer state to the WinUI controller.
                emitFileEvent(message);
            } else if (kind == "video_config") {
                remote::media::VideoConfig remoteConfig;
                remoteConfig.width = message.value("width", 0U);
                remoteConfig.height = message.value("height", 0U);
                remoteConfig.fps = message.value("fps", 0U);
                remoteConfig.bitrateBps = message.value("bitrate_bps", 0U);
                if (remoteConfig.width < 16 || remoteConfig.height < 16 || remoteConfig.fps < 1 ||
                    remoteConfig.width > 7680 || remoteConfig.height > 4320 || (remoteConfig.width & 1U) ||
                    (remoteConfig.height & 1U) || remoteConfig.fps > 240) return;
                std::lock_guard<std::mutex> lock(decoderMutex);
                decoderReady = false;
                ++decoderGeneration;
                remoteRequestedFps = remoteConfig.fps;
                decodeAverageUs = 0;
                {
                    std::lock_guard<std::mutex> queueLock(decodeQueueMutex);
                    videoDrops += decodeQueue.size();
                    decodeQueue.clear();
                }
                decoder->Close();
                std::string error;
                if (!decoder->Open(remoteConfig, decodedFrame, &error))
                    std::osyncstream(std::cerr) << "LOG: remote video decoder setup failed: " << error << "\n";
                else {
                    {
                        std::lock_guard queueLock(decodeQueueMutex);
                        needsKeyframe = true;
                        decoderReady = true;
                    }
                    channel->send(json{{"type","keyframe_request"}}.dump());
                    std::osyncstream(std::cout) << "LOG: H.264 decoder ready for " << remoteConfig.width << "x" << remoteConfig.height << "@" << remoteConfig.fps << "\n";
                }
            } else if (kind == "keyframe_request") {
                capture->RequestKeyframe();
            }
            } catch (const std::exception& error) {
                std::osyncstream(std::cerr) << "LOG: invalid control message: " << error.what() << "\n";
            }
        });
        channel->setBufferedAmountLowThreshold(512 * 1024);
    };

    ws->onOpen([&] {
        sendWs(json{{"type","register"},{"device_id",deviceId},{"peer_id",requestedPeer},{"token",token},{"name",deviceId}}.dump());
        std::osyncstream(std::cout) << "LOG: signaling socket connected\n";
    });
    ws->onError([&](std::string error) {
        std::osyncstream(std::cerr) << "LOG: websocket error: " << error << "\n";
        revokeAccess();
    });
    ws->onClosed([&] { revokeAccess(); });
    ws->onMessage([&](auto data) {
        try {
        if (!std::holds_alternative<std::string>(data)) return;
        json msg = json::parse(std::get<std::string>(data), nullptr, false);
        if (!msg.is_object()) return;
        const auto type = msg.value("type", "");
        if (type == "registered") {
            if (msg.value("access_protocol", 0) != 1) {
                std::osyncstream(std::cerr) << "LOG: server does not support device password authentication; update server\n";
                accessFailure("registration_error", "protocol_unsupported");
                running = false;
                return;
            }
            registered = true;
            accessState("online", "", requestedPeer.empty() ? "host" : "controller");
            if (!requestedPeer.empty()) {
                { std::lock_guard<std::mutex> lock(accessMutex); challengeTime = std::chrono::steady_clock::now(); }
                accessState("authenticating", requestedPeer, "controller");
                sendWs(json{{"type","auth_request"},{"to",requestedPeer}}.dump());
            }
            return;
        }
        const auto sender = msg.value("from", "");
        if ((type == "peer_disconnected" && accessAuthorized && msg.value("peer_id", "") == currentPeer()) ||
            (type == "session_disconnect" && accessAuthorized && sender == currentPeer())) {
            revokeAccess(); return;
        }
        if (type == "error") {
            // Only expose protocol-defined codes, never arbitrary server text.
            const auto rawError = msg.value("error", std::string{});
            static constexpr const char* knownErrors[] = {
                "registration_failed", "device_id_in_use_or_capacity",
                "peer_busy", "server_busy", "authentication_busy", "authentication_rate_limited",
                "invalid_target", "invalid_nonce", "authentication_not_pending",
                "challenge_already_issued", "invalid_proof", "invalid_authentication_state",
                "authentication_required", "unsupported_message"
            };
            std::string error = "signaling_rejected";
            for (const auto* known : knownErrors) if (rawError == known) { error = known; break; }
            accessFailure(registered ? "denied" : "registration_error", error);
            std::osyncstream(std::cerr) << "LOG: signaling request rejected: " << error << "\n";
            if (!registered) running = false;
            return;
        }
        if (type == "auth_request") {
            if (sender.empty() || sender == deviceId || sender.size() > 128 || sender.find_first_of("\r\n") != std::string::npos) return;
            std::string challenge;
            const auto now = std::chrono::steady_clock::now();
            {
                std::lock_guard<std::mutex> lock(accessMutex);
                if (!requestedPeer.empty() || localPassword.empty() || accessAuthorized) return;
                if (now - attemptWindow > 60s) { attemptWindow = now; authAttempts = 0; }
                if (authAttempts >= 5) return;
                // Keep an unexpired challenge bound to one requester.
                if (!pendingNonce.empty() && now - challengeTime <= 30s) return;
                ++authAttempts;
                pendingPeer = sender; pendingNonce = remote::access::nonce(); challengeTime = now;
                challenge = pendingNonce;
            }
            accessState("authenticating", sender, "host");
            sendWs(json{{"type","auth_challenge"},{"to",sender},{"nonce",challenge}}.dump());
            return;
        }
        if (type == "auth_challenge") {
            const auto challenge = msg.value("nonce", "");
            if (requestedPeer.empty() || sender != requestedPeer || !remote::access::validHex(challenge) || accessAuthorized) return;
            { std::lock_guard<std::mutex> lock(accessMutex); controllerNonce = challenge; challengeTime = std::chrono::steady_clock::now(); }
            const auto proof = remote::access::proof(peerPassword, deviceId, requestedPeer, challenge);
            sendWs(json{{"type","auth_proof"},{"to",sender},{"nonce",challenge},{"proof",proof}}.dump());
            return;
        }
        if (type == "auth_proof") {
            const auto challenge = msg.value("nonce", "");
            const auto supplied = msg.value("proof", "");
            bool accepted = false;
            {
                std::lock_guard<std::mutex> lock(accessMutex);
                if (pendingPeer != sender || pendingNonce.empty() || challenge != pendingNonce || accessAuthorized) return;
                // Consume before verifying; a proof can never be replayed.
                pendingNonce.clear(); pendingPeer.clear();
                if (std::chrono::steady_clock::now() - challengeTime <= 30s)
                    accepted = remote::access::verify(remote::access::proof(localPassword, sender, deviceId, challenge), supplied);
                if (accepted) { activePeer = sender; accessAuthorized = true; }
            }
            sendWs(json{{"type",accepted ? "auth_authorized" : "auth_rejected"},{"to",sender},{"nonce",challenge},
                        {"error",accepted ? "" : "bad_password"}}.dump());
            accessState(accepted ? "authorized" : "denied", sender, "host");
            return;
        }
        if (type == "auth_authorized") {
            const auto challenge = msg.value("nonce", "");
            {
                std::lock_guard<std::mutex> lock(accessMutex);
                if (sender != requestedPeer || requestedPeer.empty() || controllerNonce.empty() || challenge != controllerNonce ||
                    std::chrono::steady_clock::now() - challengeTime > 30s || accessAuthorized) return;
                controllerNonce.clear(); activePeer = sender; accessAuthorized = true;
            }
            accessState("authorized", sender, "controller");
            if (!offerSent.exchange(true)) {
                wireChannel(pc->createDataChannel("control"));
                if (filePipeConfigured)
                    wireChannel(pc->createDataChannel("file-transfer"));
                pc->setLocalDescription(rtc::Description::Type::Offer);
                std::osyncstream(std::cout) << "LOG: device password accepted; ICE negotiation started\n";
            }
            return;
        }
        if (type == "auth_rejected") {
            if (sender == requestedPeer && !requestedPeer.empty()) {
                std::lock_guard<std::mutex> lock(accessMutex);
                if (msg.value("nonce", "") == controllerNonce) {
                    controllerNonce.clear();
                    accessState("denied", sender, "controller");
                    running = false;
                }
            }
            return;
        }
        if (type == "peer_online") return;
        if (type == "peer_unavailable") { accessState("denied", requestedPeer, "controller"); std::osyncstream(std::cerr) << "LOG: peer unavailable\n"; return; }
        if (!accessAuthorized || sender != currentPeer()) return;
        if (type == "offer") {
            try {
                pc->setRemoteDescription(rtc::Description(msg.at("sdp").get<std::string>(), rtc::Description::Type::Offer));
                pc->setLocalDescription(rtc::Description::Type::Answer);
                std::osyncstream(std::cout) << "LOG: received offer; answer and ICE gathering started\n";
            } catch (const std::exception& error) {
                std::osyncstream(std::cerr) << "LOG: failed to answer offer: " << error.what() << "\n";
            }
        } else if (type == "answer") {
            pc->setRemoteDescription(rtc::Description(msg.at("sdp").get<std::string>(), rtc::Description::Type::Answer));
        } else if (type == "candidate") {
            pc->addRemoteCandidate(rtc::Candidate(msg.at("candidate").get<std::string>(), msg.value("mid", "0")));
        }
        } catch (const std::exception& error) {
            std::osyncstream(std::cerr) << "LOG: invalid signaling message: " << error.what() << "\n";
        }
    });

    pc->onStateChange([&](rtc::PeerConnection::State state) {
        peerConnected = state == rtc::PeerConnection::State::Connected;
        if (state == rtc::PeerConnection::State::Connected) {
            peerDisconnectedAtMs = 0;
        } else {
            inputController.releaseAll();
        }
        if (state == rtc::PeerConnection::State::Disconnected) {
            peerDisconnectedAtMs = monotonicMilliseconds();
            std::osyncstream(std::cerr) << "LOG: peer transport disconnected; waiting briefly for recovery\n";
        } else if (state == rtc::PeerConnection::State::Failed || state == rtc::PeerConnection::State::Closed) {
            revokeAccess();
        }
        std::osyncstream(std::cout) << "LOG: peer connection state=" << static_cast<int>(state) << "\n";
    });
    pc->onLocalDescription([&](rtc::Description description) {
        if (accessAuthorized) sendWs(json{{"type",description.typeString()},{"to",currentPeer()},{"sdp",std::string(description)}}.dump());
    });
    pc->onLocalCandidate([&](rtc::Candidate candidate) {
        if (accessAuthorized) sendWs(json{{"type","candidate"},{"to",currentPeer()},{"candidate",candidate.candidate()},{"mid",candidate.mid()}}.dump());
    });
    pc->onDataChannel([wireChannel](std::shared_ptr<rtc::DataChannel> channel) { wireChannel(channel); });
    videoTrack->onOpen([&] {
        videoReady = true;
    });
    auto wireVideoReceiver = [&, decoder](const std::shared_ptr<rtc::Track>& track) {
        if (track->description().type() != "video") return;
        auto depacketizer = std::make_shared<rtc::H264RtpDepacketizer>(rtc::NalUnit::Separator::StartSequence);
        auto receiver = std::make_shared<rtc::RtcpReceivingSession>();
        if (track == videoTrack) {
            // Incoming handlers run in reverse chain order: inspect RTCP/RTP
            // before replacing RTP packets with Annex-B access units.
            h264Packetizer->addToChain(depacketizer);
            h264Packetizer->addToChain(receiver);
            h264Packetizer->addToChain(std::make_shared<rtc::RtcpNackResponder>());
        } else {
            depacketizer->addToChain(receiver);
            track->setMediaHandler(depacketizer);
        }
        track->onFrame([&, decoder](rtc::binary bytes, rtc::FrameInfo info) {
            const auto generation = decoderGeneration.load();
            if (!accessAuthorized || !decoderReady) return;
            const auto pts = static_cast<int64_t>((static_cast<uint64_t>(info.timestamp) * 1000U) / 9U);
            bool idr = false;
            for (size_t i = 0; i + 4 < bytes.size(); ++i) {
                if (bytes[i] == std::byte{0} && bytes[i+1] == std::byte{0} && bytes[i+2] == std::byte{1}) {
                    idr = idr || ((static_cast<uint8_t>(bytes[i+3]) & 0x1fU) == 5);
                }
            }
            bool requestKeyframe = false;
            bool dropUntilIdr = false;
            {
                std::lock_guard<std::mutex> lock(decodeQueueMutex);
                if (!decoderReady || generation != decoderGeneration.load()) return;
                if (decodeQueue.size() >= maxDecodeQueueFrames ||
                    (!decodeQueue.empty() && std::chrono::steady_clock::now() - decodeQueue.front().received > maxDecodeQueueAge)) {
                    videoDrops += decodeQueue.size();
                    decodeQueue.clear();
                    needsKeyframe = true;
                    requestKeyframe = !idr;
                }
                if (needsKeyframe && !idr) {
                    ++videoDrops;
                    dropUntilIdr = true;
                } else {
                    if (idr) needsKeyframe = false;
                    decodeQueue.push_back({std::move(bytes), pts, std::chrono::steady_clock::now(), generation});
                }
            }
            if (requestKeyframe) requestRemoteKeyframe();
            if (dropUntilIdr) return;
            decodeQueueReady.notify_one();
        });
        std::osyncstream(std::cout) << "LOG: remote H.264 RTP video track received\n";
    };
    wireVideoReceiver(videoTrack);
    std::mutex tracksMutex;
    std::vector<std::shared_ptr<rtc::Track>> remoteTracks;
    pc->onTrack([&](std::shared_ptr<rtc::Track> track) {
        if (track != videoTrack) wireVideoReceiver(track);
        std::lock_guard<std::mutex> lock(tracksMutex);
        remoteTracks.push_back(std::move(track));
    });

    int exitCode = 0;
    try {
        ws->open(wsUrl + "?device_id=" + deviceId);
    } catch (const std::exception& error) {
        std::osyncstream(std::cerr) << "LOG: failed to open signaling socket: " << error.what() << "\n";
        running = false;
        exitCode = 1;
    }
    std::jthread decodeThread([&](std::stop_token stop) {
        while (!stop.stop_requested()) {
            VideoAccessUnit unit;
            bool stale = false;
            {
                std::unique_lock lock(decodeQueueMutex);
                if (!decodeQueueReady.wait(lock, stop, [&] { return !decodeQueue.empty(); })) break;
                if (std::chrono::steady_clock::now() - decodeQueue.front().received > maxDecodeQueueAge) {
                    videoDrops += decodeQueue.size();
                    decodeQueue.clear();
                    needsKeyframe = true;
                    stale = true;
                } else {
                    unit = std::move(decodeQueue.front());
                    decodeQueue.pop_front();
                }
            }
            if (stale) { requestRemoteKeyframe(); continue; }
            std::lock_guard<std::mutex> lock(decoderMutex);
            if (!accessAuthorized || !decoderReady || unit.generation != decoderGeneration.load()) continue;
            const auto decodeStart = std::chrono::steady_clock::now();
            decodeQueueUs = std::chrono::duration_cast<std::chrono::microseconds>(decodeStart - unit.received).count();
            std::string error;
            if (!decoder->PushAccessUnit(reinterpret_cast<const uint8_t*>(unit.bytes.data()), unit.bytes.size(), unit.pts, &error)) {
                ++videoDrops;
                needsKeyframe = true;
                requestRemoteKeyframe();
                std::osyncstream(std::cerr) << "LOG: H.264 decode frame failed: " << error << "\n";
            }
            decodeUs = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - decodeStart).count();
            const auto previous = decodeAverageUs.load();
            decodeAverageUs = previous > 0 ? (previous * 7 + decodeUs.load()) / 8 : decodeUs.load();
        }
    });
    std::thread inputThread([&] {
        HANDLE pipe = GetStdHandle(STD_INPUT_HANDLE);
        if (!pipe || pipe == INVALID_HANDLE_VALUE) {
            if (managedClient) revokeAccess();
            return;
        }
        std::string pending;
        while (running) {
            char buffer[4096];
            DWORD read = 0;
            // Wait for bytes, not a 20 ms polling tick. Shutdown cancels this
            // thread's synchronous read before joining it.
            if (!ReadFile(pipe, buffer, sizeof(buffer), &read, nullptr) || !read) break;
            pending.append(buffer, buffer + read);
            if (pending.size() > 64 * 1024) { pending.clear(); continue; }
            size_t newline = 0;
            while ((newline = pending.find('\n')) != std::string::npos) {
                auto line = pending.substr(0, newline);
                pending.erase(0, newline + 1);
                auto event = json::parse(line, nullptr, false);
                if (!event.is_object() || !event.contains("type") || !event["type"].is_string()) continue;
                const auto type = event["type"].get<std::string>();
                if (type == "disconnect") { running = false; break; }
                if (type == "input") {
                    sendControl(event.dump());
                } else if (type == "display_resolution") {
                    const auto width = boundedVideoValue(event, "width", 640, 2560);
                    const auto height = boundedVideoValue(event, "height", 360, 1600);
                    const auto fps = boundedVideoValue(event, "fps", 1, 120);
                    const auto bitrate = boundedVideoValue(event, "bitrate_bps", 100'000, 40'000'000);
                    if (width && height && fps && bitrate && !(*width & 1U) && !(*height & 1U))
                        sendControl(json{{"type","display_resolution"},{"width",*width},
                                         {"height",*height},{"fps",*fps},{"bitrate_bps",*bitrate}}.dump());
                } else if (type == "file_offer" || type == "file_cancel") {
                    // Transfer negotiation and cancellation stay on control.
                    sendControl(event.dump());
                } else if (type == "file_chunk") {
                    // Legacy clients feed chunks through stdin. New WinUI
                    // builds use REMOTE_FILE_PIPE and a separate file stream.
                    const auto payload = event.dump();
                    if (payload.size() <= 256 * 1024) sendFileChunk(payload);
                }
            }
        }
        // The UI owns stdin. Losing that pipe means its owner exited; do not
        // leave an orphan registered forever. Interactive/CLI mode is unchanged.
        if (managedClient && running) {
            std::osyncstream(std::cout) << "LOG: managed client input closed; stopping engine" << std::endl;
            revokeAccess();
        }
    });
    std::thread fileInputThread;
    if (filePipeConfigured) {
        fileInputThread = std::thread([&, pipeName = filePipeName] {
            std::string pipePath = pipeName;
            if (pipePath.rfind(R"(\\.\pipe\)", 0) != 0)
                pipePath = R"(\\.\pipe\)" + pipePath;
            while (running) {
                HANDLE pipe = CreateFileA(pipePath.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                          SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
                if (pipe == INVALID_HANDLE_VALUE) {
                    if (GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeA(pipePath.c_str(), 100);
                    else std::this_thread::sleep_for(50ms);
                    continue;
                }
                std::string pending;
                bool oversizedFrame = false;
                while (running) {
                    char buffer[4096];
                    DWORD read = 0;
                    if (!ReadFile(pipe, buffer, sizeof(buffer), &read, nullptr) || !read) break;
                    pending.append(buffer, buffer + read);
                    if (pending.size() > 256 * 1024) {
                        pending.clear();
                        oversizedFrame = true;
                        continue;
                    }
                    size_t newline = 0;
                    while ((newline = pending.find('\n')) != std::string::npos) {
                        auto line = pending.substr(0, newline);
                        pending.erase(0, newline + 1);
                        if (line.empty() || line.size() > 128 * 1024) continue;
                        auto event = json::parse(line, nullptr, false);
                        if (!event.is_object() || event.value("type", std::string{}) != "file_chunk") continue;
                        const auto payload = event.dump();
                        if (payload.size() <= 256 * 1024 && !sendFileChunk(payload)) {
                            if (running && accessAuthorized) {
                                const auto id = event.value("id", std::string{});
                                emitFileEvent(json{{"type","file_error"},{"id",id},{"error","channel_unavailable"}});
                                std::osyncstream(std::cerr) << "LOG: file pipe chunk could not be sent\n";
                            }
                            break;
                        }
                    }
                }
                CloseHandle(pipe);
                if (running && oversizedFrame)
                    std::osyncstream(std::cerr) << "LOG: discarded oversized file pipe frame\n";
                if (running) std::this_thread::sleep_for(20ms);
            }
        });
    }

    const auto registrationDeadline = std::chrono::steady_clock::now() + 20s;
    while (running && !registered) {
        if (std::chrono::steady_clock::now() >= registrationDeadline) {
            accessFailure("registration_error", "registration_timeout");
            running = false;
            exitCode = 1;
            break;
        }
        std::this_thread::sleep_for(50ms);
    }
    if (registered) std::osyncstream(std::cout) << "LOG: registered; waiting for authenticated session\n";

    uint64_t previousSent = 0, previousReceived = 0, previousEncoded = 0, previousDecoded = 0;
    auto previousSample = std::chrono::steady_clock::now();
    auto nextTelemetry = previousSample + 1s;
    auto nextPing = previousSample;
    while (running) {
        std::this_thread::sleep_for(10ms);
        if (!registered || !running) continue;
        const auto tick = std::chrono::steady_clock::now();
        const auto disconnectedAt = peerDisconnectedAtMs.load();
        if (remote::lifecycle::sessionRecoveryExpired(disconnectedAt, monotonicMilliseconds(),
                                                       peerConnected.load(), controlReady.load())) {
            std::osyncstream(std::cerr) << "LOG: peer/control channel did not recover; restarting managed session\n";
            revokeAccess();
            break;
        }
        if (peerConnected && controlReady) {
            ensureCaptureStarted();
            const auto nowMs = monotonicMilliseconds();
            if (const auto pending = outstandingPingMs.load(); pending > 0 && nowMs - pending >= 5'000) {
                auto expected = pending;
                if (outstandingPingMs.compare_exchange_strong(expected, 0)) controlRttMs = -1;
            }
            if (tick >= nextPing && outstandingPingMs.load() == 0) {
                const auto sent = monotonicMilliseconds();
                outstandingPingMs = sent;
                sendControl(json{{"type","latency_ping"},{"sent_ms",sent}}.dump());
                nextPing = tick + 250ms;
            }
        }
        if (tick < nextTelemetry) continue;
        nextTelemetry = tick + 1s;
        bool authenticationExpired = false;
        {
            std::lock_guard<std::mutex> lock(accessMutex);
            if (!accessAuthorized && (!requestedPeer.empty() || !pendingNonce.empty()) &&
                std::chrono::steady_clock::now() - challengeTime > 30s) {
                controllerNonce.clear(); pendingNonce.clear(); pendingPeer.clear();
                authenticationExpired = true;
            }
        }
        if (authenticationExpired) {
            accessState("denied", requestedPeer, requestedPeer.empty() ? "host" : "controller");
            if (!requestedPeer.empty()) running = false;
        }
        if (peerConnected && controlReady) ensureCaptureStarted();
        else if (capture->running()) {
            std::lock_guard lock(captureMutex);
            capture->Stop(); captureAttempted = false;
        }
        if (needsKeyframe && controlReady) sendControl(json{{"type","keyframe_request"}}.dump());
        rtc::Candidate local, remote;
        const bool hasPair = pc->getSelectedCandidatePair(&local, &remote);
        const auto sent = pc->bytesSent(), received = pc->bytesReceived();
        const auto current = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double>(current - previousSample).count();
        const double txBps = elapsed > 0 ? (static_cast<double>(sent - std::min(sent, previousSent)) * 8.0 / elapsed) : 0.0;
        const double rxBps = elapsed > 0 ? (static_cast<double>(received - std::min(received, previousReceived)) * 8.0 / elapsed) : 0.0;
        const uint64_t encoded = encodedFrames.load(), decoded = decodedFrames.load();
        const double encodeFps = elapsed > 0 ? (encoded - previousEncoded) / elapsed : 0;
        const double decodeFps = elapsed > 0 ? (decoded - previousDecoded) / elapsed : 0;
        previousEncoded = encoded; previousDecoded = decoded;
        previousSent = sent; previousReceived = received; previousSample = current;
        const auto rtt = pc->rtt();
        const auto localType = hasPair ? std::string(candidateType(local.type())) : "unknown";
        const auto remoteType = hasPair ? std::string(candidateType(remote.type())) : "unknown";
        const bool relayed = localType == "relay" || remoteType == "relay";
        const std::string path = !hasPair || !peerConnected ? "waiting" : (relayed ? "relay" : "direct");
        const auto telemetryVideoConfig = currentVideoConfig();
        const auto captureStats = capture->PerformanceStats();
        const auto decodeAverage = decodeAverageUs.load();
        if (!hostRole && decoderReady && decodedFrames.load() > 0 && decodeAverage > 0) {
            // Leave processing headroom instead of repeatedly overflowing an
            // inter-frame decoder and waiting for IDR at an unsustainable FPS.
            // Only pace capture: preserve resolution and the encoder/RTP clock.
            const auto sustainable = static_cast<uint32_t>(std::clamp<int64_t>(900'000 / decodeAverage, 1, 240));
            const auto ceiling = std::min(remoteRequestedFps.load(), sustainable);
            uint32_t limit = 1;
            for (const uint32_t fps : {1U, 5U, 10U, 15U, 24U, 30U, 45U, 60U, 90U, 120U, 144U, 240U})
                if (fps <= ceiling) limit = fps;
            sendControl(json{{"type","receiver_feedback"},{"fps_limit",limit}}.dump());
        }
        size_t decodeDepth = 0;
        { std::lock_guard lock(decodeQueueMutex); decodeDepth = decodeQueue.size(); }
        auto encoderName = capture->EncoderName();
        auto encoderFallback = capture->EncoderFallbackReason();
        if (shareDesktop && accessAuthorized && controlReady)
            sendControl(json{{"type","encoder_status"},{"encoder",encoderName},{"encoder_fallback",encoderFallback},
                             {"effective_fps_limit",effectiveFrameRateLimit.load() ? std::min(effectiveFrameRateLimit.load(), telemetryVideoConfig.fps) : telemetryVideoConfig.fps}}.dump());
        if (!hostRole) {
            std::lock_guard lock(remoteEncoderMutex);
            encoderName = remoteEncoderName;
            encoderFallback = remoteEncoderFallback;
        }
        json telemetry = {
            {"type","telemetry"}, {"device_id",deviceId}, {"path",path},
            {"local_candidate",localType}, {"remote_candidate",remoteType},
            {"rtt_ms",rtt ? json(static_cast<uint32_t>(std::max<int64_t>(0, rtt->count()))) : json(nullptr)},
            {"control_rtt_ms",controlRttMs.load() >= 0 ? json(controlRttMs.load()) : json(nullptr)},
            {"decode_queue_ms",decodeQueueUs.load() / 1000.0},{"decode_ms",decodeUs.load() / 1000.0},
            {"decode_queue_depth",decodeDepth},
            {"capture_convert_ms",captureStats.captureConvertMs},{"encode_submit_ms",captureStats.encodeSubmitMs},
            {"gpu_conversion",captureStats.gpuConversion},
            {"effective_fps_limit",effectiveFrameRateLimit.load() ? effectiveFrameRateLimit.load() : telemetryVideoConfig.fps},
            {"tx_bps",static_cast<uint64_t>(std::max(0.0, txBps))},
            {"rx_bps",static_cast<uint64_t>(std::max(0.0, rxBps))},
            {"jitter_ms",nullptr}, {"loss_percent",nullptr},
            {"target_bitrate_bps",capture->running() ? json(telemetryVideoConfig.bitrateBps) : json(nullptr)},
            {"fec_percent",nullptr}, {"frame_queue_drops",videoDrops.load() + framePipe->droppedFrames()},
            {"encoded_frames",encoded},{"decoded_frames",decoded},{"encode_fps",encodeFps},{"decode_fps",decodeFps},
            {"media_stats_available",static_cast<bool>(videoTrack->isOpen())},
            {"encoder",encoderName},{"encoder_fallback",encoderFallback},{"encoder_mode",telemetryVideoConfig.encoderMode},
            {"capture_running",capture->running()},{"capture_error",capture->LastError()},
            {"requested_width",telemetryVideoConfig.width},{"requested_height",telemetryVideoConfig.height},
            {"requested_fps",telemetryVideoConfig.fps}
        };
        const auto line = telemetry.dump();
        std::osyncstream(std::cout) << line << std::endl;
        sendWs(line);
    }
    running = false;
    accessAuthorized = false;
    accessState("offline", "", requestedPeer.empty() ? "host" : "controller");
    std::osyncstream(std::cout) << "LOG: shutdown stopping capture" << std::endl;
    { std::lock_guard lock(captureMutex); capture->Stop(); }
    std::osyncstream(std::cout) << "LOG: shutdown capture stopped" << std::endl;
    if (inputThread.joinable()) {
        // Repeat cancellation until exit to cover shutdown racing the reader
        // immediately before its blocking ReadFile call.
        const auto handle = static_cast<HANDLE>(inputThread.native_handle());
        while (WaitForSingleObject(handle, 0) == WAIT_TIMEOUT) {
            CancelSynchronousIo(handle);
            WaitForSingleObject(handle, 10);
        }
        inputThread.join();
    }
    if (fileInputThread.joinable()) {
        // The file reader blocks only on its dedicated pipe; cancel it on
        // shutdown without touching the independent control/stdin reader.
        const auto handle = static_cast<HANDLE>(fileInputThread.native_handle());
        while (WaitForSingleObject(handle, 0) == WAIT_TIMEOUT) {
            CancelSynchronousIo(handle);
            WaitForSingleObject(handle, 10);
        }
        fileInputThread.join();
    }
    std::osyncstream(std::cout) << "LOG: shutdown input stopped" << std::endl;
    // Resetting callbacks waits for their active invocation. Do this without
    // holding application mutexes, before destroying their captured state.
    ws->resetCallbacks();
    pc->resetCallbacks();
    videoTrack->resetCallbacks();
    videoTrack->onFrame(nullptr);
    std::vector<std::shared_ptr<rtc::Track>> tracksToClose;
    {
        std::lock_guard<std::mutex> lock(tracksMutex);
        tracksToClose = remoteTracks;
    }
    for (const auto& track : tracksToClose) { track->resetCallbacks(); track->onFrame(nullptr); }
    std::shared_ptr<rtc::DataChannel> channelToClose;
    std::shared_ptr<rtc::DataChannel> fileChannelToClose;
    {
        std::lock_guard<std::mutex> lock(channelMutex);
        channelToClose = controlChannel;
        fileChannelToClose = fileTransferChannel;
    }
    if (channelToClose) channelToClose->resetCallbacks();
    if (fileChannelToClose) fileChannelToClose->resetCallbacks();
    {
        std::lock_guard lock(fileMutex);
        for (auto& [id, file] : incomingFiles) {
            if (file) {
                file->stream.close();
                std::error_code ec;
                std::filesystem::remove(file->path, ec);
            }
        }
        incomingFiles.clear();
    }
    std::osyncstream(std::cout) << "LOG: shutdown callbacks cleared" << std::endl;
    pc->close();
    ws->close();
    std::osyncstream(std::cout) << "LOG: shutdown transports closed" << std::endl;
    decodeThread.request_stop();
    decodeQueueReady.notify_all();
    decodeThread.join();
    decoder->Close();
    framePipe->stop();
    inputController.releaseAll();
    return exitCode;
}
