# casambi-controller

Firmware for an ESP32 that puts a Casambi lighting network on Home Assistant over MQTT. It holds
the Bluetooth session with the network itself — handshake, encryption, unit states, commands — so
the radio sits among the lights instead of wherever the Home Assistant host happens to be.

See `README.md` for what it does, `docs/protocol.md` for the Casambi Evolution protocol as
implemented, `docs/home-assistant.md` for the MQTT interface, `docs/hardware.md` for the board.

---

## RULE 0 — WRITE EVERYTHING AS IF THE REPOSITORY WERE PUBLIC

It is private. Write every file and commit message as if it were already public — a value pushed
once cannot be recalled. This rule outranks convenience.

**Never commit, in any file or commit message:**

- WiFi SSIDs or passwords, MQTT usernames/passwords, OTA passwords
- **The Casambi network's password, its keys, and the network document** (`network.json` from the
  board, or the cloud's answer it came from). The keys are the credentials of every light in a
  house: whoever has them controls the lights from the street
- The network's Bluetooth address, any unit's address or uuid, unit and scene names
- IP addresses of real hosts — use `<HUB_IP>` or RFC 5737 addresses (`192.0.2.x`); MAC-shaped
  examples use RFC 7042's documentation range (`00:00:5e:00:53:xx`)
- Hostnames of real machines, the home network's topology, Home Assistant URLs or tokens
- Personal names, email addresses, anything identifying the house — **except the copyright line
  in `LICENSE`**, which names the author deliberately

**Where site-specific values go instead:** `local/` (gitignored except its README) and
`include/secrets.h` (gitignored; `include/secrets.h.example` carries placeholders). Test fixtures
are synthetic: made-up keys, documentation-range addresses, invented names. `make check` catches
the common shapes, plus each extended regex in the gitignored `local/secret_patterns` (one per
line); it cannot tell a real key from a fixture, so read your own diff.

---

## RULE 1 — THE AGENT MAY SWITCH THE LIGHTS

Unlike a motorised shutter, a light cannot hurt anyone, so testing on the real lights is part of
the work. The agent may switch lights and recall scenes through any path — the MQTT set topics,
`POST /api/light`, `/api/group` and `/api/scene`, Home Assistant's `light.*` and `scene.*`
services — to verify the command path end to end.

---

## The board's API

`docs/api.md` is the reference, and the board describes itself at `GET /api` and
`GET /openapi.json`. To check the board: `/api/status`, `/api/debug`, and `/api/log?since=N` to
follow the log. To act: light, group and scene commands reply with a ticket; follow
`GET /api/commands?ticket=N` until `final`, and say a light changed only on `confirmed` or `already`. `POST /api/reboot` reboots it cleanly. Replies carry
unit names and addresses: scrub them before they reach any tracked file or issue (RULE 0).

## Two things that must not change

1. **The MQTT topics and unique ids** in `include/topics.h`. Home Assistant keys every light,
   automation and dashboard on them. `test/test_topics/` pins them. New ones may be added.
2. **The network document stays on the board.** Nothing serves it, logs it or publishes it: not
   the page, not `/api/status`, not MQTT, not the console. Only the network's name, revision, and
   its unit list (with each unit's model and control layout), scene list and group list may be
   shown.

## Hardware

A **Wemos ESP32** (ESP32-WROOM-32, 4 MB flash, no PSRAM) — any ESP32 DevKit works. PlatformIO
board `esp32dev`. USB is a CH340 or CP210x bridge: `/dev/ttyUSB*` on Linux (a CH9102 is
`/dev/ttyACM*`; the tools look for both).

- `GPIO2` — the on-board LED, lit when high. Steady: mesh session up. Slow blink: WiFi up, no
  session. Fast blink: no WiFi. Some boards wire their LED elsewhere; then nothing lights.
- Nothing else is wired. **Reason in GPIO numbers**, never silkscreen labels.

## Commands

`make help` lists everything.

| Task | Command |
|---|---|
| Build | `make build` |
| Unit tests (desktop) | `make test` |
| Flash over USB | `make upload` |
| Flash over WiFi | `make ota OTA_HOST=casambi-controller.local` |
| Flash, reset, read the banner | `make run` |
| Read serial (safe from a tool call) | `make log` (`RESET=1` resets the board first) |
| RULE 0 scan | `make check` |

## Serial

One process owns the port at a time; a live reader makes an upload fail. **Never run
`pio device monitor` from a tool call**: it needs a TTY on stdin and orphans a process holding
the port without one (platformio-core#5113). `.claude/settings.json` denies it. Use `make log`.

## Where the work happens

Machine-specific context — which host, which credentials, what is reachable — is in the gitignored
`CLAUDE.local.md`. **Read it first.** If it is missing, say so rather than guessing.

## Conventions

**`docs/code-standards.md` is binding on every change.** The rules broken most often:

- **Minimal.** Smallest thing that works. Comments explain **why**, not what.
- **No dead things.** Delete in the same commit that makes them dead.
- **Test first** for anything with a definable input and output. Pure logic goes in a header under
  `include/` and is tested by `make test`; `src/` is hardware and is verified on the board.
- **Never leave the repo dirty.** Commit and push a finished set of changes before moving on.
- No git tags. Use the commit log to find a working state.
