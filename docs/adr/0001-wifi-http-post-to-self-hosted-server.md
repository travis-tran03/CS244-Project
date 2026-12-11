# 0001. Wi-Fi HTTP POST to a self-hosted Python server

Status: Accepted. Replaced the hosted cloud platform proposed in the Progress Report.

## Context
The device must send readings over a wireless link to a server and show live and historical values on a
dashboard. The kit offers Wi-Fi, BLE and LoRa. The team should not need to spend money, and the demo and
72 h run happen in one place we control.

## Decision
Use Wi-Fi (2.4 GHz). The ESP32 sends one JSON message per reading with an HTTP POST to
`/api/readings` on a Python server that runs on a laptop. The same server stores the data and serves the dashboard.

## Alternatives considered
- **Hosted cloud/IoT platform (MQTT, a free-tier dashboard).** Planned first. Dropped because the free-tier
  setup, accounts and credentials added work and risk for a one-device project, and we wanted every hop to
  be code we could explain at the checkoff.
- **BLE to a phone.** Short range and needs a phone app running all the time; weaker case for "why not just
  use the phone".
- **LoRa to a gateway.** Useful with no Wi-Fi; we have Wi-Fi at the test location, and the gateway would add a
  second device to build and debug.
- **MQTT broker on the laptop.** Better for many devices, extra moving part for one.

## Consequences
- Simple, fully inspectable path: BMP280 -> ESP32 -> HTTP -> server -> SQLite -> dashboard.
- The laptop is a single point of failure (asleep, off, or on a new IP means lost readings).
- The board and laptop must be on the same network and that network must allow device-to-device traffic.
- Does not scale past a few devices (see the Final Report production readiness review for 100 and 1,000 devices).
