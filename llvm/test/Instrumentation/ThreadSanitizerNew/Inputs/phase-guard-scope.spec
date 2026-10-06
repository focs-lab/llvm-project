# Phase guard spec for phase-guard-scope.ll: a bio-style worker, its job list,
# a returning signal handler and the excluded members it touches.
park-cond bio_cond bio_mutex
start-routine bio_main
lock-scoped bio_jobs bio_mutex
lock-scoped bio_pending bio_mutex
lock-scoped-helper listAddNodeTail 0
fresh listCreate
startup-helper setAffinity
handler onShutdown
handler logFromHandler
exclude-all srv.shutdown @4:4
exclude-all srv.lastsig @16:4
exclude-writes srv.loading @8:4
exclude-writes srv.logfile @24:8
exclude-writes srv.verbosity @32:4
exclude-writes srv.cpulist @40:8
config-table static_configs @0
