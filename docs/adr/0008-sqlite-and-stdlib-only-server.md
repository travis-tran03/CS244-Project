# 0008. SQLite and a standard-library-only server

Status: Accepted.

## Context
The graders and teammates should be able to clone and run the server without installing packages or
setting up a database service.

## Decision
`server/server.py` uses only the Python standard library (`http.server`, `sqlite3`, `hmac`, `ssl`) and
stores readings in one SQLite file. The dashboard is one static HTML file with no external scripts or CDN.
Queries use bound parameters. A single lock guards the database connection.

## Alternatives considered
- **Flask or FastAPI plus Postgres.** More features, a dependency and environment to set up.
- **A time-series database or hosted dashboard.** More capability than one device needs.

## Consequences
- Nothing to install beyond Python 3; the database is one file that is easy to back up.
- `ThreadingHTTPServer` with a global lock and a commit per message is fine for one device and near its limit at about 100 devices at a 5 s cycle.
- No rate limiting or lockout on failed logins.
- Moving to many devices would need a real ingest service and database (Final Report, production readiness).
