# Device access protocol v1

Server and both clients require an update. Registration uses the embedded AGENT_TOKEN only to enter signaling; it does not authorize desktop/video/input access. Registration may omit peer_id. The server returns registered/access_protocol=1 but sends no peer_online on registration. A duplicate live ID is rejected rather than replacing the original connection.

## Pairing messages

All outgoing messages use type and to. The server replaces from with the authenticated WebSocket device ID, rather than trusting caller input.

1. Controller sends auth_request to the target.
2. Target sends auth_challenge with nonce: 32 cryptographically random bytes encoded as 64 lowercase hexadecimal characters.
3. Controller sends auth_proof with the same nonce and proof: HMAC-SHA256 keyed by the target access password's UTF-8 bytes, encoded as 64 lowercase hex. The HMAC input is UTF-8 with exactly these fields separated by newline and no trailing newline:

       relay-control-auth-v1\n<controller-id>\n<target-id>\n<nonce>

4. Target compares the proof in constant time against its locally computed value. Only a match permits auth_authorized to the controller with the same nonce. Failure sends auth_rejected with nonce and error=bad_password. Passwords are never sent over signaling.
5. The server accepts auth_authorized only from the target after the matching challenge/proof sequence. It forwards the grant, emits peer_online to both endpoints and allows offer/answer/candidate only between this pair. The controller initiates the offer after validating the grant against its local pending challenge.

The server does not know or verify the password/HMAC; it validates direction, phase, nonce, timeout and routing authorization. Both C++ endpoints must enforce their local authentication state and refuse SDP, capture and input before successful verification. Raw server tests with syntactically valid dummy proofs are not password-authentication tests. Engine tests must separately cover wrong password, replay and unauthorized SDP/input.

## Lifetime and limits

Pending handshakes expire after 30 seconds and cannot be replayed after completion. Target-wide requests are limited to 5/minute and at least 2 seconds apart even if the caller rotates IDs. Authorization is one active pair per device; session_disconnect or either WebSocket disconnect revokes it. No password/proof/nonce is placed in application logs by the server. HMAC proof transcripts enable offline password guessing, so generated access passwords must have sufficient entropy rather than a short numeric PIN.

Registration timeout is 10 seconds, live device limit 256, incoming message/frame size 64 KiB, outbound queue 16 messages and per-socket text-message rate 100/s. Shared AGENT_TOKEN holders are not fully trusted: the service still cannot provide persistent ownership of offline six-digit IDs without a separate device-key enrollment system. Target authentication remains enforced locally even if signaling grants are forged.

Local engine environment names: REMOTE_LOCAL_ACCESS_PASSWORD and REMOTE_PEER_ACCESS_PASSWORD. These are separate from REMOTE_AGENT_TOKEN. Do not put access passwords in command-line arguments or logs.

Server checks: cargo test --locked -p relay-control and node scripts/test-access-protocol.mjs against a local test server using REMOTE_TEST_URL/REMOTE_TEST_AGENT_TOKEN in the environment. No production credential values are included in these files.
