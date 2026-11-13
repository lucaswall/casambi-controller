#pragma once
// GET /openapi.json: the API described for agents and tools. Kept beside include/api_routes.h; the
// desktop test test_api holds both and src/web.cpp to the same routes. docs/api.md explains it.

#ifndef PROGMEM
#define PROGMEM
#endif

namespace casambi::web {

static const char OPENAPI_JSON[] PROGMEM = R"JSON({
 "openapi": "3.0.3",
 "info": {
  "title": "casambi-controller",
  "version": "1",
  "description": "An ESP32 that holds a Bluetooth session with a Casambi Evolution network. Local network only, no authentication. Every request must name the board by its own name (casambi-controller, casambi-controller.local, or with .lan, .home, .home.arpa, .internal or .localdomain) or its IP address; any other Host gets a plain-text 403 (DNS-rebinding protection). A browser POST from another origin gets a JSON 403. Light, group and scene commands reply with a ticket: read GET /api/commands?ticket=N until final is true to know whether the light changed; only confirmed and already mean the light was seen in that state. docs/api.md in the repository is the full reference."
 },
 "paths": {
  "/api": {
   "get": {
    "summary": "Short index: this spec's location and every endpoint",
    "responses": {
     "200": {
      "description": "Index",
      "content": {
       "application/json": {
        "schema": {
         "type": "object",
         "properties": {
          "name": {
           "type": "string"
          },
          "build": {
           "type": "string"
          },
          "openapi": {
           "type": "string"
          },
          "docs": {
           "type": "string"
          },
          "note": {
           "type": "string"
          },
          "endpoints": {
           "type": "array",
           "items": {
            "type": "object",
            "properties": {
             "method": {
              "type": "string"
             },
             "path": {
              "type": "string"
             },
             "summary": {
              "type": "string"
             }
            }
           }
          }
         }
        }
       }
      }
     },
     "503": {
      "$ref": "#/components/responses/LowMemory"
     }
    }
   }
  },
  "/openapi.json": {
   "get": {
    "summary": "This document",
    "responses": {
     "200": {
      "description": "OpenAPI 3.0",
      "content": {
       "application/json": {
        "schema": {
         "type": "object"
        }
       }
      }
     }
    }
   }
  },
  "/api/status": {
   "get": {
    "summary": "Live state: the link (phase, target, handshake, RSSI, counters, drops by reason, confirmation counts), what the radio hears, the network, every light, group and scene, and the device",
    "description": "Top-level objects: link, heard[], answerers[], network, lights[], groups[], scenes[], device. Numbers that do not exist yet are null, not 0: heard[].scan_responses and link.scan_responses_* are null unless the last survey was active (link.active_survey). Built and sent a part at a time: a part that ran out of memory is null and named in truncated[], present only then. answerers[] lists up to 12 devices outside the network that answered a scan request in the last active survey (address, type, rssi, answers, company id, name), strongest first: something to probe that is not a Casambi unit. link.probe is the last POST /api/probe: state waiting, running or done; connected, held, error (hex, the connect error or the drop reason), ms, and the interval, latency and timeout the link settled on in Bluetooth units; null before the first. link.phase is one of idle, scanning, connecting, handshake, reading the state burst, ready, waiting to retry, paused; commands go out only in ready (link.ready).",
    "responses": {
     "200": {
      "description": "Status",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Status"
        }
       }
      }
     },
     "503": {
      "$ref": "#/components/responses/LowMemory"
     }
    }
   }
  },
  "/api/units": {
   "get": {
    "summary": "Every unit, light or not: raw state bytes, flags, priority and its name, condition (con, its name, problem), active scene (sid), battery, overheat, report age, control layout",
    "responses": {
     "200": {
      "description": "Units",
      "content": {
       "application/json": {
        "schema": {
         "type": "object",
         "properties": {
          "units": {
           "type": "array",
           "items": {
            "type": "object"
           }
          }
         }
        }
       }
      }
     },
     "503": {
      "$ref": "#/components/responses/LowMemory"
     }
    }
   }
  },
  "/api/network": {
   "get": {
    "summary": "The network's structure from its stored document, never its keys: units with their fixture and controls, groups with their members, scenes",
    "responses": {
     "200": {
      "description": "Network",
      "content": {
       "application/json": {
        "schema": {
         "type": "object"
        }
       }
      }
     },
     "503": {
      "$ref": "#/components/responses/LowMemory"
     }
    }
   }
  },
  "/api/commands": {
   "get": {
    "summary": "Recent commands and what became of each, oldest first; or one by ticket",
    "parameters": [
     {
      "name": "ticket",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 1
      },
      "description": "One command; 404 once it has left the journal. It keeps the last 64, dropping commands from Home Assistant and group members before an API ticket."
     }
    ],
    "responses": {
     "200": {
      "description": "With ticket: one Command; without: {commands: Command[]}",
      "content": {
       "application/json": {
        "schema": {
         "oneOf": [
          {
           "$ref": "#/components/schemas/Command"
          },
          {
           "type": "object",
           "required": [
            "commands"
           ],
           "properties": {
            "commands": {
             "type": "array",
             "items": {
              "$ref": "#/components/schemas/Command"
             }
            }
           }
          }
         ]
        }
       }
      }
     },
     "404": {
      "description": "No such ticket in the journal",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Error"
        }
       }
      }
     },
     "503": {
      "$ref": "#/components/responses/LowMemory"
     },
     "400": {
      "$ref": "#/components/responses/Bad"
     }
    }
   }
  },
  "/api/log": {
   "get": {
    "summary": "Console lines as JSON, each with a sequence number; since= returns only newer ones, so a caller can follow the log",
    "parameters": [
     {
      "name": "errors",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "enum": [
        0,
        1
       ]
      },
      "description": "1: the fault ring (16 lines no routine line can evict) instead of the log (64 lines)"
     },
     {
      "name": "since",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 0
      },
      "description": "Only lines with a larger seq: pass the previous reply's next. A collapsed repeat moves its line to a new seq."
     },
     {
      "name": "boot",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 0
      },
      "description": "The boot a previous reply carried. If the board has rebooted since, the reply says restarted and starts over from the oldest line."
     }
    ],
    "responses": {
     "200": {
      "description": "Lines",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Log"
        }
       }
      }
     },
     "400": {
      "$ref": "#/components/responses/Bad"
     }
    }
   }
  },
  "/api/debug": {
   "get": {
    "summary": "Everything in one document, streamed a section at a time: device (chip, memory, tasks, OTA slots, filesystem, WiFi, clock, restart cause, last crash), settings, status, units and commands (the arrays /api/units and /api/commands carry), network, log and errors. A section that ran out of memory is null and named in truncated[]. Never keys or passwords.",
    "responses": {
     "200": {
      "description": "Debug dump",
      "content": {
       "application/json": {
        "schema": {
         "type": "object"
        }
       }
      }
     }
    }
   }
  },
  "/log": {
   "get": {
    "summary": "The log as plain text, oldest first",
    "responses": {
     "200": {
      "description": "Text",
      "content": {
       "text/plain": {
        "schema": {
         "type": "string"
        }
       }
      }
     }
    }
   }
  },
  "/errors": {
   "get": {
    "summary": "The fault ring as plain text, oldest first",
    "responses": {
     "200": {
      "description": "Text",
      "content": {
       "text/plain": {
        "schema": {
         "type": "string"
        }
       }
      }
     }
    }
   }
  },
  "/api/light": {
   "post": {
    "summary": "Switch or dim one light, or one channel of a multi-channel unit",
    "parameters": [
     {
      "name": "id",
      "in": "query",
      "required": true,
      "schema": {
       "type": "integer",
       "minimum": 0,
       "maximum": 255
      },
      "description": "Unit id (lights[].id)"
     },
     {
      "name": "state",
      "in": "query",
      "required": true,
      "schema": {
       "type": "string",
       "enum": [
        "on",
        "off"
       ]
      }
     },
     {
      "name": "brightness",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 0,
       "maximum": 255
      }
     },
     {
      "name": "ch",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": -1,
       "maximum": 7
      },
      "description": "Channel of a multi-channel unit (lights[].channel); -1 or absent: the whole unit"
     }
    ],
    "responses": {
     "200": {
      "$ref": "#/components/responses/Taken"
     },
     "202": {
      "$ref": "#/components/responses/Held"
     },
     "400": {
      "$ref": "#/components/responses/Bad"
     },
     "404": {
      "$ref": "#/components/responses/Unknown"
     },
     "503": {
      "$ref": "#/components/responses/Refused"
     },
     "403": {
      "$ref": "#/components/responses/CrossOrigin"
     }
    }
   }
  },
  "/api/group": {
   "post": {
    "summary": "Switch or dim a Casambi group, or every light (id=all), with one mesh operation; members that do not show the state get their own command",
    "parameters": [
     {
      "name": "id",
      "in": "query",
      "required": true,
      "schema": {
       "type": "string"
      },
      "description": "Group id 1-255 (groups[].id) or all"
     },
     {
      "name": "state",
      "in": "query",
      "required": true,
      "schema": {
       "type": "string",
       "enum": [
        "on",
        "off"
       ]
      }
     },
     {
      "name": "brightness",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 0,
       "maximum": 255
      }
     }
    ],
    "responses": {
     "200": {
      "$ref": "#/components/responses/Taken"
     },
     "202": {
      "$ref": "#/components/responses/Held"
     },
     "400": {
      "$ref": "#/components/responses/Bad"
     },
     "404": {
      "$ref": "#/components/responses/Unknown"
     },
     "503": {
      "$ref": "#/components/responses/Refused"
     },
     "403": {
      "$ref": "#/components/responses/CrossOrigin"
     }
    }
   }
  },
  "/api/scene": {
   "post": {
    "summary": "Recall a scene. Scenes have no state report to check, so a scene's ticket ends as sent.",
    "parameters": [
     {
      "name": "id",
      "in": "query",
      "required": true,
      "schema": {
       "type": "integer",
       "minimum": 0,
       "maximum": 255
      }
     }
    ],
    "responses": {
     "200": {
      "$ref": "#/components/responses/Taken"
     },
     "202": {
      "$ref": "#/components/responses/Held"
     },
     "400": {
      "$ref": "#/components/responses/Bad"
     },
     "404": {
      "$ref": "#/components/responses/Unknown"
     },
     "503": {
      "$ref": "#/components/responses/Refused"
     },
     "403": {
      "$ref": "#/components/responses/CrossOrigin"
     }
    }
   }
  },
  "/api/reconnect": {
   "post": {
    "summary": "End the Bluetooth session and start over",
    "responses": {
     "202": {
      "description": "Reconnecting",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Reply"
        }
       }
      }
     },
     "403": {
      "$ref": "#/components/responses/CrossOrigin"
     }
    }
   }
  },
  "/api/connect": {
   "post": {
    "summary": "End the session and dial a given unit's own address once, or the network address",
    "parameters": [
     {
      "name": "via",
      "in": "query",
      "required": true,
      "schema": {
       "type": "string"
      },
      "description": "A unit id heard as a node of this network (heard[].unit), or network"
     }
    ],
    "responses": {
     "202": {
      "description": "Connecting",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Reply"
        }
       }
      }
     },
     "404": {
      "description": "Not heard",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Error"
        }
       }
      }
     },
     "403": {
      "$ref": "#/components/responses/CrossOrigin"
     },
     "400": {
      "$ref": "#/components/responses/Bad"
     }
    }
   }
  },
  "/api/survey": {
   "post": {
    "summary": "Listen for every advertiser for a few seconds, beside the session or on the next attempt; read the result in /api/status heard[]",
    "parameters": [
     {
      "name": "active",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "enum": [0, 1]
      },
      "description": "1: send every advertiser a scan request and count the answers (heard[].scan_responses, link.scan_responses_units and scan_responses_other). An answer proves the advertiser heard this board; no light changes"
     }
    ],
    "responses": {
     "202": {
      "description": "Listening",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Reply"
        }
       }
      }
     },
     "400": {
      "$ref": "#/components/responses/Bad"
     },
     "403": {
      "$ref": "#/components/responses/CrossOrigin"
     }
    }
   }
  },
  "/api/probe": {
   "post": {
    "summary": "Link-layer test: dial one address with the given connection parameters, note whether the link formed and held, then hang up. Nothing is read or written over the link and no light changes. Runs between sessions, at once while the link is down; read link.probe in /api/status, and the log",
    "parameters": [
     {
      "name": "via",
      "in": "query",
      "required": false,
      "schema": {
       "type": "string"
      },
      "description": "A unit id heard advertising (heard[].unit), or network: dial the address it was last heard from. Or give address="
     },
     {
      "name": "address",
      "in": "query",
      "required": false,
      "schema": {
       "type": "string",
       "pattern": "^[0-9a-fA-F]{2}(:[0-9a-fA-F]{2}){5}$"
      },
      "description": "Any Bluetooth address, most significant byte first"
     },
     {
      "name": "type",
      "in": "query",
      "required": false,
      "schema": {
       "type": "string",
       "enum": [
        "public",
        "random"
       ]
      },
      "description": "The address type, with address=; public when left out"
     },
     {
      "name": "interval_min",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 6,
       "maximum": 3200
      },
      "description": "Connection interval, 1.25 ms units; this firmware asks 24"
     },
     {
      "name": "interval_max",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 6,
       "maximum": 3200
      },
      "description": "Connection interval, 1.25 ms units; this firmware asks 32"
     },
     {
      "name": "latency",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 0,
       "maximum": 499
      },
      "description": "Peripheral latency, in connection events; this firmware asks 0"
     },
     {
      "name": "timeout",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 10,
       "maximum": 3200
      },
      "description": "Supervision timeout, 10 ms units; this firmware asks 400. Must exceed (1 + latency) x interval_max / 4"
     },
     {
      "name": "scan_interval",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 4,
       "maximum": 16384
      },
      "description": "Initiator scan interval, 0.625 ms units; 16 by default"
     },
     {
      "name": "scan_window",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 4,
       "maximum": 16384
      },
      "description": "Initiator scan window, 0.625 ms units, at most scan_interval; 16 by default"
     },
     {
      "name": "retries",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 0,
       "maximum": 7
      },
      "description": "NimBLE's own redials after a 0x3e; 0 by default"
     },
     {
      "name": "hold_ms",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 0,
       "maximum": 30000
      },
      "description": "How long to keep the link before hanging up; 3000 by default"
     },
     {
      "name": "repeat",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "minimum": 1,
       "maximum": 50
      },
      "description": "Dials in a row, each a connect, the hold and a hang-up: link.probe.tries, links and outcomes (one letter a dial: L linked, d linked then dropped, x never established 0x3e, t timed out, ? other). Use with retries=0 to measure the chance a single request links"
     },
     {
      "name": "wifi_off",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "enum": [0, 1]
      },
      "description": "1: stop Wi-Fi for the dials and start it again after, taking coexistence out of the way. The board is unreachable meanwhile; read the result in the log once it is back"
     },
     {
      "name": "watch",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "enum": [0, 1]
      },
      "description": "1: listen 5 s for the target's advertisements, send the request with no redials, count them until it links or fails, then 5 s more (link.probe.watch). A peer that received the request stops advertising that address for about six intervals; one that did not keeps advertising. Use a long interval (800, 1 s: about a 6 s pause) to make the pause plain; the controller sent no request at 3200"
     }
    ],
    "responses": {
     "202": {
      "description": "Waiting to run",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Reply"
        }
       }
      }
     },
     "400": {
      "$ref": "#/components/responses/Bad"
     },
     "403": {
      "$ref": "#/components/responses/CrossOrigin"
     },
     "404": {
      "description": "via names a unit not heard",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Error"
        }
       }
      }
     },
     "409": {
      "description": "A probe is already waiting",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Error"
        }
       }
      }
     }
    }
   }
  },
  "/api/radio": {
   "post": {
    "summary": "Settings for testing what linking depends on, any subset; not kept across boots. link.radio in /api/status shows them with the controller's TX power levels",
    "parameters": [
     {
      "name": "bt_sleep",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "enum": [
        0,
        1
       ]
      },
      "description": "The Bluetooth controller's modem sleep between radio events; 1 by default"
     },
     {
      "name": "coex_ble",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "enum": [
        0,
        1
       ]
      },
      "description": "1: during a probe's dials, Wi-Fi/Bluetooth coexistence gives BLE the larger share of the radio (ESP_COEX_BLE_ST_MESH_CONFIG). Held on, it starved Wi-Fi off the network; 0 by default"
     },
     {
      "name": "sessions",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "enum": [
        0,
        1
       ]
      },
      "description": "0: end the session up and dial none, so probes run at once; 1 by default"
     },
     {
      "name": "sca",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "enum": [250, 500]
      },
      "description": "The sleep clock accuracy, in ppm, the controller declares in its connection requests (phones declare 251-500); 250 by default. Saved, applied from the next boot"
     },
     {
      "name": "chan_assess",
      "in": "query",
      "required": false,
      "schema": {
       "type": "integer",
       "enum": [0, 1]
      },
      "description": "The controller's channel assessment, which drops channels it judges poor from the map; 1 by default. Saved, applied from the next boot"
     }
    ],
    "responses": {
     "200": {
      "description": "Applied",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Reply"
        }
       }
      }
     },
     "400": {
      "$ref": "#/components/responses/Bad"
     },
     "403": {
      "$ref": "#/components/responses/CrossOrigin"
     },
     "503": {
      "description": "A controller call failed; the settings before it stay applied",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Error"
        }
       }
      }
     }
    }
   }
  },
  "/api/clock": {
   "get": {
    "summary": "The board's microsecond timer (uptime_us), its wall clock (unix_us, null until NTP has answered, with unsynced_us then) and the chip temperature (chip_c, the ESP32's internal sensor: relative, not calibrated). Sampled against an accurate clock with the shortest round trips, the timer's drift in ppm is the crystal's error, which the radio's frequency shares",
    "responses": {
     "200": {
      "description": "The clocks",
      "content": {
       "application/json": {
        "schema": {
         "type": "object",
         "properties": {
          "uptime_us": {
           "type": "integer"
          },
          "unix_us": {
           "type": "integer",
           "nullable": true
          },
          "unsynced_us": {
           "type": "integer"
          },
          "chip_c": {
           "type": "number"
          }
         }
        }
       }
      }
     }
    }
   }
  },
  "/api/refresh": {
   "post": {
    "summary": "Check the network in the Casambi cloud. A TLS session needs heap that Bluetooth holds: without enough beside it, the board reboots and checks before Bluetooth starts. A changed network reboots the board to load it.",
    "responses": {
     "202": {
      "description": "Fetching",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Reply"
        }
       }
      }
     },
     "403": {
      "$ref": "#/components/responses/CrossOrigin"
     }
    }
   }
  },
  "/api/reboot": {
   "post": {
    "summary": "Reboot the board half a second after replying. The Bluetooth session is ended cleanly first so the unit frees its slot; an OTA image still on probation is kept first when it passed its checks. device.restart_cause then reads 'asked for over the web API'.",
    "responses": {
     "202": {
      "description": "Rebooting",
      "content": {
       "application/json": {
        "schema": {
         "$ref": "#/components/schemas/Reply"
        }
       }
      }
     },
     "403": {
      "$ref": "#/components/responses/CrossOrigin"
     }
    }
   }
  }
 },
 "components": {
  "responses": {
   "Taken": {
    "description": "The link is up and the command was taken; follow its ticket",
    "content": {
     "application/json": {
      "schema": {
       "$ref": "#/components/schemas/Reply"
      }
     }
    }
   },
   "Held": {
    "description": "The link is down (state held) or back but reading the units' first reports (state settling); held for 15 s at most and sent if the link is ready by then; follow its ticket",
    "content": {
     "application/json": {
      "schema": {
       "$ref": "#/components/schemas/Reply"
      }
     }
    }
   },
   "Bad": {
    "description": "A parameter is missing or out of range",
    "content": {
     "application/json": {
      "schema": {
       "$ref": "#/components/schemas/Error"
      }
     }
    }
   },
   "Unknown": {
    "description": "No such light, group or scene in this network",
    "content": {
     "application/json": {
      "schema": {
       "$ref": "#/components/schemas/Error"
      }
     }
    }
   },
   "Refused": {
    "description": "Not taken: the hand-off queue was full, or the radio task never started (no network loaded, or a bad Bluetooth address in the build). The ticket is real; its outcome is refused.",
    "content": {
     "application/json": {
      "schema": {
       "$ref": "#/components/schemas/Error"
      }
     }
    }
   },
   "CrossOrigin": {
    "description": "A browser POST whose Origin is not this board",
    "content": {
     "application/json": {
      "schema": {
       "$ref": "#/components/schemas/Error"
      }
     }
    }
   },
   "LowMemory": {
    "description": "Not enough memory to build the reply; try again",
    "content": {
     "text/plain": {
      "schema": {
       "type": "string"
      }
     }
    }
   }
  },
  "schemas": {
   "Reply": {
    "type": "object",
    "properties": {
     "ok": {
      "type": "boolean"
     },
     "ticket": {
      "type": "integer",
      "nullable": true,
      "description": "Light, group and scene commands: read GET /api/commands?ticket=N. null for reconnect, connect, survey, refresh and reboot."
     },
     "state": {
      "type": "string",
      "description": "sent, held, settling, reconnecting, connecting, listening, fetching, rebooting"
     },
     "message": {
      "type": "string"
     }
    }
   },
   "Error": {
    "type": "object",
    "properties": {
     "ok": {
      "type": "boolean",
      "enum": [
       false
      ]
     },
     "error": {
      "type": "string"
     },
     "ticket": {
      "type": "integer",
      "nullable": true,
      "description": "A 503 refusal carries the refused command's ticket; otherwise null"
     }
    }
   },
   "Command": {
    "type": "object",
    "properties": {
     "ticket": {
      "type": "integer"
     },
     "parent": {
      "type": "integer",
      "nullable": true,
      "description": "The group command this member's own command came from; null for a command that was asked for"
     },
     "source": {
      "type": "string",
      "enum": [
       "web",
       "mqtt",
       "fallback"
      ]
     },
     "kind": {
      "type": "string",
      "enum": [
       "light",
       "scene",
       "group",
       "all"
      ]
     },
     "id": {
      "type": "integer"
     },
     "channel": {
      "type": "integer"
     },
     "state": {
      "type": "string",
      "enum": [
       "on",
       "off",
       null
      ],
      "nullable": true,
      "description": "null for a scene"
     },
     "brightness": {
      "type": "integer",
      "nullable": true
     },
     "outcome": {
      "type": "string",
      "enum": [
       "held",
       "awaiting",
       "confirmed",
       "partial",
       "unconfirmed",
       "already",
       "sent",
       "superseded",
       "replaced",
       "expired",
       "overflow",
       "session_ended",
       "invalid",
       "refused"
      ]
     },
     "final": {
      "type": "boolean",
      "description": "The outcome will not change"
     },
     "writes": {
      "type": "integer"
     },
     "failed_writes": {
      "type": "integer"
     },
     "tracked": {
      "type": "integer",
      "description": "Units checked against their own state reports"
     },
     "reached": {
      "type": "integer",
      "description": "Of those, units that reported the commanded state or were already in it; not the ones a newer command took over"
     },
     "children": {
      "type": "integer",
      "description": "Group members sent their own command: on/off-only lights switched off one by one, and members that did not show the state and that no newer command or scene has named since"
     },
     "age_ms": {
      "type": "integer",
      "description": "Since it arrived"
     },
     "sent_after_ms": {
      "type": "integer",
      "nullable": true,
      "description": "From arrival to the first write"
     },
     "done_after_ms": {
      "type": "integer",
      "nullable": true,
      "description": "From arrival to its final outcome"
     },
     "latency_ms": {
      "type": "integer",
      "nullable": true,
      "description": "From the write to the confirming report"
     }
    },
    "required": [
     "ticket",
     "outcome",
     "final"
    ]
   },
   "Log": {
    "type": "object",
    "properties": {
     "next": {
      "type": "integer",
      "description": "Pass as since= on the next call; it stays below a line that did not fit in memory, so that line comes again"
     },
     "gap": {
      "type": "boolean",
      "description": "Lines after since= left the ring before this call read them"
     },
     "lines": {
      "type": "array",
      "items": {
       "type": "object",
       "properties": {
        "seq": {
         "type": "integer"
        },
        "uptime_s": {
         "type": "integer"
        },
        "repeats": {
         "type": "integer"
        },
        "text": {
         "type": "string"
        }
       }
      }
     },
     "restarted": {
      "type": "boolean",
      "description": "The board rebooted after the call that gave since= (boot= differs, or since= is past every line): the lines start over from the oldest held"
     },
     "boot": {
      "type": "integer",
      "description": "Drawn at every boot; pass it back as boot= with since="
     }
    }
   },
   "Status": {
    "type": "object",
    "properties": {
     "link": {
      "type": "object"
     },
     "heard": {
      "type": "array",
      "items": {
       "type": "object"
      }
     },
     "answerers": {
      "type": "array",
      "items": {
       "type": "object"
      }
     },
     "network": {
      "type": "object"
     },
     "lights": {
      "type": "array",
      "items": {
       "type": "object"
      }
     },
     "groups": {
      "type": "array",
      "items": {
       "type": "object"
      }
     },
     "scenes": {
      "type": "array",
      "items": {
       "type": "object"
      }
     },
     "device": {
      "type": "object"
     }
    }
   }
  }
 }
})JSON";

}  // namespace casambi::web
