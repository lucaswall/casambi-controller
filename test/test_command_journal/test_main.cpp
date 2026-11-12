// Each command's ticket followed to its end, for the agent API's GET /api/commands.

#include <unity.h>

#include <cstring>

#include "command_journal.h"

using namespace casambi;

void setUp() {}
void tearDown() {}

static Command light(uint32_t ticket, uint8_t id, bool on) {
  Command c{Command::Kind::Light, id, -1, {on, -1}, 0};
  c.ticket = ticket;
  return c;
}

static Command group(uint32_t ticket, uint8_t id) {
  Command c{Command::Kind::Group, id, -1, {true, 128}, 0};
  c.ticket = ticket;
  return c;
}

void test_a_new_ticket_is_held_with_what_it_asked() {
  CommandJournal j;
  j.received(group(7, 3), 1000);
  const JournalEntry *e = j.find(7);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL(Outcome::Held, e->outcome);
  TEST_ASSERT_EQUAL(Command::Kind::Group, e->kind);
  TEST_ASSERT_EQUAL_UINT8(3, e->id);
  TEST_ASSERT_TRUE(e->on);
  TEST_ASSERT_EQUAL_INT16(128, e->brightness);
  TEST_ASSERT_EQUAL_UINT32(1000, e->at_ms);
  TEST_ASSERT_EQUAL_UINT32(0, e->done_ms);
}

void test_a_written_light_awaits_then_confirms_with_its_latency() {
  CommandJournal j;
  j.received(light(1, 4, true), 100);
  j.sent(1, 200, 1, 1);
  TEST_ASSERT_EQUAL(Outcome::Awaiting, j.find(1)->outcome);
  TEST_ASSERT_EQUAL_UINT32(200, j.find(1)->sent_ms);
  j.confirmed(1, 260, 60);
  const JournalEntry *e = j.find(1);
  TEST_ASSERT_EQUAL(Outcome::Confirmed, e->outcome);
  TEST_ASSERT_EQUAL_UINT32(60, e->latency_ms);
  TEST_ASSERT_EQUAL_UINT8(1, e->reached);
  TEST_ASSERT_EQUAL_UINT32(260, e->done_ms);
}

void test_nothing_to_track_is_final_as_sent() {
  CommandJournal j;
  Command c{Command::Kind::Scene, 2, -1, {true, -1}, 0};
  c.ticket = 5;
  j.received(c, 0);
  j.sent(5, 10, 0, 0);
  TEST_ASSERT_EQUAL(Outcome::Sent, j.find(5)->outcome);
  TEST_ASSERT_NOT_EQUAL(0, j.find(5)->done_ms);
}

void test_every_unit_already_there_is_final_as_already() {
  CommandJournal j;
  j.received(light(2, 4, false), 0);
  j.sent(2, 10, 1, 0);
  TEST_ASSERT_EQUAL(Outcome::Already, j.find(2)->outcome);
  TEST_ASSERT_EQUAL_UINT8(1, j.find(2)->reached);
}

// A late event must not overwrite what an agent may already have read as the end.
void test_the_first_final_outcome_stands() {
  CommandJournal j;
  j.received(light(3, 4, true), 0);
  j.sent(3, 10, 1, 1);
  j.finish(3, Outcome::Unconfirmed, 2010);
  j.confirmed(3, 2050, 2040);
  j.finish(3, Outcome::Replaced, 2100);
  TEST_ASSERT_EQUAL(Outcome::Unconfirmed, j.find(3)->outcome);
  TEST_ASSERT_EQUAL_UINT32(2010, j.find(3)->done_ms);
  TEST_ASSERT_EQUAL_UINT32(0, j.find(3)->latency_ms);
}

void test_a_failed_write_stays_held_and_is_counted() {
  CommandJournal j;
  j.received(light(4, 4, true), 0);
  j.write_failed(4);
  TEST_ASSERT_EQUAL(Outcome::Held, j.find(4)->outcome);
  TEST_ASSERT_EQUAL_UINT8(1, j.find(4)->failed_writes);
  j.sent(4, 500, 1, 1);
  TEST_ASSERT_EQUAL_UINT8(1, j.find(4)->writes);
  TEST_ASSERT_EQUAL_UINT32(500, j.find(4)->sent_ms);
}

void test_a_group_with_misses_is_partial_with_its_children() {
  CommandJournal j;
  j.received(group(9, 1), 0);
  j.sent(9, 10, 5, 5);
  j.add_children(9, 2);
  j.group_done(9, 2010, 3, 0, false);
  const JournalEntry *e = j.find(9);
  TEST_ASSERT_EQUAL(Outcome::Partial, e->outcome);
  TEST_ASSERT_EQUAL_UINT8(5, e->tracked);
  TEST_ASSERT_EQUAL_UINT8(3, e->reached);
  TEST_ASSERT_EQUAL_UINT8(2, e->children);
}

void test_a_group_every_member_reached_is_confirmed() {
  CommandJournal j;
  j.received(group(9, 1), 0);
  j.sent(9, 10, 2, 2);
  j.group_done(9, 2010, 2, 0, false);
  TEST_ASSERT_EQUAL(Outcome::Confirmed, j.find(9)->outcome);
}

void test_a_group_cut_by_the_session_end_says_so() {
  CommandJournal j;
  j.received(group(9, 1), 0);
  j.sent(9, 10, 4, 4);
  j.group_done(9, 900, 1, 0, true);
  j.add_children(9, 3);  // its members are held for the next session after it ended
  TEST_ASSERT_EQUAL(Outcome::SessionEnded, j.find(9)->outcome);
  TEST_ASSERT_EQUAL_UINT8(3, j.find(9)->children);
}

void test_a_member_command_names_its_group() {
  CommandJournal j;
  Command c = light(12, 4, true);
  c.parent = 9;
  c.source = Command::Source::Fallback;
  j.received(c, 0);
  TEST_ASSERT_EQUAL_UINT32(9, j.find(12)->parent);
  TEST_ASSERT_EQUAL(Command::Source::Fallback, j.find(12)->source);
}

// Members a newer command took over are not counted as reached, and a group they account for is
// replaced, not confirmed.
void test_a_group_whose_misses_went_to_newer_commands_is_replaced() {
  CommandJournal j;
  j.received(group(9, 1), 0);
  j.sent(9, 10, 3, 3);
  j.group_done(9, 2010, 1, 2, false);
  TEST_ASSERT_EQUAL(Outcome::Replaced, j.find(9)->outcome);
  TEST_ASSERT_EQUAL_UINT8(1, j.find(9)->reached);
  j.received(group(10, 1), 0);
  j.sent(10, 10, 3, 3);
  j.group_done(10, 2010, 1, 1, false);  // one replaced, one missed
  TEST_ASSERT_EQUAL(Outcome::Partial, j.find(10)->outcome);
}

void test_replaced_records_what_was_reached() {
  CommandJournal j;
  j.received(group(9, 1), 0);
  j.sent(9, 10, 2, 1);
  j.replaced(9, 300, 1);
  TEST_ASSERT_EQUAL(Outcome::Replaced, j.find(9)->outcome);
  TEST_ASSERT_EQUAL_UINT8(1, j.find(9)->reached);
}

static Command from(uint32_t ticket, Command::Source source) {
  Command c = light(ticket, 1, true);
  c.source = source;
  return c;
}

// Home Assistant's finished commands go first: an agent's ticket outlives them.
void test_an_api_ticket_outlives_finished_commands_from_elsewhere() {
  CommandJournal j;
  j.received(from(1, Command::Source::Web), 0);
  for (uint32_t t = 2; t <= kJournalEntries; t++) {
    j.received(from(t, Command::Source::Mqtt), t);
    j.finish(t, Outcome::Sent, t);
  }
  j.received(from(kJournalEntries + 1, Command::Source::Mqtt), 99);
  TEST_ASSERT_NOT_NULL(j.find(1));
  TEST_ASSERT_NULL(j.find(2));
  TEST_ASSERT_NOT_NULL(j.find(3));
}

// An All command's members, one per light, cannot push the All command out.
void test_a_groups_members_never_push_out_the_group() {
  CommandJournal j;
  j.received(group(1, 0), 0);
  j.finish(1, Outcome::Partial, 10);
  for (uint32_t t = 2; t <= kJournalEntries + 10; t++) {
    Command c = from(t, Command::Source::Fallback);
    c.parent = 1;
    j.received(c, t);
  }
  TEST_ASSERT_NOT_NULL(j.find(1));
  TEST_ASSERT_EQUAL_UINT8(kJournalEntries, j.count());
}

void test_the_oldest_entry_makes_room_and_is_forgotten() {
  CommandJournal j;
  for (uint32_t t = 1; t <= kJournalEntries + 3; t++) j.received(light(t, 1, true), t);
  TEST_ASSERT_EQUAL_UINT8(kJournalEntries, j.count());
  TEST_ASSERT_NULL(j.find(1));
  TEST_ASSERT_NULL(j.find(3));
  TEST_ASSERT_NOT_NULL(j.find(4));
  TEST_ASSERT_EQUAL_UINT32(4, j.at(0).ticket);
  TEST_ASSERT_EQUAL_UINT32(kJournalEntries + 3, j.at(kJournalEntries - 1).ticket);
  j.sent(1, 99, 1, 1);  // an event for an evicted ticket changes nothing
  TEST_ASSERT_NULL(j.find(1));
}

void test_ticket_zero_is_never_found() {
  CommandJournal j;
  j.received(light(0, 1, true), 0);
  TEST_ASSERT_NULL(j.find(0));
}

void test_every_outcome_has_a_name() {
  for (uint8_t o = 0; o <= static_cast<uint8_t>(Outcome::Refused); o++) {
    TEST_ASSERT_NOT_EQUAL(0, strcmp("unknown", outcome_name(static_cast<Outcome>(o))));
  }
  TEST_ASSERT_FALSE(is_final(Outcome::Held));
  TEST_ASSERT_FALSE(is_final(Outcome::Awaiting));
  TEST_ASSERT_TRUE(is_final(Outcome::Confirmed));
  TEST_ASSERT_TRUE(is_final(Outcome::Refused));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_a_new_ticket_is_held_with_what_it_asked);
  RUN_TEST(test_a_written_light_awaits_then_confirms_with_its_latency);
  RUN_TEST(test_nothing_to_track_is_final_as_sent);
  RUN_TEST(test_every_unit_already_there_is_final_as_already);
  RUN_TEST(test_the_first_final_outcome_stands);
  RUN_TEST(test_a_failed_write_stays_held_and_is_counted);
  RUN_TEST(test_a_group_with_misses_is_partial_with_its_children);
  RUN_TEST(test_a_group_every_member_reached_is_confirmed);
  RUN_TEST(test_a_group_cut_by_the_session_end_says_so);
  RUN_TEST(test_a_member_command_names_its_group);
  RUN_TEST(test_a_group_whose_misses_went_to_newer_commands_is_replaced);
  RUN_TEST(test_replaced_records_what_was_reached);
  RUN_TEST(test_an_api_ticket_outlives_finished_commands_from_elsewhere);
  RUN_TEST(test_a_groups_members_never_push_out_the_group);
  RUN_TEST(test_the_oldest_entry_makes_room_and_is_forgotten);
  RUN_TEST(test_ticket_zero_is_never_found);
  RUN_TEST(test_every_outcome_has_a_name);
  return UNITY_END();
}
