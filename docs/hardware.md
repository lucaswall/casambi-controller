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
through costs link margin. The board connects through the strongest light it hears, by that unit's
own address, rather than through whichever unit holds the network address at the moment, and goes
back to the network address by itself when units' own addresses fail (the rules are under "The
network" in `docs/protocol.md`). Mains-powered lights are the candidates; a battery switch never
is.

The page's "Heard on the radio" lists every unit the board hears, how strongly (smoothed), how long
ago, whether it accepts connections, its advertisement's length and protocol, and whether it is a
candidate, cooling down after a failure or not trusted. The Mesh link card's **via** row names the
address the session went through and why it was chosen; the **serving unit** row is the unit that
answered. The figure to place the board by is the **settled** link RSSI in the signal row: the
session's own signal, read once the units have reported after authentication, which should be
better than -80 dBm. The first scan after boot listens for its full six seconds to fill the list.
After that the board scans only to choose a target, two seconds at least, so the list ages; press
**Listen** to hear everything again. During a session that is a ten-second scan at a tenth of the
radio's time beside the live link; the unit holding the session is not heard then, and the link
figures in the Mesh link card are the ones to read.

**Connect via** on a unit's row, or on the network's, ends the session and dials that address once,
whatever the signal or a cool-down says; the next choice is the board's own again. It shows only on
rows that can be dialled: the network's, and units' own advertisements of 23 bytes or more at
protocol 10 or above. Through two of them back to back, the state burst line in the log (units
reported, and online) and the settled RSSI compare the two paths.

The ESP32 shares one 2.4 GHz radio between WiFi and Bluetooth, so the WiFi signal where it sits
matters too: a weak WiFi link spends more airtime retransmitting, which is airtime the mesh
session does not get. Keep both strong.

The units' half of the link is not the board's to set. If the Casambi app's network settings offer
a radio TX power option, its highest setting is the one for a marginal link.

## The radio settings

| Setting | Value | Why |
|---|---|---|
| TX power | +9 dBm | the ESP32's maximum |
| Connection interval | 30–40 ms | inside the 20–40 ms the gateway prefers, so it has no reason to ask again |
| Supervision timeout | 4 s | the gateway asks for 1 s, which drops the session on a second of interference |
| Gateway parameter requests | accepted, keeping 4 s at least | the gateway's interval and latency, and the longer timeout of the two; the page counts them and shows the last |
| ATT MTU | 247 | whole unit-state packets in one notification |
| RSSI gate | -85 dBm, read after the state burst, 2 s after authentication at the earliest | the network address lands on whichever unit answers first, so a weaker link is hung up and dialled again, at most twice, keeping the last draw; through a unit's own address that unit cools down and the next choice is made. Never while commands are held, and only within 8 s of a drop, so a reconnect stays inside Home Assistant's 15 s hold (akumap/esp32-casambi, on ESP32 hardware) |
| Unit choice | strongest light, 6 dB over the network address or the last lasting target to move; a 5-minute cool-down after a failure the unit caused; the network address after two failures in a row | `docs/protocol.md`, "The network" |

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
  stopped being tracked. Scenes, and units offline by their last report, are not tracked. Nothing
  is resent either way: these numbers are what would decide whether to.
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

A Casambi network accepts several clients (the app, a cloud gateway), but whether one unit accepts
two Bluetooth connections at once is not known. Anything else holding a session with the same
network holds one unit: the app open on a phone, a device the app set up as the network's gateway,
or the Home Assistant casambi_bt integration on another host, which connects to the network address
only. The board connecting through a unit's own address is not known to keep it off that unit: the
strongest light here may be the one the other client holds. A unit that refuses the board fails the
attempt and cools down, and the board moves to the next one.

On a first test beside casambi_bt, watch the board's first sessions. If it cannot connect, or its
sessions end within seconds of becoming ready, disable that integration's entry in Home Assistant
and close the app on nearby phones for the test; turning the entry back on afterwards shows
whether the two can share the network.
