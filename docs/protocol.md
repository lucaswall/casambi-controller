# Casambi Evolution, as this firmware speaks it

Casambi publishes no protocol. This is the casambi-bt library's reverse engineering
(github.com/lkempf/casambi-bt, version 0.4.0b5), restated as implemented here, with the
differences other public evidence supports listed at the end. Every byte layout below is pinned
by a test whose expected values came from running that library's code or from the evidence that
list names.

## The network

A network is identified by a Bluetooth address. A unit advertises under it — service `0xFE4D`,
manufacturer data (company 963) starting with that same address and the protocol version — and
accepts the connection. Each unit also advertises under its own address, with the network
address 12 bytes into its manufacturer data and its unit id right after (`parse_advert`,
`test_adverts_tell_the_network_from_its_units`). The page lists both kinds under "Heard on the
radio", with whether each accepts connections.

The board connects to the configured address, as casambi-bt does, and never picks an advertiser
by its payload: other devices can repeat the network's advertisement byte for byte (a TV did, in
casambi-bt-hass#53). The page lists such a repeat as "network data from" its own address.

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

After decryption the first byte is the type: 6 unit states, 7 switch events, 9 the network's
configuration (ignored). Switch events are not decoded yet: the page counts them and the log
shows a body at most once a second, so a capture can show what a Casambi switch sends.

Each packet's 4-byte counter must be greater than the last one's, counting from the
authentication answer; an older one is dropped as a replay, counted as a bad packet, and the
first per session is logged with both counters. casambi-bt does not check it.

A unit-state body is a run of entries: `id`, `flags`, a byte whose high nibble is the state
length minus one, up to three optional bytes (flags `04`, `08`, `10`; casambi-bt guesses con
and sid for the first two), the state, and `(flags >> 6) & 3` padding bytes. Flag `01` is on,
`02` online.

## State bytes

A fixture type lists controls by bit offset and length, little-endian across the state bytes.
A CBU-TED's 2-byte state is a 2-bit read-only overheat field and then an 8-bit dimmer at bit 2,
so dimmer 200 over overheat `10` is `22 03`. A command that changes one control rewrites only that
control's bits and sends the whole state, so read-only and unknown fields survive it.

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
