// Host tests for src/c/send_queue.h: the watch's one queue of messages to the phone. Run: sh tests/run_tests.sh
#include <stdio.h>
#include <stdlib.h>

#include "../src/c/send_queue.h"

static int failures = 0;

#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #cond); \
      failures++;                                                      \
    }                                                                  \
  } while (0)

// The outbox is busy: an entry is handed over and refused
static int refuse(SendQueue *q, int slot, uint32_t now) {
  sq_attempt(q, slot);
  return (int)sq_refused(q, slot, now, SEND_GRACE_MS, SEND_RETRY_MS);
}

// The message with a slot is accepted by the outbox and then reported sent (the phone has it)
static void deliver(SendQueue *q, int slot) {
  sq_attempt(q, slot);
  sq_sent(q, slot);
  CHECK(sq_taken(q, q->e[slot].seq) == slot);
}

// Six fast presses while the outbox is busy: the first is refused and waits for its retry; the next five join one message (the
// next one), so six presses make two messages with counts 1 and 5, in that order, and none is lost
static void test_six_presses_outbox_busy(void) {
  SendQueue q;
  sq_init(&q);
  int first = sq_press_skip(&q, -1, 0);
  CHECK(first >= 0);
  CHECK(sq_next(&q) == first);
  CHECK(refuse(&q, first, 0) == SEND_RETRY_MS);
  CHECK(sq_next(&q) == -1);  // waiting for the retry: nothing goes past it
  int second = -1;
  for (int i = 0; i < 5; i++) {
    int s = sq_press_skip(&q, -1, (uint32_t)(10 * (i + 1)));
    CHECK(s >= 0);
    if (second < 0) second = s;
    CHECK(s == second);  // all five land in one entry
  }
  CHECK(second != first);
  CHECK(q.e[first].count == -1);
  CHECK(q.e[second].count == -5);
  CHECK(q.e[first].attempted);
  CHECK(!q.e[second].attempted);  // still open: the next message

  // The retry comes, the outbox takes it, the phone has it; then the next message goes with its count of 5
  sq_retry_due(&q, first);
  CHECK(sq_next(&q) == first);
  deliver(&q, first);
  CHECK(sq_next(&q) == second);
  deliver(&q, second);
  CHECK(sq_next(&q) == -1);
}

// A failure, then success: the same Seq and count go again; presses meanwhile go to the next message
static void test_failure_then_success(void) {
  SendQueue q;
  sq_init(&q);
  int a = sq_press_skip(&q, 1, 0);
  uint16_t seq = q.e[a].seq;
  sq_attempt(&q, a);
  sq_sent(&q, a);  // the outbox took it
  CHECK(sq_next(&q) == -1);  // in flight
  // The outbox reports it failed: the phone may or may not have it
  CHECK(sq_refused(&q, a, 300, SEND_GRACE_MS, SEND_RETRY_MS) == SEND_RETRY_MS);
  int b = sq_press_skip(&q, 1, 350);  // a press while the retry waits
  CHECK(b != a);
  CHECK(q.e[a].count == 1);  // the frozen message keeps its count
  CHECK(q.e[b].count == 1);
  CHECK(q.e[a].seq == seq);
  sq_retry_due(&q, a);
  CHECK(sq_next(&q) == a);
  CHECK(q.e[a].seq == seq && q.e[a].count == 1);  // the retry is the same message
  deliver(&q, a);
  CHECK(sq_next(&q) == b);
}

// An ack lost: the phone took the message but the watch was told it failed. The retry carries the same Seq and count, so the phone
// (which ignores a repeated Seq) does it once. Here: the same entry is sent again with the same Seq and count.
static void test_lost_ack_same_message(void) {
  SendQueue q;
  sq_init(&q);
  int a = sq_press_skip(&q, -1, 0);
  int b = sq_press_skip(&q, -1, 5);
  CHECK(b == a);  // the unsent press joins the entry while it has not been handed over
  sq_attempt(&q, a);
  sq_sent(&q, a);
  CHECK(sq_refused(&q, a, 100, SEND_GRACE_MS, SEND_RETRY_MS) == SEND_RETRY_MS);
  uint16_t seq = q.e[a].seq;
  int sign = q.e[a].count;
  sq_retry_due(&q, a);
  CHECK(sq_next(&q) == a);
  CHECK(q.e[a].seq == seq && q.e[a].count == sign);
  sq_sent(&q, a);
  CHECK(sq_taken(&q, seq) == a);
  CHECK(sq_find_seq(&q, seq) == -1);
}

// Phone absent beyond the grace period: the error is reported (refused returns -1), the entry is dropped, and presses not yet handed
// over are dropped too, so nothing is applied much later
static void test_phone_absent_beyond_grace(void) {
  SendQueue q;
  sq_init(&q);
  int a = sq_press_skip(&q, -1, 0);
  uint32_t t = 0;
  CHECK(refuse(&q, a, t) == SEND_RETRY_MS);
  // presses while the retries go on
  int p = -1;
  for (t = 500; t < SEND_GRACE_MS; t += SEND_RETRY_MS) {
    if (t == 1000) p = sq_press_skip(&q, -1, t);
    sq_retry_due(&q, a);
    sq_attempt(&q, a);
    int32_t wait = sq_refused(&q, a, t, SEND_GRACE_MS, SEND_RETRY_MS);
    if (wait < 0) break;
    CHECK(wait > 0);
  }
  CHECK(p >= 0);
  // The last try at the end of the grace period: refused, so given up
  sq_retry_due(&q, a);
  CHECK(sq_refused(&q, a, SEND_GRACE_MS, SEND_GRACE_MS, SEND_RETRY_MS) == -1);
  for (int i = 0; i < SEND_QUEUE_MAX; i++) CHECK(!q.e[i].used);
  CHECK(sq_next(&q) == -1);
}

// Back and forward net out: an open message of one back and one forward is nothing, and nothing is sent. Back presses sent and in
// flight are not netted with a forward press: the forward is a new message behind them.
static void test_back_forward_netting(void) {
  SendQueue q;
  sq_init(&q);
  int a = sq_press_skip(&q, -1, 0);
  CHECK(sq_press_skip(&q, 1, 5) == -2);  // netted to nothing
  for (int i = 0; i < SEND_QUEUE_MAX; i++) CHECK(!q.e[i].used);
  // now a back press in flight, then forward and back: forward is one message, back then cancels it
  sq_attempt(&q, a = sq_press_skip(&q, -1, 10));
  sq_sent(&q, a);
  int f = sq_press_skip(&q, 1, 20);
  CHECK(f != a);
  CHECK(q.e[f].count == 1);
  CHECK(sq_press_skip(&q, -1, 30) == -2);  // nets out with the open forward
  CHECK(q.e[a].count == -1);
  CHECK(sq_next(&q) == -1);  // a is in flight
}

// A play/pause between presses keeps the order: the presses before it are one message, the presses after it another
static void test_order_with_other_commands(void) {
  SendQueue q;
  sq_init(&q);
  int a = sq_press_skip(&q, 1, 0);
  sq_attempt(&q, a);
  sq_sent(&q, a);  // a is in flight, so the next entries wait
  int b = sq_press_skip(&q, 1, 10);  // open
  int play = sq_push(&q, 20);
  CHECK(play >= 0);
  int c = sq_press_skip(&q, -1, 30);  // the newest is play: a new message after it, not a join with b
  CHECK(c != b && c != play);
  CHECK(q.e[b].count == 1);
  CHECK(q.e[c].count == -1);
  // delivery order is a, b, play, c
  deliver(&q, a);
  CHECK(sq_next(&q) == b);
  deliver(&q, b);
  CHECK(sq_next(&q) == play);
  deliver(&q, play);
  CHECK(sq_next(&q) == c);
}

// The count of one message is one byte: at the limit, a new message starts
static void test_count_limit(void) {
  SendQueue q;
  sq_init(&q);
  int a = sq_press_skip(&q, 1, 0);
  sq_attempt(&q, a);
  sq_sent(&q, a);
  int b = -1;
  for (int i = 0; i < SEND_SKIP_MAX; i++) {
    int s = sq_press_skip(&q, 1, 1);
    if (b < 0) b = s;
    CHECK(s == b);
  }
  CHECK(q.e[b].count == SEND_SKIP_MAX);
  int c = sq_press_skip(&q, 1, 2);
  CHECK(c != b);
  CHECK(q.e[c].count == 1);
}

// Sequence ids: 1, 2, ... never 0, and each message has its own
static void test_seq_unique(void) {
  SendQueue q;
  sq_init(&q);
  int a = sq_push(&q, 0);
  int b = sq_push(&q, 0);
  CHECK(q.e[a].seq == 1 && q.e[b].seq == 2);
  CHECK(sq_find_seq(&q, 2) == b);
  CHECK(sq_taken(&q, 1) == a);
  CHECK(sq_find_seq(&q, 2) == b);  // releasing one never releases another
}

int main(void) {
  test_six_presses_outbox_busy();
  test_failure_then_success();
  test_lost_ack_same_message();
  test_phone_absent_beyond_grace();
  test_back_forward_netting();
  test_order_with_other_commands();
  test_count_limit();
  test_seq_unique();
  if (failures) {
    fprintf(stderr, "%d check(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  printf("send_queue: all checks passed\n");
  return EXIT_SUCCESS;
}
