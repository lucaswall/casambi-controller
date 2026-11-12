# Home Assistant interface

MQTT with discovery. The topics and unique ids are pinned by `test/test_topics` and are not free
to change: Home Assistant keys every entity, automation and dashboard on them.

## Entities

| Entity | Unique id | Device |
|---|---|---|
| A light per unit | `casambi_<unit uuid, no dashes>` | one device per unit, named as in the Casambi app |
| A light per channel of a multi-channel unit (CBU-PWM4 2xDIM) | `casambi_<uuid>_ch<n>`, n from 0 | the unit's device |
| A scene per Casambi scene | `casambi_scene_<scene id>` | Casambi Bridge |
| Mesh link (connectivity) | `casambi_bridge_link` | Casambi Bridge |
| Gateway signal, link drops, last reconnect, link up since, WiFi signal, last boot, network revision | `casambi_bridge_<key>` | Casambi Bridge |

Lights use the JSON schema. A unit with one dimmer has brightness; a relay is on/off; a unit with
several dimmers gets one light per channel. Units without a light control (a battery switch, a
sensor) get no entity. No light offers flash or transition: a Casambi unit can be told neither.

Last boot and link up since are times, unknown until NTP has answered; link up since is also
unknown while the link is down. The Casambi Bridge device's "Visit" link opens the board's page at
`http://<hostname>.local/`.

## Topics

| Topic | Direction | Payload |
|---|---|---|
| `casambi/bridge/availability` | board → | `online`, `offline` (last will), retained |
| `casambi/bridge/link` | board → | `online` while the mesh session is up, retained |
| `casambi/bridge/mesh` | board → | `online` while the session is up and for 15 s after it drops, retained |
| `casambi/bridge/state` | board → | the bridge sensors as one JSON document, retained |
| `casambi/light/<id>/state` | board → | `{"state", "brightness", "color_mode", "online"}`, retained |
| `casambi/light/<id>/set` | → board | `{"state": "ON"\|"OFF", "brightness": 0..255}` |
| `casambi/scene/<id>/set` | → board | `ON` |
| `homeassistant/status` | → board | `online` re-announces everything |

`<id>` is the unit id, or `<unit id>c<channel>` for a channel (`3c1`). A light is available while
the board and the unit are up and `casambi/bridge/mesh` says `online`; a scene, while the board is
up and that topic says `online`. The Mesh link sensor follows `casambi/bridge/link` and shows
every drop.

## Behaviour

- **On** without brightness restores the unit's last level (as the official app does);
  with brightness it sets that level; **off** is level 0, or the on/off control for a relay.
- Commands go out one at a time, the latest per light replacing one still waiting. Up to 64
  wait, so an area or "all lights" call reaches every light.
- A command that arrives while the mesh session is down is held for 15 s and sent when the
  session is back. Home Assistant sends nothing to an unavailable entity, so lights and scenes
  stay available for the first 15 s of a drop: a short drop loses no command.
- A changed network (new units, renamed scenes) is picked up at the daily cloud check, or with
  "Fetch from cloud" on the page, and takes a reboot. Just before it, the lights and scenes the new
  revision no longer has (a removed unit, a unit reprofiled to another number of channels) are
  removed from Home Assistant. If MQTT is down at that moment they stay: delete their retained
  discovery topics.
