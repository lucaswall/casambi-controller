# casambi-controller

> **Status: closed (2026-11-13).** Superseded by
> [casambi-bridge](https://github.com/lucaswall/casambi-bridge), a Linux service that runs the
> same protocol, API and page on a standard Bluetooth adapter. The firmware works: the cloud
> fetch, the handshake and full sessions ran on the board. But the ESP32 it was tested on could
> not keep links. From its final spot it got 0 sessions in more than 500 dials, and its crystal
> measured +25 to +33 ppm against Espressif's ±10 ppm rule. At the same spot, an Intel laptop
> adapter dialling the same units linked on about 3 dials in 4. It held full sessions every time
> (5 of 5, every unit reporting). So the fault is that board's radio, not the location or the
> network. `docs/hardware.md` § "What the radio test found" has the figures. The code stays
> here as it was last flashed; nothing is maintained.

An ESP32 that puts a Casambi lighting network on Home Assistant. It holds the Bluetooth session
with the network itself, so the radio sits among the lights and Home Assistant talks to it over
MQTT. Every light, every channel of a multi-channel unit, every Casambi group and every scene
appears in Home Assistant through MQTT discovery.

- **The whole Evolution protocol on the board**: ECDH handshake, AES-CTR and CMAC sealing, unit
  states, level/state/group/scene commands. casambi-bt's protocol plus what the official app and
  hardware-tested implementations show, each difference sourced in `docs/protocol.md`, with the
  bytes pinned by tests generated from casambi-bt's and the rankjie fork's own code.
- **Connects through the strongest light**: by that unit's own address, as the Casambi app does,
  rather than through whichever unit holds the network's address at the moment; back to the
  network address by itself when units' own addresses fail.
- **Built for a marginal link**: a 4-second supervision timeout instead of the gateway's 1 s,
  maximum TX power, a weak link dialled again, an immediate reconnect after a lasting session,
  commands held across a drop, and every disconnect logged with its reason.
- **Groups and All lights**: each Casambi group, and the whole network, is one light in Home
  Assistant and one operation on the mesh; a member that does not follow gets its own command.
- **Diagnostics for a first test without Home Assistant**: which unit serves the session and why,
  every unit heard and how strongly, each command checked against the unit's next report, drops by
  reason, write times, the frames a battery switch sends, battery and overheat readings, and raw
  unit states.
- **Needs the cloud once**: the network's keys, units and fixture types are fetched from the
  Casambi cloud and stored in flash; after that only WiFi and Bluetooth.
- **A page for a phone** at `http://casambi-controller.local/`: the link, every light with its
  controls, groups, scenes, what the radio hears, the log. OTA updates, serial-free.
- **An API for scripts and agents** ([docs/api.md](docs/api.md)), described by the board itself at
  `/openapi.json`: the full state, a debug document with the last crash's backtrace, a log that can
  be followed, a ticket for every command that ends confirmed by the light's own report or says
  why not, and a clean reboot.

## Setup

1. `cp include/secrets.h.example include/secrets.h` and fill in WiFi, MQTT, an OTA password, and
   the Casambi network's Bluetooth address and password.
2. `make upload` over USB the first time; `make ota OTA_HOST=casambi-controller.local` after. On
   Linux the serial port needs the `dialout` group (and a fresh login) or PlatformIO's udev rules.
3. The board fetches the network, connects, and announces the lights to Home Assistant. Before
   pointing it at the broker Home Assistant already uses, read "First connection" in
   `docs/home-assistant.md`; before mounting it, read the network's own settings in
   `docs/hardware.md`.

`make help` lists the rest. `docs/` has the protocol, the MQTT interface and the hardware notes.

**When `.local` does not open** (older Android phones, or any phone with a VPN on), use the
board's IP address: the boot log prints it (`wifi    up, ip …`) and the router's DHCP list shows
it, and a DHCP reservation keeps it fixed. The router's own name for the board under `.lan`,
`.home`, `.home.arpa`, `.internal` or `.localdomain` works too; any other name is refused.

Classic (pre-Evolution) networks are not supported. Colour, white balance and tunable white are
not modelled; such units still get their dimmer.

## Credit

Protocol facts from these sources are restated, never copied; `docs/protocol.md` says which
difference each one supports.

- **casambi-bt** by lkempf (github.com/lkempf/casambi-bt, Apache-2.0): the reverse engineering
  this firmware is built on.
- **rankjie/casambi-bt** (Apache-2.0): notes on the official Casambi Android app 3.21.0.
- **akumap/esp32-casambi** (MIT): measurements on ESP32 hardware.
- **lian/esp32-casambi** (MIT).
- **tomshinsky/casambi-lighting-homey** (Apache-2.0): hardware notes.
- Field reports and the battery conversion in **lkempf/casambi-bt-hass**,
  **rankjie/casambi-bt-hass** and **fdebrus/casambi-ha** (facts only: none has a licence).
- Casambi's published documentation.

This is not affiliated with or endorsed by Casambi.
