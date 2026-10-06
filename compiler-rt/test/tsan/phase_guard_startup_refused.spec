# phase_guard_startup_refused.c: the worker's stop flag. Its start routine is not
# named: it is attested only if its start-up region passes as it stands.
park-atomic t_stop
