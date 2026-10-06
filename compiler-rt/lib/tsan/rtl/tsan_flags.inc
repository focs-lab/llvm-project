//===-- tsan_flags.inc ------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// TSan runtime flags.
//
//===----------------------------------------------------------------------===//
#ifndef TSAN_FLAG
# error "Define TSAN_FLAG prior to including this file!"
#endif

// TSAN_FLAG(Type, Name, DefaultValue, Description)
// See COMMON_FLAG in sanitizer_flags.inc for more details.

TSAN_FLAG(bool, enable_annotations, true,
          "Enable dynamic annotations, otherwise they are no-ops.")
// Suppress a race report if we've already output another race report
// with the same stack.
TSAN_FLAG(bool, suppress_equal_stacks, true,
          "Suppress a race report if we've already output another race report "
          "with the same stack.")
TSAN_FLAG(bool, report_bugs, true,
          "Turns off bug reporting entirely (useful for benchmarking).")
TSAN_FLAG(bool, report_thread_leaks, true, "Report thread leaks at exit?")
TSAN_FLAG(bool, report_destroy_locked, true,
          "Report destruction of a locked mutex?")
TSAN_FLAG(bool, report_mutex_bugs, true,
          "Report incorrect usages of mutexes and mutex annotations?")
TSAN_FLAG(bool, report_signal_unsafe, true,
          "Report violations of async signal-safety "
          "(e.g. malloc() call from a signal handler).")
TSAN_FLAG(bool, report_atomic_races, true,
          "Report races between atomic and plain memory accesses.")
TSAN_FLAG(
    bool, force_seq_cst_atomics, false,
    "If set, all atomics are effectively sequentially consistent (seq_cst), "
    "regardless of what user actually specified.")
TSAN_FLAG(bool, force_background_thread, false,
          "If set, eagerly launch a background thread for memory reclamation "
          "instead of waiting for a user call to pthread_create.")
TSAN_FLAG(bool, halt_on_error, false, "Exit after first reported error.")
TSAN_FLAG(int, atexit_sleep_ms, 1000,
          "Sleep in main thread before exiting for that many ms "
          "(useful to catch \"at exit\" races).")
TSAN_FLAG(const char *, profile_memory, "",
          "If set, periodically write memory profile to that file.")
TSAN_FLAG(int, flush_memory_ms, 0, "Flush shadow memory every X ms.")
TSAN_FLAG(int, flush_symbolizer_ms, 5000, "Flush symbolizer caches every X ms.")
TSAN_FLAG(
    int, memory_limit_mb, 0,
    "Resident memory limit in MB to aim at."
    "If the process consumes more memory, then TSan will flush shadow memory.")
TSAN_FLAG(bool, stop_on_start, false,
          "Stops on start until __tsan_resume() is called (for debugging).")
TSAN_FLAG(bool, running_on_valgrind, false,
          "Controls whether RunningOnValgrind() returns true or false.")
TSAN_FLAG(
    uptr, history_size, 0,
    "Per-thread history size,"
    " controls how many extra previous memory accesses are remembered per thread.")
TSAN_FLAG(int, io_sync, 1,
          "Controls level of synchronization implied by IO operations. "
          "0 - no synchronization "
          "1 - reasonable level of synchronization (write->read)"
          "2 - global synchronization of all IO operations.")
TSAN_FLAG(bool, die_after_fork, true,
          "Die after multi-threaded fork if the child creates new threads.")
TSAN_FLAG(const char *, suppressions, "", "Suppressions file name.")
TSAN_FLAG(bool, ignore_interceptors_accesses, SANITIZER_APPLE ? true : false,
          "Ignore reads and writes from all interceptors.")
TSAN_FLAG(bool, ignore_noninstrumented_modules, SANITIZER_APPLE ? true : false,
          "Interceptors should only detect races when called from instrumented "
          "modules.")
TSAN_FLAG(bool, shared_ptr_interceptor, true,
          "Track atomic reference counting in libc++ shared_ptr and weak_ptr.")
TSAN_FLAG(bool, print_full_thread_history, false,
          "If set, prints thread creation stacks for the threads involved in "
          "the report and their ancestors up to the main thread.")
#if TSAN_REX_FILTER
TSAN_FLAG(bool, enable_filter, false,
          "If set, we use 'ReX' filter to filter out redundancy.")
#endif
#if TSAN_EVICTION_STATS
TSAN_FLAG(bool, print_evictions, false,
          "Print shadow-cell eviction counters at exit.")
TSAN_FLAG(const char *, evict_watch, "",
          "Application addresses joined by '+'; evictions on their 8-byte "
          "granules are counted separately (total/uncovered/plain) and "
          "printed with print_evictions.")
TSAN_FLAG(bool, trace_evictions, false,
          "Print every eviction of a concurrent access of another thread "
          "(address, evicting tid, evicted sid/epoch).")
#endif
TSAN_FLAG(bool, dynstc_rt, false,
          "Skip plain memory-access checks while the thread is the only live "
          "thread and every other thread's accesses happen before its own: "
          "from the start of main until it creates a thread, and after the "
          "acquiring join that leaves it the only one (runtime DynSTC).")
TSAN_FLAG(bool, phase_guard, false,
          "Phase guard (quiet-thread mode): the main thread skips its plain "
          "checks while every other live thread is quiet (released since its "
          "last recorded access) and acknowledged; code built with "
          "-tsan-phase-guard-spec or -tsan-phase-quiet-words registers the "
          "objects and attests the functions. Off: the __tsan_phase_* entries "
          "do nothing.")
TSAN_FLAG(bool, phase_guard_ranges, false,
          "With phase_guard: while the main thread skips its plain checks, "
          "it also skips its range checks (compiler ranges and the range "
          "interceptors) unless the range overlaps a registered object: "
          "kinds 1-4, or kind 5 for a write. Honoured only if every module "
          "was built with -tsan-phase-register-excluded and none was "
          "initialized after a thread was created, outside dlopen.")
TSAN_FLAG(int, phase_guard_selfoff_ms, 1000,
          "With phase_guard: if the main thread has begun no skip interval "
          "this many milliseconds after the first thread creation, the mode "
          "turns itself off (a latch, cause self-off) and its hooks return "
          "at once. 0: never. Independently of this flag, the hooks also go "
          "off after a latch of any other cause (except no-quiet-words) if "
          "the main thread has begun no skip interval since the first "
          "thread creation. The window of the cost test "
          "(phase_guard_selfoff_cost_ns).")
TSAN_FLAG(int, phase_guard_selfoff_cost_ns, 300,
          "With phase_guard and phase_guard_selfoff_ms: over each window of "
          "that length, the main thread's CPU time while it may skip, divided "
          "by the quiet periods the other threads began; two consecutive "
          "windows with at least 1000 periods per second below this many "
          "nanoseconds turn the mode off (a latch, cause self-off-cost), once the main "
          "thread's bit is clear; its hooks stay on, taking their latched exits. "
          "0: never.")
TSAN_FLAG(bool, phase_guard_stats, false,
          "With phase_guard: print one line at exit (skip intervals, quiet "
          "periods begun and ended, global resets and the first one's time, "
          "the latch, violations).")
TSAN_FLAG(const char *, phase_guard_test_mutant, "",
          "Tests only, UNSOUND: with phase_guard, no-ack sets the main "
          "thread's bit without the acknowledgement; no-unpark-check drops "
          "the quiet-end check and its report; refuse-move-epoch refuses "
          "every epoch move; "
          "no-end-waiver refuses them and keeps the start-up waiver where "
          "__tsan_phase_startup_end arms nothing; R2's no-done never sets "
          "phase_done, done-ignores-quiet sets it whatever the thread's quiet "
          "state, done-ignores-mbit sets it on the main thread at a hook's "
          "entry, no-mbit-check drops the main thread's bit test.")
TSAN_FLAG(bool, phase_guard_test_done_pause, false,
          "Tests only: once, when the main thread's acquire leaves its skip "
          "bit set, it waits after the hook's body, before its done check, "
          "until __tsan_phase_testonly_done_resume is called "
          "(__tsan_phase_testonly_done_paused reads 1 meanwhile)")
