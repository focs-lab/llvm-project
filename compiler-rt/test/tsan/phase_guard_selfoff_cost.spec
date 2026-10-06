# phase_guard_selfoff_cost.c: the pool's workers wait on cv under m; the busy
# build's worker spins on pending; the watcher (WATCH) stores wready and spins
# on wflag. All keep the waiting thread quiet.
park-cond cv m
park-atomic pending
park-atomic wready
park-atomic wflag
