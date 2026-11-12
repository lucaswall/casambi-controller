#pragma once
// The Bluetooth session with the Casambi network, in its own FreeRTOS task: scanning, connecting,
// the handshake and every packet after it. Connecting and the handshake block for seconds at a
// time; on the main loop that would stall OTA, the web page and the MQTT keepalive.
//
// The model (the Network passed to begin) is shared with the main loop. The task writes unit
// states into it; anything else reading it holds a ModelLock.

#include <cstdint>

#include "casambi_model.h"
#include "command_queue.h"

namespace casambi::mesh {

enum class Phase : uint8_t { Idle, Scanning, Connecting, Handshake, Ready, Backoff, Paused };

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
  uint32_t failures;        // attempts that never reached ready
  int32_t gateway_rssi;     // the network address's last advertisement, 0 before one is heard
  int32_t link_rssi;        // the live connection, 0 while down
  int32_t gateway_unit = -1;  // the unit serving the session, from the handshake; -1 unknown
  int16_t auth_bytes = -1;    // the authentication answer's length, -1 until one is read
  int16_t auth_code = -1;     // its first byte, -1 until one is read
  int16_t auth_role = -1;     // its second byte after 05, read as the key's role; -1 unknown
  uint32_t session_ms;      // how long the current session has been ready, 0 while down
  uint32_t valid_rx_age_ms;  // since the last packet that passed its MAC, 0 while down
  uint32_t longest_session_ms;
  uint32_t last_reconnect_ms;  // from the last drop to ready again
  uint32_t interval_us;        // connection interval and supervision timeout in force
  uint32_t supervision_ms;
  uint16_t mtu;
  uint32_t packets_in, packets_out, bad_packets;
  uint32_t switch_packets;     // type 7, not decoded yet: logged for a capture
  uint32_t param_requests;
  ParamRequest last_request;
  bool surveying;              // a survey scan is running inside the session
  uint8_t pending;
  uint32_t pending_dropped;  // expired, or pushed out by newer ones
  char last_failure[112];  // the longest, a drop during discovery with its reason, is 107
  char last_disconnect[112];
};

struct Advertiser {
  char address[18];
  int8_t rssi;
  int16_t unit;  // -1: the network's payload, or no Casambi payload heard from the network's address
  bool network;  // at the network's own address
  bool connectable;
  uint32_t age_ms;
};

constexpr uint8_t kMaxAdvertisers = 32;  // a house's worth of units and the network

// address: the network's Bluetooth address. The network must be loaded and must outlive the task.
void begin(Network *network, const uint8_t address[6]);
bool started();

bool submit(const Command &c);  // from any task; held while the link is down. False: dropped
void reconnect();               // drop the session and start over
void survey();                  // listen for every advertiser: in a session, or on the next attempt
void pause();                   // stop using the radio for good: OTA is about to reboot

Stats stats();
uint8_t advertisers(Advertiser *out, uint8_t cap);
bool ready();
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
