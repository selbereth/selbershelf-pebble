// Host tests for src/c/send_retry.h. Run: sh tests/run_tests.sh
#include <stdio.h>
#include <stdlib.h>

#include "../src/c/send_retry.h"

static int failures = 0;

#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #cond); \
      failures++;                                                      \
    }                                                                  \
  } while (0)

int main(void) {
  // A press at once: the first retry comes after one retry interval
  CHECK(send_retry_wait(0, SEND_GRACE_MS, SEND_RETRY_MS) == SEND_RETRY_MS);
  CHECK(send_retry_wait(1000, SEND_GRACE_MS, SEND_RETRY_MS) == SEND_RETRY_MS);

  // The last wait is cut short so the last try lands on the end of the grace period
  CHECK(send_retry_wait(SEND_GRACE_MS - 200, SEND_GRACE_MS, SEND_RETRY_MS) == 200);
  CHECK(send_retry_wait(SEND_GRACE_MS - 1, SEND_GRACE_MS, SEND_RETRY_MS) == 1);

  // From the end of the grace period on, give up (the error is shown)
  CHECK(send_retry_wait(SEND_GRACE_MS, SEND_GRACE_MS, SEND_RETRY_MS) == -1);
  CHECK(send_retry_wait(SEND_GRACE_MS + 5000, SEND_GRACE_MS, SEND_RETRY_MS) == -1);

  // The grace period is at least several seconds, so a cold start of the phone app fits in it
  CHECK(SEND_GRACE_MS >= 5000);

  // Walking a whole grace period in waits adds up to exactly the grace period, and then gives up
  {
    uint32_t t = 0;
    int tries = 0;
    for (;;) {
      int32_t wait = send_retry_wait(t, SEND_GRACE_MS, SEND_RETRY_MS);
      if (wait < 0) break;
      CHECK(wait > 0);
      t += (uint32_t)wait;
      tries++;
      if (tries > 100) break;
    }
    CHECK(t == SEND_GRACE_MS);
    CHECK(tries == SEND_GRACE_MS / SEND_RETRY_MS);
  }

  // Elapsed time is right across the 32-bit wrap of the millisecond counter
  CHECK(send_elapsed_ms(1500, 1000) == 500);
  CHECK(send_elapsed_ms(10, 0xFFFFFFF0u) == 26);

  // Sequence ids: count up from 1, never 0, wrap to 1 after 65535
  CHECK(send_next_seq(0) == 1);
  CHECK(send_next_seq(1) == 2);
  CHECK(send_next_seq(65534) == 65535);
  CHECK(send_next_seq(65535) == 1);

  if (failures) {
    fprintf(stderr, "%d check(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  printf("send_retry: all checks passed\n");
  return EXIT_SUCCESS;
}
