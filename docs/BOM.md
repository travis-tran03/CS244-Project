# Bill of materials

Everything needed to build one device and run the system. Prices are rough US estimates for a one-off
build (not quotes); the team used the course kit, so its out-of-pocket cost was $0.

## A. Device (one unit)

| Ref | Part | Qty | Used for | Connects to | Est. price |
|---|---|---|---|---|---|
| U1 | ESP32 DevKit V1 (ESP32-WROOM-32, Wi-Fi 2.4 GHz) | 1 | MCU, Wi-Fi, HMAC (mbedTLS), flash storage for the threshold | USB for power and flashing | $8 |
| U2 | BMP280 breakout (I2C address 0x76) | 1 | Temperature (C) and pressure (hPa) | SDA GPIO21, SCL GPIO22, 3V3, GND | $2 |
| U3 | SSD1306 OLED 128x64, **SPI** version | 1 | Live values, threshold, status | CS GPIO5, DC GPIO16, RST GPIO17, SCK GPIO18, MOSI GPIO23, 3V3, GND | $4 |
| D1 | LED, red | 1 | Too hot (alert) | GPIO2 via resistor to GND | $0.10 |
| D2 | LED, yellow | 1 | Problem: Wi-Fi, sensor or POST | GPIO4 via resistor to GND | $0.10 |
| D3 | LED, green | 1 | Last POST accepted | GPIO15 via resistor to GND | $0.10 |
| R1-R3 | Resistor, about 220 ohm to 330 ohm | 3 | LED current limit (one per LED) | in series with D1-D3 | $0.05 |
| BZ1 | Passive piezo buzzer | 1 | Audible alert, driven with `tone()` at 2 kHz | GPIO27 and GND | $1 |
| SW1 | Push button | 1 | Mute the buzzer for the current alert | GPIO32 to GND (internal pull-up) | $0.20 |
| - | Breadboard and jumper wires | 1 set | Wiring | | $5 |
| - | USB cable (data-capable, micro-USB for DevKit V1) and 5 V supply | 1 | Power and flashing | | $5 |

Pin numbers come from the constants at the top of `firmware/src/main.cpp`. If you change a pin there, change it here.

Kit parts **not used** by this project: MPU-6050, ATECC608A, LoRa module, servo, potentiometer. The
ATECC608A was planned and not built (see ADR 0004).

## B. Host (server side)

| Item | Requirement | Notes |
|---|---|---|
| Computer | Any laptop or small PC that stays on and awake | Windows, macOS or Linux. A sleeping laptop was the main single point of failure in the 72 h run. |
| Python | 3.9 or newer | Server and tools use the standard library only. Developed and tested on 3.14. |
| Network | 2.4 GHz Wi-Fi router or phone hotspot that lets devices talk to each other | Many campus networks (eduroam, UCI-Wireless) block this. |
| OpenSSL | Optional | Only to make a self-signed certificate for TLS. |

## C. Software and libraries (pinned in `firmware/platformio.ini`)

| Package | Version | Licence | Used for |
|---|---|---|---|
| PlatformIO Core | any recent | Apache-2.0 | Build and flash |
| `espressif32` platform (Arduino core 2.x) | `^6.9.0` | Apache-2.0 | ESP32 toolchain |
| Adafruit BMP280 Library | `^2.6.8` | BSD | Sensor driver |
| Adafruit SSD1306 | `^2.5.13` | BSD | OLED driver |
| Adafruit GFX Library | `^1.11.11` | BSD | Graphics for the OLED |
| Chart rendering | none (drawn by `server/static/index.html`) | - | No CDN or external script is loaded |

The server has **no third-party Python dependencies**.

## D. Optional measurement gear (used for the 72 h run)

| Item | Used for |
|---|---|
| USB inline power meter or current logger | The `current_ma` column of the 72 h export (not in the repo). The report leaves the exact instrument for the team to state. |

## E. Cost at volume (estimate, from the Final Report)

About $14 per unit at 1,000 units (range $12 to $18): ESP32 module about $3, BMP280 about $1.50, USB supply
about $2, PCB and assembly about $4, enclosure about $2, LEDs, buzzer and button about $1, OLED (optional)
about $2. Hosting 1,000 devices on one small VM is roughly $20 to $40 per month. These are estimates from
typical distributor prices, not quotes.
