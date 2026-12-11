# 0010. Secrets outside the repository; refuse placeholders

Status: Accepted.

## Context
Course rule: no credentials in the repository. A strangers-can-run-it repo must still make the secure path
the easy one, and must not ship default passwords.

## Decision
- Wi-Fi name, Wi-Fi password, server URL, shared key and device name go in `firmware/include/secrets.h`,
  which is git-ignored. Only `secrets.h.example` with placeholders is committed.
- The server reads `IOT_SHARED_KEY` and `IOT_DASH_PASSWORD` from the environment.
- The server exits at start if the key is under 16 characters or a known placeholder, or if the dashboard password is
  missing, under 10 characters or a known default. The firmware halts on a placeholder or short key.
- `.gitignore` also excludes `*.pem`, `*.key`, `.env`, and database files.

## Alternatives considered
- **Defaults for easy first run.** Rejected: default credentials are the first thing a security review looks for.
- **Config file in the repo.** Rejected: easy to commit real values by mistake.

## Consequences
- First run needs two extra steps (copy `secrets.h.example`, set two variables); the README walks through them.
- The key still ends up in the compiled firmware (ADR 0004).
- Test H-14 and the startup-guard tests check this.
