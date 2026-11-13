#pragma once
// The Bluetooth session with the Casambi network, in its own FreeRTOS task: scanning, connecting,
// the handshake and every packet after it. Connecting and the handshake block for seconds at a
// time; on the main loop that would stall OTA, the web page and the MQTT keepalive.
//
// The model (the Network passed to begin) is shared with the main loop. The task writes unit
// states into it; anything else reading it holds a ModelLock.

#include <cstdint>

#include "casambi_model.h"
#include "casambi_protocol.h"
#include "command_journal.h"
#include "command_queue.h"
#include "confirm.h"

namespace casambi::mesh {

enum class Phase : uint8_t { Idle, Scanning, Connecting, Handshake, Settling, Ready, Backoff, Paused };

const char *phase_name(Phase p);

// The gateway's last connection parameter request, in the controller's units (1.25 ms, events,
// 10 ms).
struct ParamRequest {
  uint16_t interval_min, interval_max, latency, timeout;
};

struct Stats {
  Phase phase;
  uint32_t attempts;        // connection attempts
  uint32_t sessions;        // handshakes completed
  uint32_t drops;           // ready sessions lost to the radio or to a desynchronised session
  uint32_t drops_timeout, drops_closed, drops_desync, drops_other;  // by reason: 0x208, 0x213, MACs, the rest
  uint32_t failures;        // attempts that never reached ready
  int32_t gateway_rssi;     // the network address's last advertisement, 0 before one is heard
  int32_t link_rssi;        // the live connection, 0 while down
  int32_t settled_rssi;     // the link's after the last state burst, 0 unmeasured: the placement figure
  uint32_t rolls;           // links the RSSI gate hung up before ready
  int32_t gateway_unit = -1;  // the unit serving the session, from the handshake; -1 unknown
  int16_t via_unit = -2;      // the attempt's target: a unit's own address, -1 the network's, -2 none
  char via_address[18];
  char via_reason[64];
  int8_t via_advert_rssi;     // its advertisement's when chosen, 0 unheard
  uint8_t node_failures;      // failed attempts through units' own addresses in a row
  bool id_is_address = true;  // the network's short advertisement carries its address as its id
  int16_t auth_bytes = -1;    // the authentication answer's length, -1 until one is read
  int16_t auth_code = -1;     // its first byte, -1 until one is read
  int16_t auth_role = -1;     // its second byte after 05: the access role granted; -1 unknown
  int8_t auth_proof = -1;     // the gateway's proof of the network key: 1 matched, 0 did not, -1 none
  uint8_t node_bytes;         // the last first read's length, 0 before one; then its fields, never its nonce
  uint8_t node_version;
  uint8_t node_mtu;
  uint16_t node_flags;
  KexForm kex_form;           // what the next or current key exchange sends
  bool kex_locked;            // a session in that form lasted: kept for the boot
  int16_t burst_units = -1;   // units the last state burst reported; -1 before one ended
  uint8_t burst_online;
  int32_t burst_first_ms = -1;  // its first report, from the authentication; -1 none
  uint32_t burst_ms;          // when its last unit first reported, from the authentication
  uint32_t session_ms;      // how long the current session has been ready, 0 while down
  uint32_t valid_rx_age_ms;  // since the last packet that passed its MAC, 0 while down
  uint32_t longest_gap_ms;   // between such packets, in this session or the last
  uint32_t longest_session_ms;
  uint32_t last_reconnect_ms;  // from the last drop to ready again
  uint32_t interval_us;        // connection interval and supervision timeout in force
  uint32_t supervision_ms;
  uint16_t mtu;
  uint32_t packets_in, packets_out, bad_packets;
  uint32_t last_write_ms, max_write_ms;  // an operation's write, each try
  uint32_t switch_packets;     // type 7: invocation frames, logged for a capture
  uint32_t switch_frames;      // those frames from units, copies included
  uint32_t switch_copies;
  uint32_t client_frames;      // from clients: this board, the app, another controller
  int16_t config_bytes = -1;   // the last session's first type-9 body, after its type; -1 none
  uint16_t config_head;        // its first two bytes
  ConfirmCounts confirm;
  uint32_t param_requests;
  ParamRequest last_request;
  bool surveying;              // a survey scan is running inside the session
  // The last survey asked every advertiser for its scan response. An answer proves the advertiser
  // heard this board: a unit that answers none can hear it no better than a connection request.
  bool active_survey;
  uint32_t scan_responses_units;  // answers from this network's advertisers
  uint32_t scan_responses_other;  // from every other device
  uint8_t pending;
  uint32_t pending_dropped;  // expired, or pushed out by newer ones
  char last_failure[192];  // the longest, a drop with its reason, target and key-exchange form, is 158
  char last_disconnect[128];
};

struct Advertiser {
  char address[18];
  int8_t rssi;   // smoothed
  int16_t unit;  // -1: the network's payload, or no Casambi payload heard from the network's address
  uint8_t len;   // its manufacturer data after the company id
  uint8_t protocol;
  bool network;  // at the network's own address
  bool connectable;
  bool candidate;  // the next choice may dial it
  bool distrusted;
  uint32_t cooling_ms;  // left of its cool-down, 0 none
  uint32_t age_ms;
  uint16_t scan_responses;  // in the last survey, when it was active
};

constexpr uint8_t kMaxAdvertisers = 32;  // a house's worth of units and the network

// A link-layer test: dial one address with the given parameters, note whether the link formed and
// whether it held, and hang up. Nothing is read or written over it. Units as Bluetooth has them:
// intervals 1.25 ms, timeout 10 ms, scan interval and window 0.625 ms.
struct Probe {
  uint8_t addr[6];  // least significant byte first, as NimBLE holds it
  uint8_t type;     // 0 public, 1 random
  uint16_t interval_min, interval_max, latency, timeout;
  uint16_t scan_interval, scan_window;
  uint8_t retries;  // NimBLE's own redials after a 0x3e, 0-7
  uint16_t hold_ms;  // how long to keep the link before hanging up
  uint8_t repeat;    // dials in a row, 1-50: each a connect, a hold, a hang-up
  bool wifi_off;     // Wi-Fi stopped for the dials and started again after: coexistence out of the way
  // Listen for the target's advertisements for 5 s, send the request with no redials, keep listening
  // until it links or fails, then 5 s more. A peer that received the request stops advertising that
  // address until about six intervals have passed; one that did not keeps advertising.
  bool watch;
};

struct ProbeResult {
  uint32_t id;  // 0: none asked for since boot
  bool running;
  bool done;
  Probe asked;
  char address[18];
  bool connected;
  bool held;  // still connected after hold_ms
  int error;  // NimBLE's last error when it did not connect, else the disconnect reason if it dropped
  uint32_t ms;  // the connect call
  uint16_t interval, latency, timeout;  // what the link settled on, in Bluetooth units
  // With watch: the target's advertisements heard before, during and after the request, and when
  // the first of each came (ms from the start of that stretch, -1 none).
  uint8_t tries, links;  // with repeat: dials made and dials that linked
  char outcomes[52];     // one letter a dial: L linked, x never established (0x3e), t timed out, ? other
  bool requested;        // the request went out (the advertisement was found)
  uint32_t request_ms;   // from the dial to the request
  uint32_t window_ms;    // from the request to the link or its failure
  uint16_t heard[3];
  int32_t first_ms[3];
  uint32_t span_ms[3];
};

// A device outside the network that answered a scan request in the last active survey: something
// to probe that is not a Casambi unit.
struct Answerer {
  char address[18];
  uint8_t type;      // 0 public, 1 random
  int8_t rssi;
  uint16_t answers;
  int32_t company;   // its manufacturer data's company id, -1 none
  char name[24];     // its advertised local name, empty none
};
constexpr uint8_t kMaxAnswerers = 12;
uint8_t answerers(Answerer *out, uint8_t cap);  // strongest first

// Radio settings an agent can change to test what linking depends on; not kept across boots.
struct Radio {
  bool bt_sleep;  // the controller's modem sleep between radio events, on by default
  bool coex_ble;  // coexistence gives BLE the larger share of the radio (ESP_COEX_BLE_ST_MESH_CONFIG)
  bool sessions;  // the task dials sessions; off, it ends the one up and runs only probes
};
struct TxPower {
  int8_t default_dbm, adv_dbm, scan_dbm, conn0_dbm;  // -128: could not be read
};
// The controller's own settings, read when Bluetooth starts: changed for the next boot only.
struct Controller {
  bool hooked;           // the build's NimBLE hook ran (tools/nimble_controller_hook.py)
  uint16_t sca_ppm;      // sleep clock accuracy a connection request declares: 500 or 250 (default)
  bool chan_assess;      // the controller drops channels it assesses as poor (default on)
  uint16_t next_sca_ppm;  // what the next boot will use
  bool next_chan_assess;
};
Controller controller();
// Saved for the next boot. False: not saved; why says why.
bool set_controller(uint16_t sca_ppm, bool chan_assess, char *why, size_t cap);
Radio radio();
TxPower tx_power();
// False: a controller call failed; why says which. The settings that did apply stay applied.
bool set_radio(const Radio &r, char *why, size_t cap);

// The address and type a unit (-1: the network) was last heard advertising from. False: not heard.
bool advert_address(int16_t unit, uint8_t addr[6], uint8_t &type);
// Taken between attempts, or at once while idle or backing off: a session in progress runs to its
// end first. False: one is already waiting. id: what probe_result() will carry.
bool probe(const Probe &p, uint32_t &id);
ProbeResult probe_result();
Probe probe_defaults();  // this firmware's own connection parameters

// address: the network's Bluetooth address. The network must be loaded and must outlive the task.
void begin(Network *network, const uint8_t address[6]);
bool started();

// From any task; held while the link is down. False: dropped. Every command gets a ticket, the
// journal's name for it (command(), commands()), refused ones included.
bool submit(Command c, uint32_t *ticket = nullptr);
bool command(uint32_t ticket, JournalEntry &out);
uint8_t commands(JournalEntry *out, uint8_t cap);  // the newest cap, oldest first
void reconnect();               // drop the session and start over
void survey(bool active = false);  // listen for every advertiser: in a session, or on the next attempt
                                   // active: send each a scan request and count the answers
// The next attempt dials this unit's own address (-1: the network address), once. False when it
// is not heard as one.
bool connect_via(int16_t unit);
void pause();                   // stop using the radio for good: OTA is about to reboot
// The stored key was refused twice in a row: the cloud may have new keys. Clears what it returns.
bool take_refresh_request();

// What this build asks of the link, for the API's debug document.
struct Settings {
  uint16_t interval_min_ms, interval_max_ms, supervision_ms, mtu;
  int8_t tx_power_dbm;
  uint32_t scan_ms, survey_ms, connect_timeout_ms, step_timeout_ms, backoff_max_ms, loop_stuck_ms;
  uint32_t stack_bytes;
};
Settings settings();

Stats stats();
uint8_t advertisers(Advertiser *out, uint8_t cap);
bool ready();
bool settling();  // authenticated, reading the state burst: Home Assistant's hold counts it as up
uint32_t heartbeat_age_ms();  // since the task last went round its loop
uint32_t stack_free();        // the task's least free stack so far, in bytes; 0 before begin
void loop_beat();             // from the main loop, every pass: the task restarts the board if it stops

// Bit i set: units[i] has a state not yet taken. Clears what it returns.
uint64_t take_changed();

class ModelLock {
 public:
  ModelLock();
  ~ModelLock();
  ModelLock(const ModelLock &) = delete;
  ModelLock &operator=(const ModelLock &) = delete;
};

}  // namespace casambi::mesh
