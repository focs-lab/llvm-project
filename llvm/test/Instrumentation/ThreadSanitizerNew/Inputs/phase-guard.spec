# Phase guard spec for phase-guard*.ll: an I/O-thread handshake as Redis's.
# Registered objects: their atomic and sync accesses keep a quiet thread quiet,
# and the main thread's plain accesses to them keep their checks.
park-atomic io_pending
park-mutex io_mutex
# srv is only declared in the test module: the numbers stand for the members.
exclude-all srv.shutdown @4:4
exclude-writes srv.loading @8:4
latch-function enable_watchdog
# A bio-style worker: waits on a cond; its job list is touched only under the
# cond's mutex; the runtime counts it from its first release (start-routine).
park-cond bio_cond bio_mutex
start-routine bio_main
lock-scoped bio_jobs bio_mutex
