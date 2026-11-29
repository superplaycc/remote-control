#include "peer_lifecycle.hpp"

#include <cstdlib>
#include <iostream>

int main() {
    using remote::lifecycle::sessionRecoveryExpired;
    constexpr int64_t closedAt = 10'000;
    // A data-channel close alone must not kill a still-connected peer.
    if (sessionRecoveryExpired(closedAt, closedAt + 30'000, true, true)) return EXIT_FAILURE;
    // A lost control channel is recoverable for 8 seconds even if ICE stays up.
    if (sessionRecoveryExpired(closedAt, closedAt + 7'999, true, false)) return EXIT_FAILURE;
    if (!sessionRecoveryExpired(closedAt, closedAt + 8'000, true, false)) return EXIT_FAILURE;
    // A recovered channel clears its timestamp in onOpen; stale/future times do not expire.
    if (sessionRecoveryExpired(0, closedAt + 30'000, true, true)) return EXIT_FAILURE;
    if (sessionRecoveryExpired(closedAt + 1, closedAt, false, false)) return EXIT_FAILURE;
    if (!sessionRecoveryExpired(closedAt, closedAt + 8'000, false, true)) return EXIT_FAILURE;
    std::cout << "PASS peer lifecycle: lost control channel/peer gets a grace period; recovered channel remains active\n";
    return EXIT_SUCCESS;
}
