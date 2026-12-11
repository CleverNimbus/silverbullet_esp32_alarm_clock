---
tag: meta
---

## Alarms: Send Events

Command **Alarms: Send Events** reads the alarms page (one `<Day> h:mm:ss` per line), converts each entry to seconds passed from Monday 0:00, sorts them ascending and POSTs them space-separated to the events endpoint. On failure it retries, then shows an error notification.

Configured like any built-in SilverBullet feature, with `config.set` on `Library/Config`:

* `alarms.page` — page with the alarm lines (default `Diary/Alarms`)
* `alarms.endpoint` — URL the events are POSTed to (default `http://<server-ip>:28284/events`)
* `alarms.retries` — failed POST attempts before giving up (default 3)


### Alarms page sample content

```text
Monday 7:30:00
Monday 18:30:00
Saturday  9:00:00
Sunday  9:00:00
```


```space-lua
alarms = alarms or {}

function alarms.parse(page)
  page = page or config.get("alarms.page", "Diary/Alarms")
  local days = { monday = 0, tuesday = 1, wednesday = 2, thursday = 3, friday = 4, saturday = 5, sunday = 6 }
  local secs = {}
  for line in (space.readPage(page) .. "\n"):gmatch("([^\n]*)\n") do
    local day, h, m, s = line:match("^(%a+)%s+(%d+):(%d+):(%d+)%s*$")
    if day then
      table.insert(secs, days[day:lower()] * 86400 + tonumber(h) * 3600 + tonumber(m) * 60 + tonumber(s))
    end
  end
  table.sort(secs)
  return secs
end

function alarms.sendEvents()
  local secs = alarms.parse()
  if #secs == 0 then
    editor.flashNotification("No alarms found in " .. config.get("alarms.page", "Diary/Alarms"))
    return
  end
  local endpoint = config.get("alarms.endpoint", "http://<server-ip>:28284/events")
  local retries = config.get("alarms.retries", 3)
  local body = table.concat(secs, " ")
  local err
  for _ = 1, retries + 1 do  -- 1 attempt + retries
    -- explicit Content-Length: the SB proxy otherwise sends chunked transfer-encoding,
    -- which simple Python servers read as an empty body (HTTP 400)
    local ok, resp = pcall(net.proxyFetch, endpoint,
      { method = "POST", body = body, headers = { ["Content-Length"] = tostring(#body) } })
    if ok and resp.ok then
      editor.flashNotification("Sent " .. #secs .. " events: " .. body)
      return
    end
    err = ok and ("HTTP " .. resp.status) or tostring(resp)
  end
  editor.flashNotification("Sending alarms failed after 3 retries: " .. err, "error", { timeout = 0 })
end

command.define {
  name = "Alarms: Send Events",
  run = alarms.sendEvents
}
```
