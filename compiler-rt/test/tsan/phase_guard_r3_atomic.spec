# phase_guard_r3_atomic_hole.c (a copy of phase_guard_atomic.spec): the word the quiet thread loads atomically is a
# registered object, so that load keeps it quiet and only the plain read of the same word can end its quiet period.
park-atomic word
