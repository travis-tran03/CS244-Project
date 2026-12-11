# 0004. Shared key in flash instead of the ATECC608A

Status: Accepted as a known weakness. Per-device ATECC608A signing is planned, not built.

## Context
The kit includes an ATECC608A secure element that can hold a private key that never leaves the chip. The
course suggests using it. We had limited time, and the I2C bus, library support and provisioning flow were
extra work on top of a system that had to run unattended for 72 h.

## Decision
Use one symmetric HMAC key compiled into the firmware from `secrets.h` (git-ignored). The same key is
set on the server through `IOT_SHARED_KEY`.

## Alternatives considered
- **ATECC608A ECDSA (per-device key).** The right design. Deferred.
- **ESP32 flash encryption and secure boot.** Would stop dumping the key from flash; irreversible eFuse
  changes on a shared kit board, so not done.

## Consequences
- Anyone holding the board (UART and flash are open) can extract the key and forge readings.
- One key means one stolen board compromises the deployment; this does not scale (Final Report, 100 and 1,000 devices).
- Blast radius today: forged readings for this deployment only. There is no command path to the device (ADR 0005).
- Key rotation is manual: see the runbook.
- Future work: ATECC608A with a private key generated on the chip and the public key registered on the server.
