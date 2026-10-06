# phase_guard_r2_phase2.c: the worker's recursive mutex, the atomic y and the
# worker's start routine (as phase_guard_startup_latch.spec). Both modules are
# built with this spec.
park-mutex rm
park-atomic y
start-routine t_main
