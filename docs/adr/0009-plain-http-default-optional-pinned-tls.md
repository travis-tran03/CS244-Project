# 0009. Plain HTTP by default, optional TLS with a pinned certificate

Status: Accepted as a known weakness.

## Context
Readings are signed, but a signature does not hide them. The dashboard uses HTTP Basic auth, whose password
is readable on plain HTTP. A certificate for a laptop at a changing LAN IP is awkward to set up for a first run.

## Decision
The server speaks plain HTTP unless `IOT_TLS_CERT` and `IOT_TLS_KEY` are set (TLS 1.2 or newer) and prints a warning
when it is not using TLS. When the firmware uses an `https://` URL it pins the server certificate from
`SERVER_CA_CERT` and refuses to send without one. It never calls `setInsecure()`.

## Alternatives considered
- **TLS required always.** Safest, but a stranger could not get a first reading without making a certificate with the right IP.
- **TLS with certificate verification off.** Rejected: it gives no protection against an on-path attacker.

## Consequences
- On plain HTTP, readings and the dashboard login are visible on the LAN. Use TLS on any network you do not trust.
- With TLS, the certificate must list the laptop's IP as a subjectAltName, and must be re-pinned if the IP or cert changes.
- Turning TLS on by default is the first improvement listed in the Final Report.
