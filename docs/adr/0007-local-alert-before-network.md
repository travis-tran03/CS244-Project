# 0007. Local alert decided before any network call, with hysteresis

Status: Accepted.

## Context
The reason to build hardware instead of a phone app is to warn the person in the room even when Wi-Fi or
the server is down. A decision that waits for the network fails exactly when it is needed.

## Decision
Each cycle: read the BMP280, compare to the threshold, drive the red LED, buzzer and OLED, then do the network work.
The alert turns on at or above the threshold and off only below threshold minus 0.5 C (hysteresis), so
it does not chatter at the edge. Button 1 mutes the buzzer for the current alert; the red LED stays on until the room cools.
The reading also carries `alert` and `threshold_c` so the server can log alert episodes.

## Alternatives considered
- **Server decides and sends a command back.** Fails offline and creates a command path (ADR 0005).
- **No hysteresis.** Flickers around the threshold.
- **Alert by phone or email.** Not built; nobody is warned if the room is empty (listed as not done).

## Consequences
- The alert works with Wi-Fi or the server down (verified by test H-09).
- The server's alert log only reflects readings that arrive; an alert during an outage is visible on the
  board but is not recorded centrally.
