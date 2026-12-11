# simple_waker server

Single-file Python HTTP server for an IoT wake-up scheduler. Runs on an embedded
Linux device; `/data/events.txt` is persistent storage (directory is provisioned
elsewhere, the script does not create it).

## File

- `server/waker_server.py` — the only file. Keep it single-file: it gets embedded
  in a Docker compose setup, so minimize line count and use stdlib only
  (`http.server`, `pathlib`, `time`). No external dependencies, ever.

## How it serves

`BaseHTTPRequestHandler` + `HTTPServer` on `0.0.0.0:8080`, plain-text responses,
bytes in/out. Module-level `serve_forever()` means the file is not importable for
testing — verify logic with standalone snippets instead.

## Endpoints

- `POST /events` — body: space-separated integers, seconds from Monday 0:00
  (0–604799). Replaces the file contents. `200 OK`, `400` on invalid input.
- `GET /next` — computes seconds since Monday 0:00 from system local time
  (`tm_wday` 0 = Monday), returns seconds until the next event as plain text.
  If all events have passed this week, wraps to next week (+604800).
  `404` if the file is missing or has no valid events.

Event exactly equal to "now" counts as next week's occurrence (delta = 604800).

## Data

`/data/events.txt`: space-separated integers, e.g. `3600 43200 172800`.

## curl examples (server at <server-ip>)

```bash
curl -X POST --data "3600 43200 172800 594000" http://<server-ip>:8080/events
curl http://<server-ip>:8080/next
```

## Conventions for future changes

- Smallest complete change; no abstractions, no config options, no deps.
- Response boilerplate lives in the shared `reply()` helper — reuse it.
- No URL path checks: GET = /next, POST = /events by method alone.
