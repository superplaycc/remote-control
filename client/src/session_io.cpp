#include "session_io.hpp"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace remote {

struct FramePipeWriter::Impl {
    struct Frame {
        uint32_t width = 0, height = 0, stride = 0;
        std::vector<uint8_t> bytes;
    };
    std::string name;
    std::atomic<bool> stopping{false};
    std::atomic<uint64_t> drops{0};
    std::mutex mutex;
    std::condition_variable ready;
    Frame pending;
    bool hasFrame = false;
    std::thread worker;

    explicit Impl(std::string pipeName) : name(std::move(pipeName)) {
        if (!name.empty()) {
            if (name.rfind(R"(\\.\pipe\)", 0) != 0) name = R"(\\.\pipe\)" + name;
            worker = std::thread([this] { run(); });
        }
    }

    bool writeAll(HANDLE pipe, const uint8_t* data, size_t size) {
        // A bounded wait also protects shutdown when a connected UI stops reading.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (size && !stopping) {
            OVERLAPPED op{};
            op.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!op.hEvent) return false;
            DWORD written = 0;
            const auto chunk = static_cast<DWORD>(std::min<size_t>(size, 1024 * 1024));
            BOOL ok = WriteFile(pipe, data, chunk, &written, &op);
            if (!ok && GetLastError() == ERROR_IO_PENDING) {
                for (;;) {
                    const DWORD wait = WaitForSingleObject(op.hEvent, 50);
                    if (wait == WAIT_OBJECT_0) {
                        ok = GetOverlappedResult(pipe, &op, &written, FALSE);
                        break;
                    }
                    if (wait != WAIT_TIMEOUT || stopping || std::chrono::steady_clock::now() >= deadline) {
                        CancelIoEx(pipe, &op);
                        // OVERLAPPED memory must remain valid until cancellation completes.
                        GetOverlappedResult(pipe, &op, &written, TRUE);
                        ok = FALSE;
                        break;
                    }
                }
            }
            CloseHandle(op.hEvent);
            if (!ok || !written) return false;
            data += written;
            size -= written;
        }
        return !size;
    }

    void run() {
        HANDLE pipe = INVALID_HANDLE_VALUE;
        while (!stopping) {
            Frame frame;
            {
                std::unique_lock lock(mutex);
                ready.wait(lock, [this] { return stopping || hasFrame; });
                if (stopping) break;
                frame = std::move(pending);
                hasFrame = false;
            }
            if (pipe == INVALID_HANDLE_VALUE) {
                pipe = CreateFileA(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                                   nullptr);
                if (pipe == INVALID_HANDLE_VALUE) {
                    ++drops;
                    std::unique_lock lock(mutex);
                    ready.wait_for(lock, std::chrono::milliseconds(100), [this] { return stopping.load(); });
                    continue;
                }
            }
            const uint32_t header[] = {0x31475242, frame.width, frame.height, frame.stride};
            if (!writeAll(pipe, reinterpret_cast<const uint8_t*>(header), sizeof(header)) ||
                !writeAll(pipe, frame.bytes.data(), frame.bytes.size())) {
                ++drops;
                CloseHandle(pipe);
                pipe = INVALID_HANDLE_VALUE;
            }
        }
        if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    }

    void stop() {
        stopping = true;
        ready.notify_all();
        if (worker.joinable()) worker.join();
    }
};

FramePipeWriter::FramePipeWriter(std::string pipeName) : impl_(std::make_unique<Impl>(std::move(pipeName))) {}
FramePipeWriter::~FramePipeWriter() { stop(); }

bool FramePipeWriter::submit(const uint8_t* bgra, uint32_t width, uint32_t height, uint32_t stride) {
    constexpr uint64_t maxFrameBytes = 128ull * 1024 * 1024;
    const uint64_t bytes = static_cast<uint64_t>(stride) * height;
    if (impl_->name.empty() || impl_->stopping || !bgra || !width || !height || width > 8192 ||
        height > 8192 || stride != width * 4 || bytes > maxFrameBytes) return false;
    return submit(std::vector<uint8_t>(bgra, bgra + static_cast<size_t>(bytes)), width, height, stride);
}

bool FramePipeWriter::submit(std::vector<uint8_t>&& bgra, uint32_t width, uint32_t height, uint32_t stride) {
    constexpr uint64_t maxFrameBytes = 128ull * 1024 * 1024;
    const uint64_t bytes = static_cast<uint64_t>(stride) * height;
    if (impl_->name.empty() || impl_->stopping || !width || !height || width > 8192 ||
        height > 8192 || stride != width * 4 || bytes > maxFrameBytes || bgra.size() != bytes) return false;
    Impl::Frame frame{width, height, stride, std::move(bgra)};
    {
        std::lock_guard lock(impl_->mutex);
        if (impl_->stopping) return false;
        if (impl_->hasFrame) ++impl_->drops;
        impl_->pending = std::move(frame);
        impl_->hasFrame = true;
    }
    impl_->ready.notify_one();
    return true;
}

void FramePipeWriter::stop() { impl_->stop(); }
uint64_t FramePipeWriter::droppedFrames() const noexcept { return impl_->drops; }

struct InputController::Impl {
    const bool enabled;
    std::mutex mutex;
    std::set<WORD> keys;
    std::set<std::string> buttons;
    explicit Impl(bool allow) : enabled(allow) {}
};

namespace {
bool integer(const nlohmann::json& j, const char* key, int min, int max, int& value) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_number_integer()) return false;
    if (it->is_number_unsigned()) {
        const auto number = it->get<uint64_t>();
        if (number > static_cast<uint64_t>(max) || (min > 0 && number < static_cast<uint64_t>(min))) return false;
        value = static_cast<int>(number);
        return true;
    }
    const auto number = it->get<int64_t>();
    if (number < min || number > max) return false;
    value = static_cast<int>(number);
    return true;
}

DWORD mouseButtonFlag(const std::string& button, bool down) {
    if (button == "left") return down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
    if (button == "right") return down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
    if (button == "middle") return down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
    return 0;
}

bool extendedKey(WORD vk) {
    return vk == VK_RCONTROL || vk == VK_RMENU || vk == VK_INSERT || vk == VK_DELETE ||
           vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT ||
           vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN ||
           vk == VK_DIVIDE || vk == VK_NUMLOCK || vk == VK_SNAPSHOT || vk == VK_LWIN || vk == VK_RWIN;
}

INPUT keyInput(WORD vk, bool down) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = vk;
    input.ki.dwFlags = (down ? 0 : KEYEVENTF_KEYUP) | (extendedKey(vk) ? KEYEVENTF_EXTENDEDKEY : 0);
    return input;
}
} // namespace

InputController::InputController(bool enabled) : impl_(std::make_unique<Impl>(enabled)) {}
InputController::~InputController() { releaseAll(); }

bool InputController::apply(const nlohmann::json& event) {
    if (!impl_->enabled || !event.is_object()) return false;
    try {
        if (event.value("type", std::string{}) != "input") return false;
        const auto kind = event.value("kind", std::string{});
        if (kind == "release_all") {
            releaseAll();
            return true;
        }
        std::lock_guard lock(impl_->mutex);
        INPUT input{};
        if (kind == "move") {
            if (!event.contains("x") || !event.contains("y") || !event["x"].is_number() ||
                !event["y"].is_number()) return false;
            const double x = event["x"].get<double>(), y = event["y"].get<double>();
            if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || x > 1 || y < 0 || y > 1) return false;
            input.type = INPUT_MOUSE;
            input.mi.dx = static_cast<LONG>(std::llround(x * 65535));
            input.mi.dy = static_cast<LONG>(std::llround(y * 65535));
            input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
            return SendInput(1, &input, sizeof(input)) == 1;
        }
        if (kind == "wheel") {
            int delta = 0;
            if (!integer(event, "delta", -12000, 12000, delta)) return false;
            input.type = INPUT_MOUSE;
            input.mi.dwFlags = MOUSEEVENTF_WHEEL;
            input.mi.mouseData = static_cast<DWORD>(delta);
            return SendInput(1, &input, sizeof(input)) == 1;
        }
        if (kind != "button" && kind != "key") return false;
        if (!event.contains("down") || !event["down"].is_boolean()) return false;
        const bool down = event["down"].get<bool>();
        if (kind == "button") {
            const auto button = event.value("button", std::string{});
            const auto flag = mouseButtonFlag(button, down);
            if (!flag) return false;
            input.type = INPUT_MOUSE;
            input.mi.dwFlags = flag;
            if (SendInput(1, &input, sizeof(input)) != 1) return false;
            if (down) impl_->buttons.insert(button); else impl_->buttons.erase(button);
            return true;
        }
        int vk = 0;
        // VK_PACKET needs Unicode packet data, which this protocol does not carry.
        if (!integer(event, "vk", 8, 254, vk) || vk == VK_PACKET) return false;
        input = keyInput(static_cast<WORD>(vk), down);
        if (SendInput(1, &input, sizeof(input)) != 1) return false;
        if (down) impl_->keys.insert(static_cast<WORD>(vk)); else impl_->keys.erase(static_cast<WORD>(vk));
        return true;
    } catch (const nlohmann::json::exception&) {
        return false;
    }
}

void InputController::releaseAll() noexcept {
    std::lock_guard lock(impl_->mutex);
    for (auto it = impl_->keys.begin(); it != impl_->keys.end();) {
        auto input = keyInput(*it, false);
        if (SendInput(1, &input, sizeof(input)) == 1) it = impl_->keys.erase(it);
        else ++it; // Retain failed releases so disconnect/cleanup can retry.
    }
    for (auto it = impl_->buttons.begin(); it != impl_->buttons.end();) {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = mouseButtonFlag(*it, false);
        if (SendInput(1, &input, sizeof(input)) == 1) it = impl_->buttons.erase(it);
        else ++it;
    }
}

} // namespace remote
