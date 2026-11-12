# casambi-controller

An ESP32 that puts a Casambi lighting network on Home Assistant. It holds the Bluetooth session
with the network itself, so the radio sits among the lights and Home Assistant talks to it over
MQTT. Every light, every channel of a multi-channel unit and every scene appears in Home
Assistant through MQTT discovery.

- **The whole Evolution protocol on the board**: ECDH handshake, AES-CTR and CMAC sealing, unit
  states, level/state/scene commands — a port of the casambi-bt Python library, pinned byte for
  byte by tests generated from that library's own code.
- **Built for a marginal link**: a 4-second supervision timeout instead of the gateway's 1 s,
  maximum TX power, an immediate reconnect after a lasting session, commands held across a drop,
  and every disconnect logged with its reason.
- **Needs the cloud once**: the network's keys, units and fixture types are fetched from the
  Casambi cloud and stored in flash; after that only WiFi and Bluetooth.
- **A page for a phone** at `http://casambi-controller.local/`: the link, every light with its
  controls, scenes, what the radio hears, the log. OTA updates, serial-free.

## Setup

1. `cp include/secrets.h.example include/secrets.h` and fill in WiFi, MQTT, an OTA password, and
   the Casambi network's Bluetooth address and password.
2. `make upload` over USB the first time; `make ota OTA_HOST=casambi-controller.local` after. On
   Linux the serial port needs the `dialout` group (and a fresh login) or PlatformIO's udev rules.
3. The board fetches the network, connects, and announces the lights to Home Assistant. Before
   pointing it at the broker Home Assistant already uses, read "First connection" in
   `docs/home-assistant.md`.

`make help` lists the rest. `docs/` has the protocol, the MQTT interface and the hardware notes.

**When `.local` does not open** (older Android phones, or any phone with a VPN on), use the
board's IP address: the boot log prints it (`wifi    up, ip …`) and the router's DHCP list shows
it, and a DHCP reservation keeps it fixed. The router's own name for the board under `.lan`,
`.home`, `.home.arpa`, `.internal` or `.localdomain` works too; any other name is refused.

Classic (pre-Evolution) networks are not supported. Colour, white balance and tunable white are
not modelled; such units still get their dimmer.

## Credit

The protocol knowledge is the casambi-bt project's (github.com/lkempf/casambi-bt). This is not
affiliated with or endorsed by Casambi.
