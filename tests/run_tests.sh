#!/bin/sh
# Host-side tests for the watchapp's plain C logic (no Pebble SDK needed). Run from anywhere: sh tests/run_tests.sh
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
cc -std=c99 -Wall -Wextra -Werror -o "$out/send_retry_test" "$here/send_retry_test.c"
"$out/send_retry_test"
rm -rf "$out"
