// The rules for a command the phone did not take: how long to keep trying, and the sequence id that lets the phone ignore a
// command it already did. Plain C with no Pebble calls, so tests/send_retry_test.c runs them on the host.
#ifndef SEND_RETRY_H
#define SEND_RETRY_H

#include <stdbool.h>
#include <stdint.h>

// A press the phone refuses (the phone app is not running yet, or the outbox is busy) is tried again quietly until this long
// after the press. The owner saw the phone connect about 1 s after the error, so the app's cold start is a few seconds at most;
// 8 s leaves room for a slow start (the phone's JS core loads at the start) and still reports an absent phone within 8 s.
#define SEND_GRACE_MS 8000
// Between two tries of the same command
#define SEND_RETRY_MS 500

// How long to wait before the next try of a command pressed `elapsed_ms` ago. -1 when the grace period is over: the caller
// then shows the error. The last wait is cut short so the final try lands on the grace period's end.
static inline int32_t send_retry_wait(uint32_t elapsed_ms, uint32_t grace_ms, uint32_t retry_ms) {
  if (elapsed_ms >= grace_ms) {
    return -1;
  }
  uint32_t left = grace_ms - elapsed_ms;
  return (int32_t)(left < retry_ms ? left : retry_ms);
}

// The sequence id of the next command: 1, 2, ... 65535, then 1 again. 0 means "no id", so it is never used.
static inline uint16_t send_next_seq(uint16_t last) {
  uint16_t next = (uint16_t)(last + 1);
  return next == 0 ? 1 : next;
}

// Elapsed time between two millisecond counts, correct across the 32-bit wrap
static inline uint32_t send_elapsed_ms(uint32_t now_ms, uint32_t pressed_ms) {
  return now_ms - pressed_ms;
}

#endif
