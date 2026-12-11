# 0006. Always-on 5 s loop; no deep sleep, no offline buffer, no watchdog

Status: Accepted as a known weakness.

## Context
The Progress Report planned a 60 s cycle with deep sleep (predicted 19.5 mA, about 82 h on 1,600 mAh).
The product is a room alert: the person should be warned within seconds, and the local alert must work with
no network.

## Decision
Keep the CPU and Wi-Fi on and sample every 5 s. A failed POST is not retried or stored; the next sample
is sent as normal. No flash buffer for readings taken during outages, and no hardware or task watchdog.

## Alternatives considered
- **Deep sleep with a 60 s cycle.** Much lower power, but a 60 s alert latency and Wi-Fi reconnect on every cycle.
- **Flash ring buffer drained in `seq` order.** Would have delivered most lost readings late. Not built in time.
- **Task watchdog.** A few lines; not enabled, so a hang would not recover on its own.

## Consequences
- Measured average current 100.9 mA (5.2x the prediction). Battery life is about 16 h, not 82 h. It is a mains-powered design as built.
- 72 h run: 97.41% of readings stored; the 1,312 lost readings are gone for good.
- Restarts (two in the run) were recovered by the next boot, but their cause was not logged.
- A hung board stays hung until power-cycled (see the runbook).
