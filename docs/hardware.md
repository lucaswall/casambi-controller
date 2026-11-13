# Hardware

## The board

Any ESP32 with Bluetooth LE and 4 MB of flash: a Wemos ESP32, an ESP32 DevKit, anything on an
ESP32-WROOM-32 module. Not an ESP8266 (no Bluetooth), not an ESP32-S2 (no Bluetooth). Nothing is
wired to it; USB power is all it needs.

| Pin | Use |
|---|---|
| `GPIO2` | on-board LED, lit when high: steady = session up, slow blink = WiFi only, fast blink = no WiFi |

The LED is the only thing that says the board is working without opening the page. Boards that
wire their LED to another pin show nothing; the page and the log are unaffected.

## Where it goes

**Among the lights, not where the network cable is.** The point of this board is a short radio
path: Casambi units are low-power, and every wall between the controller and the unit it connects
through costs link margin. The figure to place the board by is the **settled** link RSSI in the
Mesh link card's signal row: the session's own signal, read once the units have reported after
authentication, which should be better than -80 dBm.

The ESP32 shares one 2.4 GHz radio between WiFi and Bluetooth, so the WiFi signal where it sits
matters too: a weak WiFi link spends more airtime retransmitting, which is airtime the mesh
session does not get. Keep both strong.

Boards differ. In casambi-bt-hass discussion #91 one user ranked ESP32 boards running ESPHome's
Bluetooth proxy for the casambi_bt integration: an M5 Atom Echo best, a D1 Mini close behind,
DevKit-style boards (NodeMCU-32, Lolin-32) poor, Shelly devices not working at all. That is one
person's experience with another firmware, not a measurement. If sessions keep dropping while the
settled RSSI is good, another ESP32 board on hand tells the board from the place.

## How the board chooses a unit

Any unit of the network takes the session and reaches the whole mesh through it; the Casambi app
connects to the first unit it sees, usually the strongest. The network address belongs to
whichever unit holds that role at the moment, and Casambi moves it between units. So the board
connects through the strongest light it hears, by that unit's own address, and goes back to the
network address by itself when units' own addresses fail. Before each attempt the first of these
that applies decides (in full under "The network" in `docs/protocol.md`):

1. **Connect via** on the page, once.
2. The network address, after two failed attempts in a row through units.
3. The unit of the last session that lasted 30 s, unless it is cooling down or another is 6 dB
   stronger.
4. The strongest light's own advertisement, heard twice in the last 30 s, unless the network
   address is 6 dB stronger.
5. The network address.

Mains-powered lights are the candidates; a battery switch never is, since battery units do not
repeat. A unit that caused a failure cools down for 5 minutes.

**Heard on the radio** lists every unit the board hears, how strongly (smoothed), how long ago,
whether it accepts connections, its advertisement's length and protocol, and whether it is a
candidate, cooling down after a failure or not trusted. The first scan after boot listens for its
full six seconds to fill the list. After that the board scans only to choose a target, two seconds
at least, so the list ages; press **Listen** to hear everything again. During a session that is a
ten-second scan at a tenth of the radio's time beside the live link; the unit holding the session
is not heard then, and the link figures in the Mesh link card are the ones to read.

**Connect via** on a unit's row, or on the network's, ends the session and dials that address once,
whatever the signal or a cool-down says; the next choice is the board's own again. It shows only on
rows that can be dialled: the network's, and units' own advertisements of 23 bytes or more at
protocol 10 or above. Through two of them back to back, the state burst line in the log (units
reported, and online) and the settled RSSI compare the two paths.

In the Mesh link card, **via** names the address the session went through and why it was chosen
("strongest of 4 nodes", "network address 7 dB stronger", "no usable node advertisement heard"),
with the failed attempts through units beside it. **Serving unit** is the unit that answered the
first read: one other than the advertisement named keeps the session, but that advertisement is
not trusted again until a reboot. **Signal** shows the live link, the settled link, the chosen
advertisement's strength when it was chosen, and the network address's.

## What the network's own settings decide

Some field failures come from settings in the Casambi app that the board cannot change. Read them
before mounting the board, and before blaming it. Note this network's values in `local/`, never in
the tracked tree: Devices always visible, Allow firmware updates, Radio transmission power, the
frequency pair, the firmware version, and Control hierarchy (`docs/home-assistant.md`).

- **Serving units on permanent power.** A session lives on one unit's connection, so a light on a
  wall switch ends it when switched off. Casambi's installer guide asks for a consistent mains feed
  to every unit, and a report in casambi-bt-hass#142 found the unit holding the connection had to
  be always powered, never switched. The board cannot tell a switched light from a permanent one:
  repeated supervision-timeout drops through the same unit are the sign. After such a drop the
  board does not go back to that unit until it hears it again.
- **Devices always visible** (More, Performance & security). Casambi documents it as keeping units
  in the app's Nearby Devices list; off, they stay there for a chosen time after power-up, one
  minute at least. With it off, the units' own advertisements are expected to stop after that time;
  the board then hears none it can use and connects through the network address (via: "no usable
  node advertisement heard"). Node selection needs it on.
- **Allow firmware updates** (Performance & security): off. An update can change what the network
  speaks: Evolution 44.0 stopped casambi-bt until a library release (casambi-bt#28), and lights went
  unavailable in Home Assistant after 46.0 to 46.1 (casambi-bt-hass#123). Firmware cannot be
  reverted, and Casambi's updates are not security updates (Casambi's FAQ). To update: enable it,
  update from the app, wait until no unit shows "Updating" (Casambi asks for one firmware on every
  unit before any change), check that the board connects and what version byte the page's node info
  shows, then disable it again.
- **Radio transmission power** (Performance & security, Evolution networks only) boosts the units'
  radios to their maximum; Casambi says the default rarely needs changing. It is the units' half of
  the link, the half the board cannot set: for a marginal link, the maximum.
- **The mesh's two frequencies.** Units talk among themselves on a pair of frequencies chosen when
  the network was created and fixed from then on (casambi-bt-hass#94 reports one network's pair,
  2437 and 2469 MHz). Casambi keeps them off Bluetooth's own channels, which the board's link to its
  unit hops across. A 20 MHz WiFi channel n spans 2407 + 5n MHz ± 10 MHz (channel 6: 2427–2447 MHz);
  if one of the pair falls inside the WiFi channel the Device card shows, the access point's channel
  is the setting that can move.
- **The network's time.** Units keep the time only while powered; one that loses power takes it from
  one that did not. After a cut that takes every unit down, the time comes back only when the app
  connects with internet access, or from a Casambi Cloud Gateway (every two hours from gateway
  firmware 46, on each of its connections before). Until then timers and time-based scenes run on a
  wrong clock. The board never sets it.

## The radio settings

| Setting | Value | Why |
|---|---|---|
| TX power | +9 dBm | the ESP32's maximum |
| Connection interval | 30–40 ms | inside the 20–40 ms the gateway prefers, so it has no reason to ask again |
| Supervision timeout | 4 s | the gateway asks for 1 s, which drops the session on a second of interference |
| Gateway parameter requests | accepted, keeping 4 s at least | the gateway's interval and latency, and the longer timeout of the two; the page counts them and shows the last |
| ATT MTU | 247 | whole unit-state packets in one notification |
| RSSI gate | -85 dBm, read after the state burst, 2 s after authentication at the earliest | the network address lands on whichever unit answers first, so a weaker link is hung up and dialled again, at most twice, keeping the last draw; through a unit's own address that unit cools down and the next choice is made. Never while commands are held, never for an attempt asked with Connect via, and only within 8 s of a drop, so a reconnect stays inside Home Assistant's 15 s hold (akumap/esp32-casambi, on ESP32 hardware) |
| Unit choice | strongest light, 6 dB over the network address or the last lasting target to move; a 5-minute cool-down after a failure the unit caused; the network address after two failures in a row | `docs/protocol.md`, "The network" |
| Scan | passive: 50 ms in every 100 ms, 6 s at most; Listen during a session, 30 ms in every 300 ms | everything the board reads is in the advertisement itself. Field reports say switching casambi_bt's adapter to passive scanning ended its drops (casambi-bt-hass#37; the Home Assistant forum's "CASAMBI BLE Light Support" thread), and one, in casambi-bt-hass#37 on 2024-10-31, that it did not: reported, not proven |

The interval and timeout on the page are read back from the link every 10 s, and the log notes
each change.

Every drop is logged with its Bluetooth disconnect reason and how long the session lasted; the
page shows the last one, the longest session and how long the last reconnect took. The board also
ends a session itself when 8 packets in a row fail their MAC ("session desynchronised", counted as
a drop) or when a write fails on a live link (not a drop), and logs that reason instead.

A session that ends within 30 s of becoming ready counts as a failed attempt: the next one backs
off, and every third failure scans first. After a longer session the board reconnects at once,
and so it does after a roll of the RSSI gate, which is neither a failure nor a drop.

A session is ready once the units have reported their states after authentication: up to 4 s,
usually under one, and 2 s at least while the gate may still roll. The reconnect time on the page
includes it. Commands held across the outage are judged at the authentication, so the wait does
not age them, and Home Assistant's availability counts it as up. The log says, per session, how
many units reported and which did not; each roll, and each weak link kept, is logged with its
RSSI; the ready line counts the rolls and, after a drop, the time since it.

## What the page says about the session

The first test has the page and the serial log only, so every one-time fact is on the page as well
as in the log. In the Mesh link card:

- **node info**: the serving unit's first answer: version byte, MTU, flags and length (never its
  nonce).
- **authentication**: the network's answer to the key: `05` with its byte 1 as the inferred role, or
  what came instead; anything but `05` and 34 bytes is marked.
- **key exchange**: which reply form the board sends, and whether a session has lasted in it and
  locked it for the boot (session step 4 in `docs/protocol.md`).
- **state burst**: how soon after authentication the first unit reported, and how many units had
  reported (and how many online) when the session became ready.
- **longest silence**: the longest gap between packets that passed their MAC in this session or the
  last; the session-ended line in the log repeats it.
- **drops**, by reason: supervision timeout (`0x208`, the radio lost the unit), closed by the
  gateway (`0x213`), desynchronised (8 packets in a row failing their MAC), other.
- **commands confirmed**: light commands whose unit reported the commanded state within 2 s, with
  the last and the longest wait. Units report a new state at once, not after the fade, so a long
  wait is the mesh, not the light. *unconfirmed* counts units that did not; each also makes a
  "no matching state report within 2 s" line in the log, one line per pass however many. *no-op*
  counts commands to a light already in that state: *reported* when the unit reported anyway,
  *silent* when it did not. *pushed out*: more than eight commands awaited at once, so the oldest
  stopped being tracked; its unit is marked "no report of the last command" until it reports, as
  are the units of commands a session ended on. Scenes, and units offline by their last report,
  are not tracked. Nothing is resent either way: these numbers are what would decide whether to.
- **writes**: the last and the longest acknowledged operation write. Over 300 ms is logged.
- **switch packets**: type-7 packets, the frames from units in them (copies counted apart), and
  frames from clients (this board, the app, Home Assistant's integration on another host). The log
  shows each unit frame once, 16 lines per 10 s at most.
- **network config packet**: the length and first two bytes of the session's first type-9 packet.

A light row reading **no report of the last command** means no report from that unit showed the
commanded state within 2 s: the row may show the state the board sent, not one the unit reported.
The unit's next report clears it. In the Device card, **wifi** names the WiFi channel, which shares
the 2.4 GHz radio with the mesh link, and the access point's BSSID.

**Raw unit states**, at the bottom, is collapsed and fetched only while open: one line per unit
with its model, control layout (`dimmer@2/8` is an 8-bit dimmer at bit 2), the age of its last
report, online or not, its flags, priority, `con`, `sid` and `extra` bytes (see "Incoming packets"
in `docs/protocol.md`), the state bytes in hex, a battery reading (percent and raw byte), an
overheat value (0 normal, 1 was overheated, 2 overheated, as rankjie/casambi-bt-hass reads it),
and the same no-report marker.

### On a first run, record

Before it, the network's own settings, in `local/` (above).

1. Overnight with the lights idle: the longest silence per session, drops by reason, the longest
   write, node info, the network config line, any "failed its MAC" line, and the WiFi channel.
2. From Raw unit states: which units carry `con`, `sid` and `extra` and their values, each battery
   reading (byte and percent), each overheat value, the state bytes of any unit with two dimmers,
   and whether any fixture has both an `onoff` and a `dimmer` control.
3. Each light off and on once, and one set to the level it already has: confirmed, last and longest
   wait, no-op reported against silent, and any "no matching state report" line.
4. With the serial log running, each button of a battery switch pressed once short and once held
   over a second, slowly, noting the times: whether any frames arrive and, per press, the emitting
   unit, the target type (6 or 18), opcode and payload; the mains units' NotifyInput frames; copies
   and their delays; and whether client frames rise while a slider is dragged in the app. The
   capture stays in `local/`.
5. Memory, after a session with frames logged, Raw unit states open and one cloud fetch: the mesh
   stack should keep 2 KB free and the loop's 1.5 KB; the largest heap block before and after.

## Updates and recovery

Once the board is mounted, `make ota` is the only way to update it, so a bad image must not need
a ladder. An image flashed over WiFi is on probation until it has run a minute with WiFi up, the
OTA listener armed and the P-256 self-test passed; if it restarts before that, the bootloader goes
back to the previous image. An upload taken during the probation keeps the running image first: it
overwrites the previous one, and the running image has just shown it can take an OTA. An upload
that fails part-way reboots the board on the image it had.
A changed network also means a reboot, so with a network stored the board leaves the cloud alone
until the image is kept. Once the mesh task runs, it and the main loop watch each other: either
one stalling (the mesh task for 2 minutes, the loop for 3) restarts the board, printing why on the
serial console first.

## Running beside another controller

A Casambi network takes several clients at once, each through its own unit's connection: the app
open on a phone, a Cloud Gateway, or Home Assistant's casambi_bt integration on another host.
casambi_bt dials the network address only, so it holds whichever unit has that role. The board
prefers units' own addresses, so the two can go through different units; it dials the network
address only when no unit's own advertisement is usable (Devices always visible off), when the
network address is 6 dB stronger, or after two failed attempts in a row through units. Whether one
unit accepts two Bluetooth connections at once is not known, and the strongest light here may be
the one the other client holds: a unit that refuses the board fails the attempt and cools down for
5 minutes, and the board moves to the next. The via and serving unit rows say which unit the board
holds.

On a first test beside casambi_bt, watch the board's first sessions. If it cannot connect, or its
sessions end within seconds of becoming ready, disable that integration's entry in Home Assistant
and close the app on nearby phones for the test; turning the entry back on afterwards shows
whether the two can share the network.

## What the radio test found

On the board this firmware was tested on, links were the weak part from the start. From its final
spot it got 0 sessions in more than 500 dials. Wi-Fi coexistence, modem sleep, connection
parameters, TX power and a 500 ppm sleep-clock declaration made no difference. A phone on the
same spot linked to the network address 5 times out of 5. The board's crystal measured +25 to
+33 ppm against Espressif's ±10 ppm design rule. Espressif's checklist names frequency offset as
the next thing to check once software is ruled out for Bluetooth connection failures.

An Intel laptop Bluetooth adapter (driven over raw HCI, link layer only) was then tested in the
same room. It heard the units no better than the board did, and linked on 15 to 16 of 20 dials
against the board's 0. The units answered its scan requests on about 60% of adverts, against 2
answers in total for the board. Driving a full session from it (GATT, key exchange,
authentication, the state burst) worked in 5 runs of 5. Every unit reported, and the gateway's
proof of the network key matched. So the location and the network were never the problem; that
board's radio was. Another ESP32 board was never tried, so whether the fault is that one board or
the chip family is open.
