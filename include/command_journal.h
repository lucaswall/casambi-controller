#pragma once
// What became of each command. Every command taken gets a ticket, which an action's reply carries;
// GET /api/commands follows it from arrival to its end: held, written, confirmed by the target's
// own state report (confirm.h), or why not. An agent sends a command and reads its ticket until
// it is final, rather than trusting "sent". Fixed size and pure: the mesh task feeds it events
// under its own lock, and it is tested on the desktop.

#include <cstdint>

#include "command_queue.h"

namespace casambi {

enum class Outcome : uint8_t {
  Held,      // waiting for the link, the settle, or its turn
  Awaiting,  // written; waiting for the target's report of the commanded state
  // Final from here on: the first final outcome an entry gets is the one it keeps.
  Confirmed,     // every tracked unit reported the commanded state
  Partial,       // a group: some members did not show it in time, and got their own commands
  Unconfirmed,   // a light: no matching report within kConfirmMs
  Already,       // written, but every tracked unit already showed that state
  Sent,          // written, with nothing to check it against: a scene, or units offline by their last report
  Superseded,    // replaced before it was written, by a newer command for the same target
  Replaced,      // written, then a newer command for the same units took over before their report
  Expired,       // held past kPendingMaxAgeMs
  Overflow,      // pushed out of a full queue or confirmation table
  SessionEnded,  // written; the session ended before the report
  Invalid,       // named nothing this network has
  Refused,       // never taken: no network yet, or the hand-off queue was full
};

inline bool is_final(Outcome o) { return o >= Outcome::Confirmed; }

inline const char *outcome_name(Outcome o) {
  switch (o) {
    case Outcome::Held: return "held";
    case Outcome::Awaiting: return "awaiting";
    case Outcome::Confirmed: return "confirmed";
    case Outcome::Partial: return "partial";
    case Outcome::Unconfirmed: return "unconfirmed";
    case Outcome::Already: return "already";
    case Outcome::Sent: return "sent";
    case Outcome::Superseded: return "superseded";
    case Outcome::Replaced: return "replaced";
    case Outcome::Expired: return "expired";
    case Outcome::Overflow: return "overflow";
    case Outcome::SessionEnded: return "session_ended";
    case Outcome::Invalid: return "invalid";
    case Outcome::Refused: return "refused";
  }
  return "unknown";
}

struct JournalEntry {
  uint32_t ticket;
  uint32_t parent;  // the group command a member's own command came from; 0 none
  Command::Kind kind;
  Command::Source source;
  uint8_t id;
  int8_t channel;
  bool on;
  int16_t brightness;  // -1: none asked
  Outcome outcome;
  uint8_t writes;     // successful writes; a failed one is requeued and counted in failed_writes
  uint8_t failed_writes;
  uint8_t tracked;    // units checked against their reports
  uint8_t reached;    // of those, units that showed the state
  uint8_t children;   // members sent their own command after a group one
  uint32_t at_ms;      // arrival
  uint32_t sent_ms;    // first write; 0 none
  uint32_t done_ms;    // when it became final; 0 not yet
  uint32_t latency_ms; // from the write to the report that completed it; 0 none
};

constexpr uint8_t kJournalEntries = 64;

class CommandJournal {
 public:
  // A new ticket: held. A full journal makes room by dropping, oldest first, a finished entry
  // nobody asked for over the API (Home Assistant's, a group member's), then one still running,
  // then a finished one of the API's, then the oldest of all: what an agent is still reading
  // stays longest, and a group's members can never push out the group.
  void received(const Command &c, uint32_t now) {
    if (count_ == kJournalEntries) remove(victim());
    JournalEntry &e = slots_[count_++];
    e = {};
    e.ticket = c.ticket;
    e.parent = c.parent;
    e.kind = c.kind;
    e.source = c.source;
    e.id = c.id;
    e.channel = c.channel;
    e.on = c.light.on;
    e.brightness = c.light.brightness;
    e.outcome = Outcome::Held;
    e.at_ms = now;
  }

  void finish(uint32_t ticket, Outcome o, uint32_t now) {
    JournalEntry *e = live(ticket);
    if (!e) return;
    e->outcome = o;
    e->done_ms = now ? now : 1;  // 0 means "not yet"
  }

  void write_failed(uint32_t ticket) {
    JournalEntry *e = live(ticket);
    if (e && e->failed_writes < 0xFF) e->failed_writes++;
  }

  // Written. tracked: units checked against reports; expected: of those, units not already there.
  void sent(uint32_t ticket, uint32_t now, uint8_t tracked, uint8_t expected) {
    JournalEntry *e = live(ticket);
    if (!e) return;
    if (e->writes < 0xFF) e->writes++;
    if (!e->sent_ms) e->sent_ms = now ? now : 1;
    e->tracked = tracked;
    if (tracked == 0) {
      finish(ticket, Outcome::Sent, now);
    } else if (expected == 0) {
      e->reached = tracked;
      finish(ticket, Outcome::Already, now);
    } else {
      e->outcome = Outcome::Awaiting;
    }
  }

  // Every unit it awaited reported the commanded state.
  void confirmed(uint32_t ticket, uint32_t now, uint32_t latency_ms) {
    JournalEntry *e = live(ticket);
    if (!e) return;
    e->reached = e->tracked;
    e->latency_ms = latency_ms;
    finish(ticket, Outcome::Confirmed, now);
  }

  // Members of a group command sent their own command: on/off-only lights switched off one by one,
  // or members that did not show the state. Counted after the outcome too.
  void add_children(uint32_t ticket, uint8_t n) {
    JournalEntry *e = const_cast<JournalEntry *>(find(ticket));
    if (e) e->children = static_cast<uint8_t>(e->children + n < 0xFF ? e->children + n : 0xFF);
  }

  // A command whose last awaited units went to a newer command; reached: the units that showed the
  // state or were there already.
  void replaced(uint32_t ticket, uint32_t now, uint8_t reached) {
    JournalEntry *e = live(ticket);
    if (!e) return;
    e->reached = reached;
    finish(ticket, Outcome::Replaced, now);
  }

  // A group command's end (confirm.h retires it): how many members showed the state, and how many
  // a newer command took over. ended: the session ended first.
  void group_done(uint32_t ticket, uint32_t now, uint8_t reached, uint8_t replaced, bool ended) {
    JournalEntry *e = live(ticket);
    if (!e) return;
    e->reached = reached;
    if (ended) {
      finish(ticket, Outcome::SessionEnded, now);
    } else if (reached >= e->tracked) {
      finish(ticket, Outcome::Confirmed, now);
    } else if (replaced && reached + replaced >= e->tracked) {
      finish(ticket, Outcome::Replaced, now);
    } else {
      finish(ticket, Outcome::Partial, now);
    }
  }

  // The entry for ticket, final or not; nullptr when it was never taken or has been evicted.
  const JournalEntry *find(uint32_t ticket) const {
    if (!ticket) return nullptr;
    for (uint8_t i = 0; i < count_; i++) {
      if (slots_[i].ticket == ticket) return &slots_[i];
    }
    return nullptr;
  }

  uint8_t count() const { return count_; }

  // Index 0 is the oldest held.
  const JournalEntry &at(uint8_t index) const { return slots_[index]; }

 private:
  // Not final yet: the first final outcome stands. A later event for a final ticket, or for one
  // evicted, is dropped.
  JournalEntry *live(uint32_t ticket) {
    JournalEntry *e = const_cast<JournalEntry *>(find(ticket));
    return e && !is_final(e->outcome) ? e : nullptr;
  }

  uint8_t victim() const {
    for (int pass = 0; pass < 3; pass++) {
      for (uint8_t i = 0; i < count_; i++) {
        const bool api = slots_[i].source == Command::Source::Web;
        const bool done = is_final(slots_[i].outcome);
        if ((pass == 0 && !api && done) || (pass == 1 && !api) || (pass == 2 && done)) return i;
      }
    }
    return 0;
  }

  void remove(uint8_t i) {
    for (uint8_t j = i; j + 1 < count_; j++) slots_[j] = slots_[j + 1];
    count_--;
  }

  JournalEntry slots_[kJournalEntries] = {};
  uint8_t count_ = 0;
};

}  // namespace casambi
