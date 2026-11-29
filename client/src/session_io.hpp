#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <nlohmann/json_fwd.hpp>

namespace remote {

// Local preview IPC, Windows little endian: four uint32_t fields
// {0x31475242, width, height, stride}, then stride * height BGRA bytes.
// WinUI owns the pipe server. This client reconnects and keeps only the latest
// pending frame; a slow UI must never block the WebRTC decoder.
class FramePipeWriter final {
public:
    explicit FramePipeWriter(std::string pipeName);
    ~FramePipeWriter();
    FramePipeWriter(const FramePipeWriter&) = delete;
    FramePipeWriter& operator=(const FramePipeWriter&) = delete;
    bool submit(const uint8_t* bgra, uint32_t width, uint32_t height, uint32_t stride);
    bool submit(std::vector<uint8_t>&& bgra, uint32_t width, uint32_t height, uint32_t stride);
    void stop();
    uint64_t droppedFrames() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Input messages: {type:"input",kind:"move",x:0..1,y:0..1},
// {type:"input",kind:"button",button:"left"|"right"|"middle",down:bool},
// {type:"input",kind:"key",vk:8..254,down:bool},
// {type:"input",kind:"wheel",delta:-12000..12000}.
// Construct enabled only from the locally selected Allow input session option.
// SendInput is limited to the current interactive desktop and integrity level.
class InputController final {
public:
    explicit InputController(bool enabled);
    ~InputController();
    InputController(const InputController&) = delete;
    InputController& operator=(const InputController&) = delete;
    bool apply(const nlohmann::json& event);
    void releaseAll() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace remote
