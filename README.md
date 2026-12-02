# CS 244P IoT Project: Wi-Fi Room Temperature Monitor with Threshold Alerts

One real sensor value travels the whole path and shows up on a dashboard, and the device warns the room when it gets too hot:

```
BMP280 --I2C--> ESP32 --Wi-Fi, HTTP POST (signed by the ATECC608A)--> Python server (SQLite) --> web dashboard
```

| Piece | Where | What it does |
|---|---|---|
| Firmware | `firmware/` | Reads BMP280 temperature (C) and pressure (hPa) every 5 s. At/above the user's threshold: red LED + buzzer (works offline). The ATECC608A signs each reading, which is POSTed, or saved in flash and sent later. OLED shows values, threshold and status. Reconnects on its own; a watchdog reboots it if it hangs. |
| Server | `server/server.py` | Verifies the signature with the device's public key, range-checks, stores in SQLite, serves the API and dashboard. Needs the `cryptography` package. |
| Dashboard | `server/static/index.html` | Live value with LIVE/STALE badge and TOO HOT badge, history charts with the threshold line (5 min to 3 days), alert log (when, how long, peak), recent table, missing-message counter. |
| Simulator | `tools/fake_device.py` | Software stand-in for the ESP32, for testing only. **Do not use it for the check.** |

## Setup (once)

1. Install [PlatformIO](https://platformio.org/) (VS Code extension, or `pip install platformio`) and Python 3.
2. `pip install -r server/requirements.txt`
3. Copy `firmware/include/secrets.h.example` to `firmware/include/secrets.h` and fill in the Wi-Fi name and password, the laptop's IP address (`ipconfig`) in `SERVER_URL`, and a device name. This file is git-ignored; never commit it.
4. The ESP32 and laptop must be on the **same network**, and that network must allow device-to-device traffic. Many campus networks (eduroam, UCI-Wireless) do not. If the board can't reach the laptop, use a phone hotspot or a travel router.
5. Allow inbound TCP on the server port in the laptop firewall (Windows prompts the first time Python listens: allow **Private** networks).

## Run it

Wire the ATECC608A Qwiic breakout to the I2C bus as in Lab 6 (SDA D21, SCL D22, 3V3, GND; address 0x60). It must already be provisioned by staff. The firmware only reads it and asks it to sign. **Never write its configuration or lock it.**

Upload the firmware first, because the server needs the public key the board prints:

```powershell
# Terminal 1: firmware
cd firmware
pio run -t upload
pio device monitor                 # 115200 baud; copy the 128-character public key (or type PUBKEY)
```

```powershell
# Terminal 2: server (PowerShell; use `export` on macOS/Linux)
$env:IOT_DEVICE_PUBKEY = "<the 128 hex characters from the board>"
$env:IOT_DASH_PASSWORD = "<a long password>"              # dashboard login (user: admin)
python server/server.py            # dashboard at http://localhost:8000/ (browser asks for login)
```

Optional environment variables: `IOT_PORT` (default 8000), `IOT_DB` (SQLite path), `IOT_HOST` (default 0.0.0.0), `IOT_DASH_USER` (default `admin`), `IOT_TLS_CERT` / `IOT_TLS_KEY` (serve HTTPS), `IOT_ALLOW_OPEN_DASHBOARD=1` (skip dashboard login; throwaway local demo only).

### Enabling TLS (optional, recommended)

```powershell
# self-signed cert valid for the laptop's IP (replace 192.168.1.50)
openssl req -x509 -newkey rsa:2048 -nodes -keyout server/key.pem -out server/cert.pem -days 365 `
  -subj "/CN=iot-server" -addext "subjectAltName=IP:192.168.1.50"
$env:IOT_TLS_CERT = "server/cert.pem"; $env:IOT_TLS_KEY = "server/key.pem"
```

Then set `SERVER_URL` to `https://192.168.1.50:8000/api/readings` and paste `cert.pem` into `SERVER_CA_CERT` in `secrets.h`. The firmware pins that certificate and never disables verification. Keep `key.pem` out of git (add `*.pem` to `.gitignore`, already done).

## Vertical-slice check: what to show the TA

1. Server running, dashboard open at `http://localhost:8000/`.
2. Board powered. Serial shows `BMP280: found at 0x76` and `ATECC608A: ready` and `POST seq=N T=..C P=..hPa alert=0 -> 200`.
3. Dashboard badge is **LIVE** and temperature and pressure match what the serial log printed.
4. Make the value change physically: cup your hand around the BMP280 or breathe on it. Temperature visibly rises on the dashboard within a few seconds and shows up in the history chart. This shows the number is real and not canned.
5. Be ready to point at each hop: sensor wiring (D21/D22), `publishReading()` in `firmware/src/main.cpp`, the server log line `STORED ...`, and the SQLite row.

Board indicators: **red LED + buzzer = too hot** (at/above the threshold), yellow = problem (Wi-Fi, sensor or POST), green = last POST accepted.

## Threshold alert

- When a reading is at or above the threshold, the red LED turns on, the buzzer beeps once a second, the OLED top bar turns white with `TOO HOT`, and the reading is sent with `"alert":true`. The dashboard shows a red **TOO HOT** badge and logs the episode.
- It clears when the temperature drops below threshold − 0.5 °C (hysteresis, so it does not flicker on and off at the edge).
- The local alert runs before any network work, so it still works with Wi-Fi or the server down.
- **Button 1 (D32)** mutes the buzzer for the current alert. The red LED stays on until the room cools down. The next alert beeps again.
- **Set the threshold** in the Serial Monitor (115200): `THRESH 27.5`. It is saved in NVS and survives reboots and re-uploads. Default 28.0 °C, allowed 0 to 60 °C.
- Other console commands: `HELP`, `STATUS`, `THRESH` (show), `MUTE`. Bad input gets an `ERR` line.

**Alert test (from the proposal):** type `THRESH 15` (below room temperature). Within one reading (5 s) the red LED lights, the buzzer beeps, and the dashboard shows TOO HOT. Press button 1: the beeping stops, the LED stays. Type `THRESH 28` to clear it. Without hardware: `python tools/fake_device.py --threshold 23 --count 40 --interval 1`.

## Signed messages and offline buffering

Every 5 s the board builds one message, and the ATECC608A signs the SHA-256 of those exact bytes (ECDSA P-256). The signature (r then s, 128 hex characters) travels in the `X-Signature` header.

```json
{"device_id":"esp32-roommon-01","boot_id":"9f3a11c2","seq":1042,"ts":"2026-11-17T14:32:00Z","uptime_s":5210,
 "temp_c":27.40,"pressure_hpa":1012.80,"rssi_dbm":-61,"buffered":0,"threshold_c":28.0,"alert":false}
```

- `ts` is the board's NTP time, or `null` before it has been set. `rssi_dbm` is `null` while offline. `buffered` is how many readings were already waiting.
- A reading that cannot be delivered is saved in flash (LittleFS) and sent later, oldest first. Failed sends are retried after 5, 10, 20, 40, then every 60 s.
- The buffer holds 1000 readings, **about 83 minutes at one every 5 s**. In a longer outage the oldest are discarded 50 at a time and show up as a `seq` gap.
- Every offline reading is a flash write. That is fine for outages, but do not leave the board without a server for weeks.
- After a reboot, some already-delivered readings may be re-sent. The server answers 409 and the board drops them.
- Readings taken before the clock was ever set (booted with no network) are filed under their arrival time.
- Wi-Fi retries back off from 10 s to 60 s, losses and reconnects are printed on Serial, and the reset reason is printed at boot.

## Differences from the progress report

| Report | This code |
|---|---|
| Read and send every 60 s, deep sleep between | Every 5 s, no deep sleep, so the 82-hour battery prediction does not apply |
| Signature in a `sig` field, DER style | Raw r+s in the `X-Signature` header |
| Free-tier cloud platform with email alerts | Self-hosted server and dashboard, no email |
| HTTPS for all requests | Supported but optional; the default setup is plain HTTP and TLS is untested on the board |

## Troubleshooting

| Symptom | Likely cause |
|---|---|
| `BMP280: NOT FOUND` | SDA/SCL swapped or loose ground. Run the Lab 1 kit check: the I2C line should list `0x76`. |
| `POST ... -> -1` (negative) | Board can't reach the laptop: wrong IP in `SERVER_URL`, firewall, or network isolates clients. Test `http://<laptop-ip>:8000/healthz` from your phone on the same Wi-Fi. |
| `POST ... -> 401` | `IOT_DEVICE_PUBKEY` on the server is not this board's key. Readings wait in the buffer until it is fixed. |
| `ATECC608A: not found` | Check the Qwiic cable; the I2C scan should list `0x60`. Without the chip nothing is sent or stored. |
| `ATECC608A: NOT PROVISIONED` | Ask a TA. Do not lock it yourself. |
| OLED shows `P:noKey` | The secure element is not ready (see the two rows above). |
| `POST ... -> 409` | Replayed or out-of-order `seq` for this boot (normal if you re-send a captured message). |
| `POST ... -> -2` | `https://` URL but no `SERVER_CA_CERT` in `secrets.h`. |
| `POST ... -> 422` | Reading outside physical range, so likely a bad sensor. |
| Buzzer silent during an alert | Muted with button 1 / `MUTE` (OLED shows `HOT/mute`), or check the buzzer wiring on D27 and GND. |
| Alert never clears | Temperature must drop below threshold − 0.5 °C. Check `STATUS`. |
| Dashboard shows STALE | No reading for over 30 s. Check the board and server log. |
| Pressure far from ~1000 hPa | Fine at altitude; a clone may differ slightly. Values outside 300 to 1100 hPa are rejected. |

## Test without hardware

```powershell
python tools/fake_device.py --new-key                                # once; prints IOT_DEVICE_PUBKEY=...
$env:IOT_DEVICE_PUBKEY = "<that value>"; $env:IOT_DASH_PASSWORD = "demo-dashboard-pw"
python server/server.py                                              # terminal 1
python tools/fake_device.py --count 20 --interval 1                  # terminal 2: expect HTTP 200
python tools/fake_device.py --count 1 --bad-signature                # expect HTTP 401
python tools/fake_device.py --count 2 --interval 0 --replay          # each replay: HTTP 409
```

`wsl bash tools/firmware_sim/run.sh` (or `bash ...` on Linux/macOS) compiles `main.cpp` against a simulated board, chip and flash, then replays its uploads into the real server. It does not prove the real chip or flash behave the same way.

## Security decisions (for the Security Code Review)

Mapped to the course checklist:

| Checklist item | Status | Where |
|---|---|---|
| Default credentials | **Mitigated.** No shared defaults: the signing key is unique to the chip and the dashboard password is per-deployment. The server refuses to start without a valid device public key and a dashboard password. | `get_public_key()`, `check_dashboard_auth_config()` in `server.py` |
| Plaintext traffic | **Mitigated when TLS is enabled** (TLS 1.2+, firmware pins the server cert, no `setInsecure()`). Plain HTTP still works for bring-up and the server prints a warning. | `main()` in `server.py`; `sendMessage()` in `main.cpp` |
| Unauthenticated commands | **Mitigated over the network; console is physical-access only.** The threshold can only be changed over the USB Serial console (`THRESH`), not over the network. The only network write path is the signed `POST /api/readings`. Replays are rejected (per-boot `boot_id` plus strictly increasing `seq`, HTTP 409). Reads need Basic auth. No endpoint sends commands to the device, and the device opens no listening port. | `do_POST`, `_dash_authorized` in `server.py` |
| Physical access | **Partly addressed.** The signing key stays inside the ATECC608A and cannot be read out. Someone holding the board can still dump flash (Wi-Fi password, buffered readings), reflash it, or use the chip to sign false data. Flash encryption and secure boot are not enabled. | `initSecureElement()`, `signMessage()` in `main.cpp` |
| Unsigned updates | **N/A today:** there is no OTA or remote update path; firmware changes need a USB flash. If OTA is added it must verify a signature (secure boot v2) before applying. Library versions are pinned with `^` ranges in `platformio.ini`. | `platformio.ini` |

Other controls:

- **No credentials in the repo.** The Wi-Fi password lives in `firmware/include/secrets.h` (git-ignored); the server reads its dashboard password and the device's public key from environment variables. `secrets.h.example` has placeholders only.
- **Input validation.** Body size limit, JSON schema check, `boot_id` format, physical range limits; SQL uses bound parameters. Dashboard renders server data with `textContent`/numbers only, and responses carry CSP, `nosniff` and `X-Frame-Options`.
- **Constant-time comparison** for the dashboard credentials. The server holds no signing secret.

Known gaps (documented honestly):

- Without TLS, readings are visible on the LAN, and the dashboard password (HTTP Basic) is sent in the clear. Use TLS on anything but a trusted network.
- Replay protection is ordering-based, not time-based: a message can be delayed or dropped by an on-path attacker, but not re-sent. The server database is the replay state (deleting it re-opens a replay window for old boots).
- No rate limiting or lockout on failed auth attempts.
- One device per server: `IOT_DEVICE_PUBKEY` holds a single key. Get it from the Serial Monitor, not over the network.
- Not yet done: email/push alert to the user, deep sleep, current measurements, and the 72-hour reliability run.
- The dashboard draws at most the newest 2000 readings in a window (about 2.8 hours at one every 5 s). Older data is in the database.
- The USB Serial console has no authentication: anyone with the board and a cable can change the threshold.
