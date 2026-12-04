// The watchapp's queue of commands to the phone, as plain C (no Pebble calls) so tests/send_queue_test.c runs the decisions on the
// host. Every message the watch sends goes through this one queue: commands, list requests, the hello polls and the skip presses.
//
// One entry is one message with one sequence id (Seq). The entries go out in order, one at a time: only the oldest entry is handed
// to the outbox, and the next one waits until the oldest is taken by the phone (outbox sent) or given up on.
//
// A refusal (the phone app is not running yet, the outbox is busy, the link dropped) is retried until SEND_GRACE_MS after the
// entry was created (send_retry.h). After that the entry is dropped, the caller shows the error, and every skip that was not handed
// to the outbox yet is dropped as well: a press the phone never took is not applied much later.
//
// Skip presses (Up is back, Down is forward) are counted. A press joins the NEWEST entry when that entry is a skip that has not been
// handed to the outbox yet: the presses made while the phone is busy become one message whose count (key Count) is the net of the
// presses (back negative). Once an entry has been handed to the outbox it is frozen, because the phone may already have it under its
// Seq: its count never changes, and presses after that start a new entry behind it. A press only joins the newest entry, so the
// order against play, pause and the other commands is kept.
#ifndef SEND_QUEUE_H
#define SEND_QUEUE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "send_retry.h"

#define SEND_QUEUE_MAX 16
// A count goes in one byte (key Count): a skip message stands for at most this many presses
#define SEND_SKIP_MAX 255

typedef struct {
  bool used;
  bool is_skip;       // a skip message: `count` is the net of its presses (negative is back, positive forward)
  bool attempted;     // handed to the outbox at least once: frozen, the phone may have it
  bool in_flight;     // the outbox took it and has not reported it sent or failed yet
  bool waiting;       // refused: waiting for its retry
  uint16_t seq;       // the sequence id the message goes with
  uint32_t order;     // enqueue order: the oldest entry goes first
  uint32_t pressed_ms;  // when the entry was created (its first press): the grace period counts from here
  int count;          // skip entries only
} SendEntry;

typedef struct {
  SendEntry e[SEND_QUEUE_MAX];
  uint16_t last_seq;
  uint32_t next_order;
} SendQueue;

static inline void sq_init(SendQueue *q) {
  memset(q, 0, sizeof(*q));
}

// The newest used entry, or -1
static inline int sq_tail(const SendQueue *q) {
  int best = -1;
  for (int i = 0; i < SEND_QUEUE_MAX; i++) {
    if (q->e[i].used && (best < 0 || q->e[i].order > q->e[best].order)) best = i;
  }
  return best;
}

// The oldest used entry, or -1
static inline int sq_head(const SendQueue *q) {
  int best = -1;
  for (int i = 0; i < SEND_QUEUE_MAX; i++) {
    if (q->e[i].used && (best < 0 || q->e[i].order < q->e[best].order)) best = i;
  }
  return best;
}

// The entry with this sequence id, or -1
static inline int sq_find_seq(const SendQueue *q, uint16_t seq) {
  for (int i = 0; i < SEND_QUEUE_MAX; i++) {
    if (q->e[i].used && q->e[i].seq == seq) return i;
  }
  return -1;
}

// The entry to hand to the outbox now, or -1. Only the oldest entry goes, and only when nothing is in flight and it is not waiting
// for its retry: a later command never overtakes an earlier one.
static inline int sq_next(const SendQueue *q) {
  int h = sq_head(q);
  if (h < 0 || q->e[h].in_flight || q->e[h].waiting) return -1;
  return h;
}

// The number of presses in a skip entry, and whether they are back presses
static inline int sq_presses(const SendEntry *e) {
  return e->count < 0 ? -e->count : e->count;
}
static inline bool sq_is_back(const SendEntry *e) {
  return e->count < 0;
}

// A new entry for a command. Its sequence id is the next one (1, 2, ...). -1 when every slot is in use.
static inline int sq_push(SendQueue *q, uint32_t now_ms) {
  int slot = -1;
  for (int i = 0; i < SEND_QUEUE_MAX; i++) {
    if (!q->e[i].used) {
      slot = i;
      break;
    }
  }
  if (slot < 0) return -1;
  SendEntry *e = &q->e[slot];
  memset(e, 0, sizeof(*e));
  e->used = true;
  e->seq = send_next_seq(q->last_seq);
  q->last_seq = e->seq;
  e->order = q->next_order++;
  e->pressed_ms = now_ms;
  return slot;
}

// A skip press: step is -1 for back (Up) and +1 for forward (Down). Joins the newest entry when that is a skip not yet handed to the
// outbox (the count is the net, and a net of zero removes the entry: nothing is sent for it), otherwise starts a new skip entry.
// Returns the entry's slot, -1 when no slot is free (the press is refused: the caller shows the error), or -2 when the presses
// netted out to nothing.
static inline int sq_press_skip(SendQueue *q, int step, uint32_t now_ms) {
  int t = sq_tail(q);
  if (t >= 0 && q->e[t].is_skip && !q->e[t].attempted) {
    int next = q->e[t].count + step;
    if (next >= -SEND_SKIP_MAX && next <= SEND_SKIP_MAX) {
      if (next == 0) {
        q->e[t].used = false;
        return -2;
      }
      q->e[t].count = next;
      return t;
    }
  }
  int slot = sq_push(q, now_ms);
  if (slot < 0) return -1;
  q->e[slot].is_skip = true;
  q->e[slot].count = step;
  return slot;
}

// The entry is handed to the outbox: from now on it is frozen (its count and sequence id never change)
static inline void sq_attempt(SendQueue *q, int slot) {
  q->e[slot].attempted = true;
}

// The outbox accepted the entry: it is in flight until it is reported sent or failed
static inline void sq_sent(SendQueue *q, int slot) {
  q->e[slot].in_flight = true;
  q->e[slot].waiting = false;
}

// The retry of a refused entry is due
static inline void sq_retry_due(SendQueue *q, int slot) {
  q->e[slot].waiting = false;
}

// The entry was refused, or failed in flight (the phone may or may not have it: the same Seq and count go again). Returns the wait
// before the next try, or -1 when the grace period is over: then the entry is dropped, and so is every skip not handed to the outbox
// yet. The caller shows the error.
static inline int32_t sq_refused(SendQueue *q, int slot, uint32_t now_ms, uint32_t grace_ms, uint32_t retry_ms) {
  SendEntry *e = &q->e[slot];
  e->in_flight = false;
  int32_t wait = send_retry_wait(send_elapsed_ms(now_ms, e->pressed_ms), grace_ms, retry_ms);
  if (wait < 0) {
    e->used = false;
    for (int i = 0; i < SEND_QUEUE_MAX; i++) {
      if (q->e[i].used && q->e[i].is_skip && !q->e[i].attempted) q->e[i].used = false;
    }
    return -1;
  }
  e->waiting = true;
  return wait;
}

// The phone took the message with this Seq (outbox sent): it is done and released. Returns its slot, or -1 when no entry has it.
static inline int sq_taken(SendQueue *q, uint16_t seq) {
  int slot = sq_find_seq(q, seq);
  if (slot >= 0) q->e[slot].used = false;
  return slot;
}

#endif
