# Host tests

`./host_tests/run_stress.sh` builds and runs the T-06-05 pure-logic
long-run simulation (`stress_t0605.c`): 200-day archive/EEPROM-full
behaviour, 100k-record partial-ACK drain with lost-ACK dedup,
pre-roll/recorder ring overflow, and 7-day SGP41 warning timing.
Deterministic; no ESP-IDF needed. This proves logic only — the
hardware acceptance steps are in `../ACCEPTANCE_CHECKLIST.md` and
remain pending until run on device.
