# The HTTP API

The controller answers on port 80 of its own address, `http://casambi-controller.local/` or its IP.
The page at `/` is for people; everything under it is for scripts and agents. The firmware serves
its own machine-readable description:

- `GET /api` lists every endpoint with a one-line summary.
- `GET /openapi.json` is the full OpenAPI 3.0 description, with parameters and reply shapes.
  The page links it with `<link rel="service-desc">`.

`include/api_routes.h` and `include/openapi.h` are the source of both, and `test/test_api` holds
them and `src/web.cpp` to the same list of routes.

## Ground rules

- **Name the board by its own name.** A request whose `Host` is neither the board's `.local`
  name nor its IP is refused with 403: that is what stops a DNS-rebinding page from reading the
  API. `curl http://<board-ip>/api` works; a hostname the board does not know does not.
- **No authentication.** Anything on the local network can read and act. A browser `POST` from
  another origin is refused.
- **JSON everywhere** except `/`, `/log` and `/errors`. A value that does not exist yet is `null`,
  never `0`: a light that has not reported has no brightness, not brightness 0.
- **One request at a time.** The server runs on the main loop beside MQTT and OTA. Poll every few
  seconds, not in a tight loop. `GET /api/debug` takes the longest, a few hundred ms.
- **What the replies carry is private.** Unit and scene names, addresses and IPs come back in
  plain text. Never paste a reply into an issue, a commit or a tracked file without scrubbing it
  ([RULE 0](../CLAUDE.md)).

## Reading

| Endpoint | What it gives |
|----------|---------------|
| `GET /api/status` | The live picture: `link` (phase, target, handshake, RSSI, counters, drops by reason, confirmation counts), `heard[]` (every advertiser), `network`, `lights[]`, `groups[]`, `scenes[]`, `device` |
| `GET /api/units` | Every unit, light or not: raw state bytes, flags, priority, battery, overheat, report age |
| `GET /api/network` | The network's structure: units with their fixture, kind, channels and control layout; groups with their members; scenes. Never its keys |
| `GET /api/commands` | The last 32 commands and what became of each; `?ticket=N` for one |
| `GET /api/log` | The log as JSON lines; `?since=N` for newer lines only; `?errors=1` for the fault ring |
| `GET /api/debug` | Everything in one document, for a bug report (below) |
| `GET /log`, `GET /errors` | The same rings as plain text |

`link.phase` is one of `idle`, `scanning`, `connecting`, `handshake`, `reading the state burst`,
`ready`, `waiting to retry`, `paused`. Commands go out only in `ready`.

### Following the log

Every line has a `seq`. Pass the reply's `next` as `since=` on the following call to read only
what is new:

```sh
next=0
while sleep 5; do
  r=$(curl -s "http://<board>/api/log?since=$next")
  echo "$r" | jq -r '.lines[] | "\(.uptime_s)s \(.text)"'
  next=$(echo "$r" | jq .next)
done
```

A line that repeats is collapsed into one with a count, and moves to a new `seq`, so a repeat
comes back with its new `repeats`. `gap: true` means lines after your `since` left the ring before
you read them; the log holds 64 lines and the fault ring 16. `restarted: true` means your `since`
is from before a reboot, and the lines start over from the oldest held.

### The debug document

`GET /api/debug` is built and streamed one section at a time:

| Section | Contents |
|---------|----------|
| `device` | Build, ELF SHA prefix, IDF and core versions, chip, uptime, reset reason, `restart_cause`, `boots` since power-on, the P-256 self-test, `clock` (NTP, UTC), `memory` (heap, largest block, task stacks), `ota` (running and other slot, their state and build), `filesystem`, `wifi`, `mqtt`, `crash` |
| `settings` | What this build asks of the link (interval, supervision, TX power, timeouts) and its policy constants (settle, RSSI gate, node cool-down, command hold and confirmation windows) |
| `status`, `units`, `network`, `commands` | As their endpoints |
| `log`, `errors` | Both rings, as `/api/log` returns them |

**`restart_cause`** names a restart the firmware did on purpose: `asked for over the web API`,
`the network changed in the cloud`, `an OTA update`, `an OTA upload failed`, `the main loop
stalled` or `the mesh task stalled`.
It is `null` after a power-on, a crash, a hardware watchdog or the reset button; `reset` says
which of those it was.

**`crash`** is the last crash's summary, kept in flash until the next crash: the task, the program
counter, the exception cause and the backtrace. If `this_build` is true, resolve the addresses
against the ELF that was flashed:

```sh
~/.platformio/packages/toolchain-xtensa-esp-elf/bin/xtensa-esp32-elf-addr2line -pfiaC \
  -e .pio/build/esp32/firmware.elf 0x400d1234 0x400d5678
```

`elf_sha256` is the start of `sha256sum` of that ELF. A crash from an older build needs that
build's ELF.

## Acting

| Endpoint | Parameters |
|----------|------------|
| `POST /api/light` | `id` (unit), `state=on\|off`, optional `brightness` 0–255, optional `ch` for one channel of a multi-channel unit |
| `POST /api/group` | `id` (group id) or `id=all`, `state`, optional `brightness` |
| `POST /api/scene` | `id` |
| `POST /api/reconnect` | none: end the Bluetooth session and start over |
| `POST /api/connect` | `via=<unit id>` heard as a node, or `via=network` |
| `POST /api/survey` | none: listen for every advertiser for ~10 s; read `heard[]` after |
| `POST /api/refresh` | none: fetch the network from the Casambi cloud; a changed network reboots the board |
| `POST /api/reboot` | none (below) |

Parameters go in the query string. Every reply is

```json
{"ok": true, "ticket": 42, "state": "sent", "message": "sent"}
```

or, refused, `{"ok": false, "ticket": null, "error": "..."}` with 400 (bad parameter), 404 (no
such light, group or scene) or 503 (not taken; the reason is in the fault ring).

### Did the light change?

`200 sent` means the command was handed to the radio task while the link was up, not that the
light changed. `202 held` means the link is down: the command waits up to 15 s and goes out if
the link is back by then. Either way, follow the ticket:

```sh
t=$(curl -s -X POST "http://<board>/api/light?id=12&state=on&brightness=128" | jq .ticket)
until r=$(curl -s "http://<board>/api/commands?ticket=$t") && [ "$(echo "$r" | jq .final)" = true ]; do
  sleep 0.5
done
echo "$r" | jq '{outcome, latency_ms, tracked, reached}'
```

| `outcome` | Final | Meaning |
|-----------|-------|---------|
| `held` | no | Waiting for the link, the state burst after a reconnect, or its turn |
| `awaiting` | no | Written; waiting for the target's own state report |
| `confirmed` | yes | Every tracked unit reported the commanded state; `latency_ms` is write to report |
| `partial` | yes | A group: `reached` of `tracked` members showed it; the rest got their own command (`children`), each with its own ticket naming this one as `parent` |
| `unconfirmed` | yes | No matching report within 2 s; the page marks the light |
| `already` | yes | Written, but every tracked unit already showed that state |
| `sent` | yes | Written with nothing to check it against: a scene, or units offline by their last report |
| `superseded` | yes | Replaced before it was written by a newer command for the same target |
| `replaced` | yes | Written, then a newer command for the same units took over before they reported |
| `expired` | yes | Held for 15 s and the link did not come back |
| `overflow` | yes | Pushed out of a full queue or confirmation table |
| `session_ended` | yes | Written, but the session ended before the report |
| `invalid` | yes | Named nothing this network has |
| `refused` | yes | Never taken: no network loaded yet, or the hand-off queue was full |

Only `confirmed` (and `already`) mean the light was seen in that state. Home Assistant's commands
appear here too, with `source: mqtt`.

### Rebooting

`POST /api/reboot` answers 202 and reboots half a second later. The Bluetooth session is ended
first, so the unit frees its connection slot at once rather than after a supervision timeout.
When it is back on the network, its `restart_cause` reads `asked for over the web API`.

Within 60 s of an OTA update the new image is still on probation, and a restart before it is
kept goes back to the previous one. A reboot asked for over the API keeps the new image first,
provided its crypto self-test passed and it is listening for OTA; the reply's `message` says
which image comes back.

## For an agent

1. `GET /api` (or `/openapi.json`) to learn the endpoints, `GET /api/network` to learn the units,
   groups and scenes, and `GET /api/status` for the state.
2. Before testing the link, note `link.sessions`, `link.drops` and the `drops_*` counters, then
   read the change.
3. Act only as this repository's `CLAUDE.md` allows (RULE 1), and follow every ticket to a final
   outcome rather than trusting `sent`.
4. Read `/api/log?since=` while you work, and `GET /api/debug` when something looks wrong.
