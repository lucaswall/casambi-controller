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

- **Name the board by its own name.** The `Host` must be the board's IP, or its hostname bare or
  with `.local`, `.lan`, `.home`, `.home.arpa`, `.internal` or `.localdomain` (any port). Anything
  else gets a plain-text 403: that is what stops a DNS-rebinding page from reading the API.
- **No authentication.** Anything on the local network can read and act. A browser `POST` from
  another origin gets a JSON 403.
- **JSON everywhere** except `/`, `/log`, `/errors` and the plain-text 403 and 503 (`low memory`)
  replies. Light state and measurements that do not exist yet are `null`, not `0`: a light that has
  not reported has no brightness, and an unheard RSSI is `null`. A few fields use a sentinel
  instead: `link.gateway_unit` is `-1` when unknown, `link.via_unit` is `-1` for the network
  address and `-2` for none, `heard[].unit` is `-1` for the network's own advertisement. Link
  figures (`session_s`, `mtu`, `interval_ms`, ...) read `0` while the link is down, and the
  latency counters `0` before the first confirmation.
- **One request at a time.** The server runs on the main loop beside MQTT and OTA. Poll every
  second or two, not in a tight loop. `GET /api/debug` takes the longest. A reply still being sent
  after 30 s is cut off.
- **What the replies carry is private.** Unit and scene names, addresses and IPs come back in
  plain text. Never paste a reply into an issue, a commit or a tracked file without scrubbing it
  ([RULE 0](../CLAUDE.md)).

## Reading

| Endpoint | What it gives |
|----------|---------------|
| `GET /api/status` | The live picture: `link` (phase, target, handshake, RSSI, counters, drops by reason, confirmation counts), `heard[]` (every advertiser), `answerers[]` (other devices that answered an active survey), `network`, `lights[]`, `groups[]`, `scenes[]`, `device` |
| `GET /api/units` | `{units: [...]}`: every unit, light or not, with raw state bytes, flags, priority (`priority_name`), condition (`con`, `condition`, `problem`), active scene (`sid`), battery, overheat, report age |
| `GET /api/network` | The network's structure: units with their fixture, kind, channels and control layout; groups with their members; scenes. Never its keys or its id |
| `GET /api/commands` | `{commands: [...]}`: the last 64 commands and what became of each; `?ticket=N` for one |
| `GET /api/log` | The log as JSON lines; `?since=N` for newer lines only; `?errors=1` for the fault ring |
| `GET /api/debug` | Everything in one document, for a bug report (below) |
| `GET /api/clock` | The board's microsecond timer, wall clock and chip temperature, for measuring the crystal (below) |
| `GET /log`, `GET /errors` | The same rings as plain text |

`/api/status` is built and sent a part at a time, like the debug document: a part that ran out
of memory is `null` and named in `truncated`, which is present only then.

`link.phase` is one of `idle`, `scanning`, `connecting`, `handshake`, `reading the state burst`,
`ready`, `waiting to retry`, `paused`. Commands go out only in `ready` (`link.ready`).
`link.auth` is the last authentication answer: its first byte (`code`), length, the access `role`
granted and its name (`access`: `denied`, `user`, `manager`, `admin`), and `gateway_proof`:
`matched` or `mismatched` against the network key (`docs/protocol.md`, session step 5), `null`
when the answer carried none. `device.wifi_down_s` is how long WiFi has been down (`null` while
up) and `device.wifi_kicks` how often the board has asked it to reconnect; ten minutes down
restarts the board.

### Following the log

Every line has a `seq`, and every reply the `boot` it came from. Pass the reply's `next` as
`since=` and its `boot` as `boot=` on the following call to read only what is new:

```sh
next=0 boot=0
while sleep 2; do
  r=$(curl -s "http://<board>/api/log?since=$next&boot=$boot") || continue
  echo "$r" | jq -r '.lines[] | "\(.uptime_s)s \(.text)"'
  n=$(echo "$r" | jq -e .next) && b=$(echo "$r" | jq -e .boot) && next=$n boot=$b
done
```

A line repeated back to back is collapsed into one with a count, and moves to a new `seq`, so a
repeat comes back with its new `repeats`. `gap: true` means lines after your `since` left the ring
before you read them; the log holds 64 lines and the fault ring 16. `restarted: true` means the
board rebooted since your last call (your `boot` differs, or your `since` is past every line), and
the lines start over from the oldest held. The sequence numbers start again at every boot, so
pass `boot=`: without it, a reboot that logged more lines than your `since` goes unnoticed.

### The debug document

`GET /api/debug` is built and streamed one section at a time:

| Section | Contents |
|---------|----------|
| `device` | Build, ELF SHA prefix, IDF and core versions, chip, uptime, reset reason, `restart_cause`, `boots`, `boot_id`, the P-256 self-test, `network_current` (the stored network is in this firmware's format; false until the one full fetch that brings it up to date), `clock` (NTP, UTC), `memory` (heap, largest block, task stacks), `ota` (running and other slot, their state and ELF SHA prefix), `filesystem`, `wifi`, `mqtt`, `crash` |
| `settings` | `link`: what this build asks of the link (interval, supervision, TX power, timeouts); `policy`: settle, RSSI gate and node constants; `commands`: hold, confirmation and journal sizes; `log`: ring sizes |
| `status`, `network` | As their endpoints |
| `units`, `commands` | The arrays `/api/units` and `/api/commands` carry |
| `log`, `errors` | Both rings, as `/api/log` returns them from the start |
| `truncated` | Present only when a section ran out of memory: its name; that section is `null` |

**`restart_cause`** names a restart the firmware did on purpose: `asked for over the web API`,
`the network changed in the cloud`, `the stored network was refreshed for this firmware`, `a cloud check
needs the memory Bluetooth holds`, `an OTA
update`, `an OTA upload failed`, `the main loop stalled`, `the mesh task stalled` or `WiFi stayed down for
10 minutes`. It is `null` after a power-on, a brownout, a crash, a
hardware watchdog or the reset button; `reset` says which of those it was. `boots` counts boots
since the last power-on or brownout: a crash loop shows here.

**`crash`** is the last crash's summary, kept in flash until the next crash: the task, the program
counter, the exception cause and the backtrace. If `this_build` is true, resolve the addresses
against the ELF of the environment that was flashed (`esp32` over USB, `esp32-ota` over WiFi):

```sh
~/.platformio/packages/toolchain-xtensa-esp-elf/bin/xtensa-esp32-elf-addr2line -pfiaC \
  -e .pio/build/esp32-ota/firmware.elf 0x400d1234 0x400d5678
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
| `POST /api/survey` | optional `active=1`: listen for every advertiser (6 s between sessions, 10 s beside one); read `heard[]` after. Active, it sends each a scan request and counts the answers (below) |
| `POST /api/refresh` | none: ask for the network from the Casambi cloud on the next check (not within 10 s of the last, and not while an OTA image is on probation). A TLS session needs heap that Bluetooth holds: when there is not enough beside it, the board reboots and checks before Bluetooth starts. A changed network reboots the board too |
| `POST /api/probe` | `via=<unit id>\|network` or `address=` (with `type=public\|random`), and optional connection parameters (below) |
| `POST /api/radio` | `bt_sleep`, `coex_ble`, `sessions`, each 0 or 1 (below) |
| `POST /api/reboot` | none (below) |

Parameters go in the query string. Light, group and scene commands reply

```json
{"ok": true, "ticket": 42, "state": "sent", "message": "sent"}
```

with 200 `sent` while the link is up, or 202 `held` (the link is down) or `settling` (it is back,
and the units' first reports are being read, 4 s at most). The other actions reply 202 with
`"ticket": null`. A refusal is `{"ok": false, "ticket": null, "error": "..."}` with 400 (bad
parameter), 403 (another origin), 404 (no such light, group, scene or ticket) or 503 (not taken:
the queue was full, or the radio task never started). A 503 carries the refused command's ticket.

### Does a unit hear the board?

`POST /api/survey?active=1` sends every advertiser a scan request, which changes nothing on a
unit. After it, `heard[].scan_responses` counts each unit's answers, `link.scan_responses_units`
and `link.scan_responses_other` the totals from this network and from every other device, and
the log sums it up. A connectable advertisement must be answered, so a unit that answers proves
it hears the board. Units heard loudly that never answer, while other devices do, are not hearing
it, and a connection request then fails the same way (`0x23e`, "the connection was never
established"). All of them are `null` until an active survey
has run, and again after a passive one. `answerers[]` lists up to 12 devices outside the network
that answered (address, type, RSSI, count, company id, name), strongest first: a control to probe.

### Does a link form?

`POST /api/probe` dials one address, notes whether the link formed and whether it held for
`hold_ms` (3000), and hangs up. Nothing is read or written over the link, so no light changes. It
runs at once while the link is down, after the session otherwise. Every parameter is optional and
in Bluetooth's own units: `interval_min` and `interval_max` (1.25 ms; this firmware asks 24-32),
`latency` (0), `timeout` (10 ms; 400), `scan_interval` and `scan_window` (0.625 ms; 16/16), and
`retries`, NimBLE's own redials after a `0x3e` (0). `link.probe` in `/api/status` carries the
result, with the interval, latency and timeout the link settled on, and the log says it in a line.
A probe that links where the session's dial does not points at the parameters; one that fails
the same way points elsewhere. One waits at a time: a second answers 409.

`watch=1` tells a request the peer missed from one it received. The probe listens 5 s for the
target's advertisements, sends the request with no redials, counts the advertisements until the
link forms or fails, then listens 5 s more (`link.probe.watch`: `before`, `during`, `after`, each
with `adverts`, `ms` and `first_ms`). A peer that received the request stops advertising that
address until about six connection intervals have passed; one that missed it keeps advertising.
With `interval_min=interval_max=800` (1 s) the pause is about 6 s; at 3200 (4 s) this
controller sent no request at all. Watch the network address:
a unit keeps advertising its own address while connected, but not the network's.

### The crystal

`GET /api/clock` answers at once with `uptime_us` (the board's timer), `unix_us` (its wall clock,
`null` until NTP has answered) and `chip_c` (the internal temperature sensor: relative, not
calibrated). The timer and the radio both run from the 40 MHz crystal, so sampled against an
accurate clock, keeping the shortest round trips, the timer's drift in ppm is the radio's
frequency error in ppm (1 ppm is 2.4 kHz at 2.4 GHz).

### Test settings

`POST /api/probe?repeat=N` (1-50) dials N times in a row and counts the links: `link.probe`
carries `tries`, `links` and `outcomes`, a letter a dial (`L` linked, `d` linked then dropped,
`x` never established, `t` timed out). With `retries=0` it measures the chance one request links.
`wifi_off=1` stops Wi-Fi for those dials and starts it again after: the board is unreachable
meanwhile, and the result is in the log once it is back.

`POST /api/radio` changes what the radio does until the next boot, for comparing those rates:
`bt_sleep=0` keeps the Bluetooth controller awake between events, `coex_ble=1` asks Wi-Fi/Bluetooth
coexistence to give BLE the larger share during a probe's dials (held on, it starved Wi-Fi off the
network), and `sessions=0` ends the session and dials none, so
probes run at once (set it back to 1 after). `link.radio` shows the settings and the controller's
TX power levels.

Two controller settings are read only when Bluetooth starts, so they are saved and apply from the
next boot (`POST /api/reboot`): `sca=500|250`, the sleep clock accuracy the board declares in its
connection requests (phones declare 251-500 ppm; this build's default is 250), and
`chan_assess=0|1`, the controller's channel assessment. `link.radio` shows the values in force
(`sca_ppm`, `chan_assess`), the next boot's, and `controller_hooked`, false if the build's NimBLE
lacks the hook that applies them (`tools/nimble_controller_hook.py`; build again).

### Did the light change?

`sent` means the command was handed to the radio task while the link was up, not that the light
changed. `held` means it waits for the link, 15 s at most. Either way, follow the ticket to a
final outcome:

```sh
r=$(curl -s -X POST "http://<board>/api/light?id=12&state=on&brightness=128")
t=$(echo "$r" | jq -e .ticket) || { echo "$r"; exit 1; }
for i in $(seq 60); do
  r=$(curl -s "http://<board>/api/commands?ticket=$t")
  [ "$(echo "$r" | jq '.final == true or .ok == false')" = true ] && break
  sleep 0.5
done
echo "$r" | jq '{outcome, latency_ms, tracked, reached, error}'
```

| `outcome` | Final | Meaning |
|-----------|-------|---------|
| `held` | no | Waiting for the link, the units' first reports after a reconnect, or its turn |
| `awaiting` | no | Written; waiting for the target's own state report, 2 s at most |
| `confirmed` | yes | Every tracked unit reported the commanded state or was already in it; `latency_ms` is write to the last report |
| `already` | yes | Written, but every tracked unit already showed that state |
| `partial` | yes | A group: `reached` of `tracked` members showed it. Each member that missed and that no newer command or scene has named since gets its own command (`children`), with its own ticket naming this one as `parent` |
| `unconfirmed` | yes | A light: no matching report within 2 s; the page marks it |
| `sent` | yes | Written with nothing to check it against: a scene, or units offline by their last report |
| `superseded` | yes | Replaced before it was written by a newer command for the same light, or by a group or All command covering it |
| `replaced` | yes | Written, then a newer command took over the units it was still waiting for; `reached` counts the ones that had shown it |
| `expired` | yes | Held for 15 s without the link coming back (judged within a few seconds of that) |
| `overflow` | yes | Pushed out of a full queue, or, for a single light, out of the full confirmation table |
| `session_ended` | yes | Written, but the session ended before the reports |
| `invalid` | yes | Named nothing this network has |
| `refused` | yes | Never taken: the queue was full, or the radio task never started |

Only `confirmed` and `already` mean the light was seen in that state. `children` also counts the
on/off-only lights a group switches off one by one, whatever the group's outcome. Home
Assistant's commands appear here too, with `source: mqtt`. The journal keeps 64; when full it
drops finished commands from Home Assistant and group members first, then unfinished ones, and an
API ticket last.

### Rebooting

`POST /api/reboot` answers 202 and starts the reboot half a second later. The Bluetooth session
is ended first, so the unit frees its connection slot at once rather than after a supervision
timeout; that can take a few seconds on a poor link, 8 s at most. When the board is back on the
network, its `restart_cause` reads `asked for over the web API`.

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
4. Follow `/api/log?since=` while you work, and read `GET /api/debug` when something looks wrong.
