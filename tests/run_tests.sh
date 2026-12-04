#!/bin/sh
# Host-side tests for the watchapp's plain C logic (no Pebble SDK needed). Run from anywhere: sh tests/run_tests.sh
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
for t in send_retry_test send_queue_test; do
  cc -std=c99 -Wall -Wextra -Werror -o "$out/$t" "$here/$t.c"
  "$out/$t"
done
rm -rf "$out"
