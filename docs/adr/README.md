# Architecture decision records

One file per significant decision: what we chose, why, what else we considered, and what it costs us.
Format: context, decision, alternatives, consequences. Status is `Accepted`, `Superseded` or `Rejected / not built`.
Records marked "planned, not built" are kept because the reasoning still matters and the Final Report lists
them as open weaknesses.

| # | Decision | Status |
|---|---|---|
| [0001](0001-wifi-http-post-to-self-hosted-server.md) | Wi-Fi HTTP POST to a self-hosted Python server | Accepted (replaced the cloud platform in the Progress Report) |
| [0002](0002-hmac-sha256-signed-messages.md) | HMAC-SHA256 signature on every message | Accepted |
| [0003](0003-replay-protection-boot-id-and-seq.md) | Replay protection with `boot_id` and `seq` | Accepted |
| [0004](0004-shared-key-in-flash-instead-of-atecc608a.md) | Shared key in flash instead of the ATECC608A | Accepted (known weakness) |
| [0005](0005-threshold-set-over-usb-serial-only.md) | Threshold changed only over USB serial, no network command path | Accepted |
| [0006](0006-always-on-5s-loop-no-deep-sleep-no-buffer.md) | Always-on 5 s loop; no deep sleep, no offline buffer, no watchdog | Accepted (known weakness) |
| [0007](0007-local-alert-before-network.md) | Local alert decided before any network call, with hysteresis | Accepted |
| [0008](0008-sqlite-and-stdlib-only-server.md) | SQLite and a standard-library-only server | Accepted |
| [0009](0009-plain-http-default-optional-pinned-tls.md) | Plain HTTP by default, optional TLS with a pinned certificate | Accepted (known weakness) |
| [0010](0010-secrets-outside-the-repository.md) | Secrets outside the repository; refuse placeholders | Accepted |
