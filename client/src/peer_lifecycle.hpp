#pragma once

#include <cstdint>

namespace remote::lifecycle {

inline constexpr int64_t PeerDisconnectGraceMs = 8'000;

// Recover the managed engine if either the peer transport or its control
// channel stays down for the grace period. A successful DataChannel reopen
// clears the timestamp in onOpen, preventing a stale close event from killing
// a recovered session.
inline constexpr bool sessionRecoveryExpired(int64_t disconnectedAtMs, int64_t nowMs,
                                             bool peerConnected, bool controlChannelOpen) noexcept {
    return (!peerConnected || !controlChannelOpen) && disconnectedAtMs > 0 && nowMs >= disconnectedAtMs &&
           nowMs - disconnectedAtMs >= PeerDisconnectGraceMs;
}

} // namespace remote::lifecycle
