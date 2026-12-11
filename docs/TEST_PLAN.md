# Test plan

Three levels, cheapest first. A stranger with only Python 3 can run level 1 in a few seconds; levels 2 and 3
need the hardware.

| Level | Needs | What it proves |
|---|---|---|
| 1. Automated server tests | Python 3.9+ only | Signature, replay, range, size, auth, startup guards, simulator |
| 2. Manual end-to-end (no board) | Python 3.9+, a browser | Dashboard, alert log, history charts |
| 3. Hardware and soak tests | The board, sensor, a network | Sensor, local alert, Wi-Fi recovery, 72 h reliability |

## Level 1: automated (run this first)

From the repository root:

```powershell
python -m unittest discover -s tests -v
```

Expected: `Ran 18 tests ... OK`. The tests start their own server on a free port with a throwaway database
and random secrets; they do not use your environment variables or your real database.
Source: [`tests/test_server.py`](../tests/test_server.py).

| ID | Test (function) | Expected |
|---|---|---|
| T-01 | Valid signed reading | HTTP 200, row appears in `/api/latest` |
| T-02 | Wrong key | 401 |
| T-03 | No `X-Signature` header | 401 |
| T-04 | Same `seq` again, then an older `seq` | 409 both; next higher `seq` is 200 |
| T-05 | New `boot_id` restarts `seq` at 1 | 200 |
| T-06 | Temperature 200 C, pressure 5 hPa | 422 |
| T-07 | Bad `boot_id`, non-boolean `alert`, non-JSON body | 422, 422, 400 |
| T-08 | Body over 2048 bytes | 413 |
| T-09 | `/`, `/api/latest`, `/api/readings` with no login, wrong password, right password | 401, 401, 200 |
| T-10 | `/healthz` with no login | 200 `{"ok": true}`, nothing else |
| T-11 | Response headers | `nosniff`, `X-Frame-Options: DENY`, CSP present |
| T-12 | `alert:true` reading | stored, returned with its threshold |
| T-13 | `POST /api/command`, unknown GET path | 404 (no command path exists) |
| T-14 | Server started with a short key, a placeholder key, no dashboard password, a short password | exits non-zero (4 tests) |
| T-15 | `tools/fake_device.py` against the server | 3 x HTTP 200; `--bad-signature` gives 401 |

## Level 2: manual, no hardware

```powershell
$env:IOT_SHARED_KEY = "a-demo-key-0123456789abcdef"; $env:IOT_DASH_PASSWORD = "demo-dashboard-pw"
python server/server.py                                     # terminal 1
python tools/fake_device.py --count 40 --interval 1 --threshold 23   # terminal 2
```

Open `http://localhost:8000/`, log in as `admin` with the password above.

| ID | Step | Expected |
|---|---|---|
| M-01 | Run the simulator | 40 lines of `HTTP 200`; server prints `STORED fake-01 ...` |
| M-02 | Look at the dashboard | LIVE badge, temperature and pressure tiles, charts with the threshold line |
| M-03 | Threshold 23 C is crossed by the simulated temperature | Red TOO HOT badge; server prints `ALERT START` then `ALERT CLEARED`; episode in the alert log with duration and peak |
| M-04 | Stop the simulator and wait over 30 s | Badge changes to STALE |
| M-05 | `python tools/fake_device.py --count 2 --interval 0 --replay` | each replay is HTTP 409 |
| M-06 | `python tools/fake_device.py --count 1 --bad-signature` | HTTP 401, server prints `REJECTED` |
| M-07 | Open the dashboard in a private window without logging in | Browser asks for a password; cancel gives 401 |
| M-08 | Restart the server, reload the dashboard | History is still there (SQLite) |

## Level 3: hardware tests

Do not use the simulator for the vertical-slice check.

| ID | Step | Expected |
|---|---|---|
| H-01 | Power the board. Watch serial at 115200. | `BMP280: found at 0x76`, then `POST seq=N T=..C P=..hPa -> 200` every 5 s |
| H-02 | Compare the serial reading with the dashboard | Same values, LIVE badge, green LED on |
| H-03 | Cup a hand around the BMP280 or breathe on it | Temperature visibly rises on the dashboard within seconds and appears in the history chart |
| H-04 | Alert: type `THRESH 15` in serial | Within one reading (5 s): red LED, buzzer once a second, OLED white bar `TOO HOT`, dashboard TOO HOT |
| H-05 | Press button 1 during the alert | Buzzer stops, red LED stays on, OLED shows `HOT/mute` |
| H-06 | Type `THRESH 28` | Alert clears; hysteresis means it clears only below threshold minus 0.5 C |
| H-07 | Bad input: `THRESH abc`, `THRESH 99` | `ERR` line, threshold unchanged |
| H-08 | Reboot after `THRESH 25` | Threshold still 25 (saved in NVS); new `boot_id`; `seq` restarts at 1; server accepts it |
| H-09 | Stop the server for 1 minute, restart it | Local alert still works during the outage; yellow LED while down; green and stored readings resume without touching the board; the missed `seq` numbers show as a gap |
| H-10 | Turn off the router or hotspot for 1 minute, turn it on | Board reconnects by itself within about 10 s of the network returning |
| H-11 | Unplug the BMP280 SDA wire | Yellow LED, `BMP280: NOT FOUND` handling; reconnect and it recovers without a reboot |
| H-12 | Flash with the `SHARED_KEY` placeholder | Firmware halts with `FATAL: SHARED_KEY ...` |
| H-13 | Set a different `IOT_SHARED_KEY` on the server | Board shows `POST -> 401`, nothing is stored |
| H-14 | Check git for secrets: `git ls-files firmware/include` and `git grep -n "WIFI_PASS"` | Only `secrets.h.example` is tracked; no real values |

## Soak test: 72 hours unattended

| Item | Value |
|---|---|
| Procedure | Verify the board can reach the server from the final location. Leave it powered with no one touching it for at least 72 consecutive hours. Keep the server running and the laptop awake. Export the database at the end. |
| Pass criteria (service levels) | At least 95% of readings stored per 24 h; longest gap under 15 min; resume after a restart under 30 s. |
| Counting | Expected = sequence numbers issued by the firmware (a number is counted even if the send fails). Received = rows stored. Loss = expected minus received. |
| Result | Dec 1 to Dec 4, 2026: 72 h 0 min 2 s. 49,393 of 50,705 readings stored (97.41%). Longest gap 8 min 5 s. Two restarts, resumed in 6 s and 11 s. |
| Evidence | The 72 h export (every stored reading, with `current_ma`) and gap log are kept outside the repository, not published here. The summary figures above come from them. |
| Not explained | The cause of the 408 gaps and of the two restarts is not in the logs. The serial and server logs would separate Wi-Fi drops from laptop sleep and the 3 s HTTP timeout. Do not claim a cause that the logs do not show. |
| Measured current | Average 100.9 mA against the 19.5 mA prediction, because the firmware never deep-sleeps. |

If you have the export, recompute the delivery figure (header row, then one row per reading; the column `boot_id`
and `seq` give expected counts per boot; run it next to the file):

```powershell
python -c "import csv,collections;r=list(csv.DictReader(open('readings_export_72h.csv')));b=collections.defaultdict(list)
[b[x['boot_id']].append(int(x['seq'])) for x in r]
print(len(r),'rows');[print(k,len(v),'received',max(v)-min(v)+1,'expected') for k,v in b.items()]"
```

## Known gaps in testing

- The firmware has no unit tests; it is checked on hardware (Level 3).
- TLS mode (`IOT_TLS_CERT`/`IOT_TLS_KEY`, pinned cert on the board) is exercised by hand, not by the
  automated suite.
- No load test; the 100 and 1,000 device figures in the Final Report are calculations, not measurements.
- No test for the dashboard's JavaScript beyond viewing it in a browser (M-02 to M-04).
