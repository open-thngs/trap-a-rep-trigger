#!/bin/sh
# Builds and runs the host unit tests (needs gcc).
set -e
cd "$(dirname "$0")"
mkdir -p build
gcc -std=c17 -Wall -Wextra -Werror -I../../components/rt_detector/include -I../../components/rt_config/include \
    -I../../components/rt_events/include \
    test_main.c ../../components/rt_detector/detector.c ../../components/rt_config/config_table.c \
    ../../components/rt_events/events_time.c -lm -o build/test
./build/test
