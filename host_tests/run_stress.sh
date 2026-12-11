#!/bin/sh
# T-06-05 host pure-logic stress (not hardware acceptance).
set -e
cd "$(dirname "$0")/.."
cc -std=c11 -Wall -Wextra -Werror -O2 \
  -Ihost_tests/stubs \
  -Icomponents/board_config/include \
  -Icomponents/net_manager/include \
  -Icomponents/audio_engine \
  -Icomponents/audio_engine/include \
  -Icomponents/sensor_hub/include \
  host_tests/stress_t0605.c \
  components/board_config/seq_record.c \
  components/sensor_hub/sgp41_warn.c \
  -o /tmp/xiaozhi_stress_t0605
/tmp/xiaozhi_stress_t0605
