# 0002. HMAC-SHA256 signature on every message

Status: Accepted.

## Context
The course requires no unauthenticated command or write paths. Anyone on the network could otherwise POST
fake readings to the server.

## Decision
The board computes `X-Signature = hex(HMAC-SHA256(SHARED_KEY, raw_body))` with mbedTLS and sends it as a
header. The server recomputes it over the raw bytes it received and compares in constant time
(`hmac.compare_digest`). A missing or wrong signature gets HTTP 401 before the body is parsed.

## Alternatives considered
- **No authentication / a static token in a header.** A token is replayable and visible on plain HTTP; a signature over
  the body is not reusable on a different message.
- **ATECC608A ECDSA signatures.** Better key protection (see ADR 0004); not built in time.
- **mTLS with client certificates.** Heavy for an ESP32 and for a one-device project.

## Consequences
- Forged or altered readings are rejected; tampering on the wire is detected.
- A symmetric key cannot prove which device signed, and anyone who reads the key from flash can forge readings.
- The signature does not hide the content (see ADR 0009) and does not by itself stop replay (see ADR 0003).
