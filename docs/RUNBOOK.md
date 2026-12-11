# Runbook

For whoever is on call for the device and server. Setup is in the [README](../README.md); this page is
for operating and fixing it. Design reasons are in [docs/adr/](adr/).

## 1. What "healthy" looks like

| Where | Healthy |
|---|---|
| Board | Green LED on, yellow off. Red + buzzer only when the room is at/above the threshold. OLED shows `normal`, the temperature, `WiFi:ok POST:ok`. |
| Serial (115200) | `POST seq=N T=..C P=..hPa -> 200` about every 5 s. |
| Server console | One `STORED <device> seq=N ...` line per reading. |
| Dashboard | **LIVE** badge (a reading in the last 30 s), missing-message counter not climbing. |

Service levels we measured against (from the 72 h run; see the Final Report):

| Service level | Target |
|---|---|
| Readings stored per 24 h | at least 95% |
| Longest gap in readings | under 15 min |
| Local alert after the threshold is crossed | within one sample (about 5 s), no network needed |
| Resume after a restart | under 30 s |
| Stale device flagged | after 30 s without a reading |

## 2. Start, stop, restart

**Server** (PowerShell; on macOS/Linux use `export`):

```powershell
$env:IOT_SHARED_KEY    = "<same key as SHARED_KEY in firmware/include/secrets.h>"   # 16+ chars, random
$env:IOT_DASH_PASSWORD = "<different password, 10+ chars>"                          # login user: admin
python server/server.py
```

Stop with Ctrl+C. The database (`server/readings.db`, or the path in `IOT_DB`) survives restarts. Keep the
laptop awake and plugged in (Windows: Settings > System > Power > set Sleep to Never). To keep the server
running after you close the terminal, use Task Scheduler (Windows) or a systemd unit (Linux) with the two
environment variables set there.

**Board:** unplug and replug USB. It reconnects to Wi-Fi by itself, picks a new random `boot_id`, restarts
`seq` at 1, and keeps the saved threshold. The server accepts this because replay protection is per boot.

## 3. Symptom table

| Symptom | Check | Action |
|---|---|---|
| Dashboard shows **STALE** | Look at the board: LEDs and OLED. | No LEDs: power or USB cable. Yellow on: go to the rows below. Green on but dashboard stale: refresh, then check the server is running and the laptop is awake. |
| Serial shows `POST ... -> -1` or the OLED shows `WiFi:--` | Router is on and 2.4 GHz. Laptop IP (`ipconfig` or `ip addr`) has not changed. From a phone on the same Wi-Fi open `http://<laptop-ip>:8000/healthz`. | Fix `SERVER_URL` or the Wi-Fi name/password in `secrets.h` and reflash. The board retries every 10 s. If the phone cannot reach the laptop, allow the server port in the firewall (Private networks) or use a hotspot/travel router. |
| `POST ... -> 401` | `SHARED_KEY` in `secrets.h` vs `IOT_SHARED_KEY` on the server. | Make them identical (reflash the board or restart the server). |
| `POST ... -> 409` | Normal if you replayed a captured message. Otherwise the server database was replaced while the board kept running. | Reboot the board to get a new `boot_id`. |
| `POST ... -> 422` | The reading is outside the physical range (temperature -40 to 85 C, pressure 300 to 1100 hPa). | Suspect the sensor: reseat wiring, replace the BMP280. |
| `POST ... -> -2` | `https://` URL but no `SERVER_CA_CERT` in `secrets.h`. | Paste the server certificate into `secrets.h`, or use `http://` for bring-up. |
| `BMP280: NOT FOUND` | SDA GPIO21, SCL GPIO22, 3V3, GND. SDA and SCL swapped? | Reseat wires. The firmware retries on its own. |
| Firmware prints `FATAL: SHARED_KEY ...` | `secrets.h` still has the placeholder or a short key. | Set a real random key. |
| Server exits at start with `Set IOT_SHARED_KEY...` or a password message | Environment variables missing, short or placeholder values. | Set them as in section 2. This is deliberate: there are no default credentials. |
| Alert at boot or wrong threshold | Serial `THRESH` | `THRESH 25` (0 to 60 C, saved across reboots). |
| Alert never clears | Temperature must fall below threshold minus 0.5 C. | Serial `STATUS`; adjust with `THRESH`. |
| Buzzer silent during an alert | OLED says `HOT/mute`? | The alert is muted (button 1 or `MUTE`). Otherwise check buzzer wiring on GPIO27 and GND. |
| Gaps in `seq` on the dashboard | Stored-readings tile; time of the gap. | Match the time against router and laptop logs. Escalate to the team if a gap is over 15 min. |
| Pressure far from 1000 hPa | Altitude, or a clone sensor. | Usually fine. Values outside 300 to 1100 hPa are rejected. |

Serial console commands (115200 baud): `HELP`, `STATUS`, `THRESH` (show), `THRESH <C>`, `MUTE`.

## 4. Routine tasks

**Rotate the shared key** (do this if a board is lost or `secrets.h` leaked):
1. Generate a new key: `python -c "import secrets; print(secrets.token_urlsafe(24))"`.
2. Put it in `firmware/include/secrets.h` as `SHARED_KEY` and reflash the board.
3. Restart the server with the new `IOT_SHARED_KEY`.
Readings sent between steps 2 and 3 get 401 and are lost (there is no offline buffer; see ADR 0006).

**Back up or export data:** the whole history is one SQLite file. With the server stopped (or at any time,
since reads are safe), copy it, or export with `sqlite3 server/readings.db ".mode csv" ".headers on" "SELECT * FROM readings;"`.

**Database growth:** about 16,500 rows a day at one reading per 5 s (roughly 1.6 MB a day, an estimate). Archive
or delete old rows when the file gets large: `DELETE FROM readings WHERE received_at < strftime('%s','now','-30 days');`
then `VACUUM;`. Stop the server first.

**Turn on TLS:** see README "Enabling TLS". Then set `SERVER_URL` to `https://` and paste the certificate into
`secrets.h`.

**Change the alert threshold:** over USB serial only (`THRESH 27.5`). There is no network path to change it, on
purpose (ADR 0005).

## 5. Escalate when

- Longest gap over 15 min, or fewer than 95% of readings stored in a day.
- Any `401` bursts you did not cause (possible forged-signature attempts): check the server console for
  `REJECTED: bad or missing signature` and consider rotating the key.
- The board is physically lost: rotate the key (section 4).
- A hung board (no readings, no LED change, no response to serial `STATUS`): power-cycle it. There is no
  watchdog yet; record the time for the next review.

## 6. Known limits (honest list)

No offline buffer (readings lost during an outage are gone), no watchdog, plain HTTP unless TLS is enabled,
no rate limiting, one shared symmetric key in flash, no phone/email alert, and the server is a single laptop.
See the Final Report's threat model and production readiness review for what changes at 100 and 1,000 devices.
