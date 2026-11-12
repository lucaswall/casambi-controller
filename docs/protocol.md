# Casambi Evolution, as this firmware speaks it

Casambi publishes no protocol. This is the casambi-bt library's reverse engineering
(github.com/lkempf/casambi-bt, version 0.4.0b5), restated as implemented here, with the
differences other public evidence supports listed at the end. Every byte layout below is pinned
by a test whose expected values came from running that library's code or from the evidence that
list names.

## The network

A network is known by a Bluetooth address, a role Casambi moves between units: whichever unit
holds it advertises under it — service `0xFE4D`, manufacturer data (company 963) of 7 to 21 bytes
starting with the network id — and accepts the connection. Each unit also advertises under its own
address, in at least 23 bytes: the network id at bytes 12–17, its unit id at 18 and
`flags:3 | protocol:5` at 19 (`parse_advert`, `test_adverts_tell_the_network_from_its_units`;
the official Android app's layout, as the rankjie fork's `select_gateway` reads it). The network
id starts as the configured address and is learned from the short advertisement at that address
only (`network_id_from`), as the official app takes it; a difference is logged once and shown on
the page. A short advertisement at any other address is listed as "network data from" it and never
dialled: other devices repeat it byte for byte (a TV did, in casambi-bt-hass#53).

Any unit of the network takes the session and reaches the whole mesh through it. The Casambi app
connects to the first unit it sees, usually the strongest (Casambi support article 12000103988),
and the rankjie fork authenticated through a chosen unit's own address on a real network, the
first read confirming that unit, and heard as many units as through the network address. Before
each attempt the board chooses from what its scans heard (`NodePolicy` in
`include/connect_policy.h`, pinned by `test_connect_policy`), first rule that applies:

1. **Connect via** on the page: that unit's own address, or the network address, for one attempt.
2. **Two failed attempts in a row through units' own addresses**: the network address, as
   casambi-bt connects, when it has been heard. A failed attempt through it lets the units be tried
   again.
3. **The target of the last session that lasted 30 s**, even unheard for long (a unit serving a
   session need not advertise), unless it is cooling down, it and another candidate were both
   heard in the last 30 s and the other is 6 dB stronger, or the link ended in a supervision timeout
   and it has not been heard since. A failure through it ends its claim.
4. **The strongest unit's own address**: heard twice in the last 30 s, at least 23 bytes, protocol
   10 or more, connectable, a light (battery units such as the Xpress switch do not repeat, by
   Casambi's installer guide), neither cooling down nor distrusted — unless the network address is
   6 dB stronger.
5. **The network address**, heard connectable in the last 30 s.
6. Nothing: the board scans and chooses again. A scan listens 2 s at least, then until a rule
   applies, 6 s at most; after a supervision timeout it also stops once the last target is heard.
   The first scan after boot, and one Listen asks for, run the full 6 s.

A unit's own address is cooled down for 5 minutes after a failure it caused: no connection, no
characteristic, no first read, a link drop during the handshake, a key exchange that failed once
the form is locked (session step 4), a session ended within 30 s of ready, or a roll of the RSSI
gate. Never for a refused key (`06`, the network's answer) or a key exchange the unlocked form may
have caused. A first read naming another unit than the advertisement did keeps the session (keys
are network-wide), but that advertisement is not trusted again for the boot. Signal strengths are
smoothed, a quarter of each new report, and start over after 30 s unheard. Every choice, cool-down,
fallback and mismatch is logged with its reason, and the page shows the reason beside the target.

The cloud document's unit addresses are never dialled: akumap/esp32-casambi found the connected
address matching none of them, and the Homey implementation found the cloud unit address differing
from the connectable one.

Everything about a network — its units, their fixture types, scenes, and the keys — lives in the
Casambi cloud. The board asks for it once and keeps it (see `include/network_doc.h`):

| Request | Purpose |
|---|---|
| `GET /network/uuid/<address without colons>` | the network id |
| `POST /network/<id>/session` `{password, deviceName}` | a session token |
| `PUT /network/<id>/` `{formatVersion: 1, deviceName, revision}` + `X-Casambi-Session` | the network, or `UPTODATE` when `revision` is current |
| `GET /fixture/<type id>` | a fixture type's controls (no session needed) |

The board asks once WiFi is up (a minute after boot when it already holds a network, see
`docs/hardware.md`) and then daily. A failed check is retried after a minute, the wait doubling
up to 6 hours (10 minutes while no network is stored); "Fetch from cloud" on the page asks at once.
A fetch gets 90 s in all, and one still running then fails like any other: the main loop waits
for it, and a loop held for three minutes restarts the board.
The stored key refused twice in a row (`06`, session step 5) asks the cloud too, at most once an
hour: Casambi revokes keys on any password or role change, and casambi-bt stayed refused after
one until its cache was deleted (casambi-bt#20).
A full answer at the revision already held counts as up to date, where casambi-bt goes by the
`UPTODATE` status alone: loading it means a reboot, and the same answer after it would be a loop.
A held network whose id is not the one the address looks up (the address now names another
network) is downloaded whole, whatever its revision; the document keeps the looked-up id.
A fixture type the cloud answers 404 for, or one beyond what the model holds, leaves its units
without a light; any other fixture failure fails the whole fetch, so the gap is never stored.

The session authenticates with the key of the highest role in the key store (the first of equals).
A network with an empty key store is refused: casambi-bt takes it for an open network and skips
authentication, a path with no library-generated vectors here.

## The session

One GATT characteristic, `c9ffde48-ca5a-0001-ab83-8f519b482f77` in service `0xFE4D`, carries
everything in both directions.

1. **Read it**, up to three times 0.5 s apart as casambi-bt does: a unit can answer ATT error
   `0x0E` right after connecting. `01 <version> <mtu> <unit:2 BE> <flags:2 BE> <nonce:16>`, and
   some units append two more bytes. `<unit>` is the unit serving this session. The version byte
   reads as `flags:3 | protocol:5`: protocol 11 networks answer `2B`. casambi-bt requires the
   exact value and broke when a firmware update changed it; this board accepts any protocol of
   10 or more, since it cannot take a library update.
2. **Subscribe** to its notifications. The device sends `02 <x:32 LE> <y:32 LE>`, its P-256 key.
3. **ECDH.** Reverse the shared X coordinate to little-endian, SHA-256 it, fold the hash:
   `key[i] = h[i] ^ h[16+i]`. That 16-byte key is the session's AES key.
4. **Write** our key, in one of two forms: the official app's `02 <our x:32 LE> <our y:32 LE> 0D 01`
   (67 bytes: Android 3.21.0 as decompiled in the rankjie fork, accepted there by a real network)
   or casambi-bt's `02 <x> <y> 01` (66 bytes). What `0D` means is unknown. Each boot starts with
   the app's form. Until a session in one form has been ready for 30 s, any attempt that sent the
   reply and did not get there (a refusal, no answer, a dropped link, a refused key, a session
   that ended early) sends the other form next; a session that gets there locks its form for the
   boot. Reconnect, OTA and the RSSI gate's hang-ups change nothing. Both forms work on real
   networks, so a flip costs one attempt at most. The device acknowledges with a lone `03`;
   anything longer of type 3 is a refusal.
5. **Authenticate**: packet 1 is `01000000 04 <key id> SHA-256(network key ‖ nonce ‖ session key)`,
   sealed as below. The device answers with one sealed packet. Its MAC is keyed on the session
   key alone, so it verifies whatever network key was sent; the body says whether the key was
   taken: `05 <byte 1> <32 bytes>`. `06` is a refusal and fails the attempt. Anything else is
   logged and the session continues, as it would under casambi-bt, which reads none of it.
   Byte 1 has been `03` in every public answer, for key ids `02`, `03` and `19`: probably the
   key's role. The 32 bytes are never logged or shown.
6. **The state burst.** The units report their states (type 6, below) after the answer: the
   first within 0.8 s of it (2.1 s once, during Home Assistant's startup), in a burst whose gaps
   reach 375 ms, and not always every unit (casambi-bt-hass#33, #35, #41, #94). The session is ready, and held commands go out, once every unit
   has reported, or 600 ms pass without a report after one, or 4 s after the answer; while the
   RSSI gate (`docs/hardware.md`) may still hang up, 2 s at least. Held commands are judged at the
   answer, so the wait does not age them. One log line per session says how many units reported,
   which did not, and how many the session before had.

## Sealing

`header(4) ‖ AES-CTR(body) ‖ AES-CMAC(header ‖ ciphertext)`, header in clear.

- CTR: the 16-byte nonce with a 32-bit little-endian block counter in bytes 12–15, from zero.
- Outgoing nonce: the device nonce with bytes 4–7 replaced by our packet counter (little-endian).
  Packet 1 is the authentication; operations count up from 2.
- Incoming nonce: the packet's own 4 header bytes, then bytes 4–15 of the device nonce.

Writes are tried three times, 0.5 s apart, as casambi-bt's `send()` does.

## Operations

`<counter:4 LE> 07 <op>`, sealed, where `<op>` is

`<flags:2 BE> <opcode> <origin:2 BE> <target:2 BE> <age:2 BE> <payload>`

- flags: `lifetime << 11 | payload length`, lifetime 5 as casambi-bt sends it (the Android app
  reads it as seconds the mesh keeps re-flooding the op)
- age: 10 ms ticks, 0 when sent
- origin: 1..255, high byte 0, continuing across sessions (defensive; see the differences)
- target: `id << 8 | kind` — unit 1, group 2, scene 4; `0` is every unit

| What | Opcode | Payload |
|---|---|---|
| Level 0–255 (0 is off) | `SetLevel` 1 | `<level>` |
| On at the last level | `SetLevel` 1 | `FF 05` (restore last level, use full time) |
| Recall a scene | `SetLevel` 1, scene target | `FF` |
| A unit's whole state | `SetState` 48 | the state bytes |

## Incoming packets

After decryption the first byte is the type: 6 unit states, 7 invocation frames, 9 the network's
configuration. Of type 9 the board logs only the length and first two bytes of the first one per
session, and shows them on the page: the rest is the network's configuration, never logged or
served.

Each packet's 4-byte counter must be greater than the last one's, counting from the
authentication answer; an older one is dropped as a replay, counted as a bad packet, and the
first per session is logged with both counters. casambi-bt does not check it.

A unit-state body is a run of records: `id`, `flags`, a byte whose high nibble is the state
length minus one and whose low nibble is the priority, then `con` (flag `04`), `sid` (flag `08`)
and `extra` (flag `10`; `FF` when absent), the state, and `(flags >> 6) & 3` padding bytes. Flag
`01` is on, `02` online. The three optional bytes' names are the official app's, as the rankjie
fork's parser reads them; casambi-bt steps over them. Their meaning is inferred: Casambi's cloud
API gives a unit a condition (0, 128 or 160 is ok) and an active scene id, so `con` is probably the
condition and `sid` the active scene. In every public record `con` is `80` and `sid` 1, 4 or 26,
and `extra` mostly equals the first state byte, an Xpress's too, so it is probably a level rather
than a battery reading. The board keeps the three per unit and shows them under Raw unit states;
they alone never count as a change of state, so a scene recall that moves `sid` republishes nothing.

A type-7 body is a stream of invocation frames, laid out as casambi-bt's `parse_invocation_stream`
reads it (the official app's `C1775b.Q`), and ending when fewer than 9 bytes remain:

`<flags:2 BE> <opcode> <origin:2 BE> <target:2 BE> <age:2 BE> [<handle>] <payload>`

- flags: lifetime `(flags >> 11) & 15`, a handle byte when `0200` is set, payload length `flags & 3F`
- origin: the emitting unit in the high byte and its own counter in the low (rankjie fork); a high
  byte of 0 is a client: this board, the app, another controller
- target: `unit << 8 | type`; the app names opcodes 29–36 ButtonEvent 0–7 (target type 6) and
  64–71 NotifyInput 0–7 (type 18)

The board decodes no events from them yet; it logs them for a capture of what a Casambi switch
sends. Each frame from a unit is logged once: the same origin, opcode, target and payload seen
again within max(5 s, twice the lifetime) is a copy, counted and not logged (a release arrived
twice, 1.35 s apart and its age grown, in fdebrus/casambi-ha PR #50). At most 16 frame lines per
10 s; the rest are counted in a line of their own. Frames from clients are counted apart, and only
the first per session is logged. A stream that does not parse is logged in hex once per session.

## State bytes

A fixture type lists controls by bit offset and length, little-endian across the state bytes.
A CBU-TED's 2-byte state is a 2-bit read-only overheat field and then an 8-bit dimmer at bit 2,
so dimmer 200 over overheat `10` is `22 03`. A command that changes one control rewrites only that
control's bits and sends the whole state, so read-only and unknown fields survive it.

An Xpress's 3-byte state is an 8-bit read-only battery byte and a 16-bit revision. The battery byte
reads as the official app reads it (provisional, see the differences): 0 is no reading, 1 to 100 a
percentage, and anything above is clamped to 169–203 and looked up in an 11-step curve,
`100 96 88 79 68 57 46 35 24 12 1` at index `round((203 − v) / 3.4)`.

## Differences from casambi-bt

Where this board departs from casambi-bt 0.4.0b5, and on what evidence. The rules for adding one
are in `docs/code-standards.md`.

| Here | casambi-bt | Source (licence) |
|---|---|---|
| A unit state that runs past the packet end is refused | hands it on truncated | the record's own length field, as casambi-bt reads it; nothing sent changes |
| The first read's version byte is accepted when its low five bits are 10 or more | must equal the network's protocol, or `2B` for 10 and 11 | the official app reads the same byte of a unit's advert as `& 31` (rankjie fork, Apache-2.0); casambi-bt#28 and #71 show firmware updates moving it |
| Authentication answer `06` fails the attempt; any other is shown, and continues | reads nothing past the MAC | lian/esp32-casambi (MIT), on hardware; ten decrypted answers in casambi-bt-hass#33, #41, #53, #94, #146 and casambi-bt#9, all `05 03` and 32 bytes |
| An incoming packet counter that does not rise is refused | not checked | tomshinsky/casambi-lighting-homey (Apache-2.0), on hardware; the rankjie fork saw consecutive counters (Apache-2.0) |
| A network with an empty key store is refused | takes it as open and skips authentication | no public vectors for the keyless path; nothing is sent |
| A full cloud answer at the revision held counts as up to date | only an `UPTODATE` status does | the answer's own revision; the board loads a network by rebooting, and the same answer after it would loop |
| Origin counts 1..255 with the high byte 0, across sessions | counts up from 1 in each session | the official app reads `origin >> 8` as the emitting unit (rankjie fork, Apache-2.0); casambi-bt's Classic context wraps at 255. Defensive: the values are the ones casambi-bt sends in a session's first 255 commands |
| Fixture and unit type ids are 32-bit | Python integers | Casambi's fixture endpoint: an EnOcean PTM215B/216B is type 200005 (casambi-bt#42), a dimmer when cut to 16 bits. A bug fix: it matches casambi-bt |
| A control not 8 bits wide scales to the nearest step: `(v × 255 + max / 2) / max`, and back `(b × max + 127) / 255`, where `max = 2^length − 1` | shifts by 8 − length, and raises on a control wider than 8 bits | the rankjie fork's `_unit.py` (Apache-2.0), restated; the identity at 8 bits |
| The key-exchange reply is the official app's 67 bytes first, and the other form after any attempt that sent it and did not last 30 s, until one form lasts (session step 4) | 66 bytes, `02 x y 01` | the official Android 3.21.0 app, decompiled in the rankjie fork (Apache-2.0), accepted by a real network there. Falls back to casambi-bt's form by itself, logged |
| The session is ready once the units have reported after authentication, 4 s at most; held commands are judged at the authentication (session step 6) | ready at the authentication answer | the state packets after authentication logged in casambi-bt-hass#33, #35, #41 and #94; nothing sent changes |
| A link below -85 dBm, read after that wait, is hung up and dialled again: at most twice, never while commands are held, and within 8 s of a drop | keeps whichever unit answered | akumap/esp32-casambi (MIT), on ESP32 hardware; the last draw is always kept |
| The board dials the strongest light's own address, by the rules under "The network" | dials the network address only | Casambi support article 12000103988 (the app connects to the first unit it sees, usually the strongest); the rankjie fork (Apache-2.0), on a real network: authenticated through a chosen unit's own address, first read confirming it; akumap/esp32-casambi (MIT), on ESP32: the network address is a draw among units. Falls back to the network address by itself after two failed node attempts, logged |
| The network id is read from the configured address's own short advertisement | not read | the official app, as the rankjie fork's `select_gateway` restates it (Apache-2.0); casambi-bt-hass#53 shows the short form repeated elsewhere, so no other address is read |
| A unit state's optional bytes are read as `con`, `sid` and `extra` and kept per unit | stepped over | the official app's parser as the rankjie fork's `_parseUnitStates` restates it (Apache-2.0); the offsets are casambi-bt's, nothing sent changes |
| Provisional: the battery byte reads as a percentage by the app's curve ("State bytes") | not read | rankjie/casambi-bt-hass `diagnostic_sensor.py`, restating the official Android app 3.21 (`mf3.C2`); that repository has no licence, so only the numbers are restated. Not yet checked against an Xpress |
| A Casambi group, and every unit, is one `SetLevel` to the group target or to target 0; each online member light not already in the commanded state that does not report it within 2 s then gets its own unit command | offers both targets (`_getTarget`, and `setLevel(None)`: "all units in the network"); casambi-bt-hass's group lights send the group operation alone, and nothing there sends target 0 | casambi-bt 0.4.0b5 (Apache-2.0); casambi-bt-hass `light.py` (no licence: behaviour only). No public hardware report of target 0, so the per-unit commands follow by themselves, logged with how many members reached the state |
| A unit with several dimmers reads as on while any of them is lit | reads its last dimmer | each channel's light is on at a non-zero level; only the confirmation of group commands reads it, nothing sent changes |
