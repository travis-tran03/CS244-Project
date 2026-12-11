# 0003. Replay protection with `boot_id` and `seq`

Status: Accepted.

## Context
A valid signed message can be captured and sent again. The ESP32 has no real-time clock after boot unless
it syncs time, and clock sync would add another dependency.

## Decision
Every signed body carries `boot_id` (8 random hex characters chosen at each boot) and `seq` (a counter that
increases for each reading, starting at 1 after a boot). The server rejects with HTTP 409 any
`(device, boot_id)` whose `seq` is not strictly greater than the highest already stored.
The counter is also how we measure loss: expected readings = sequence numbers issued.

## Alternatives considered
- **Timestamps with a validity window.** Needs a trusted clock on the device.
- **Server-issued nonces.** Needs a round trip before each send; more code and more failure modes.
- **A monotonic counter in flash across reboots.** Survives restarts but wears flash and adds persistent state.

## Consequences
- A captured message cannot be re-sent. A random `boot_id` lets a rebooted board start again at `seq` 1.
- An on-path attacker can still drop or delay messages (ordering, not time, is checked).
- The database is the replay state: deleting it re-opens a replay window for old boots.
- The same counter makes every gap visible in the dashboard and in the 72 h analysis.
