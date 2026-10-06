# -tsan-lo-obj-spec for lo_obj_report_shared_index.c: Idx objects are guarded
# by their owner's lock, but nothing says the memory their shm member points
# to is (SQLite's Wal and its wal-index).
lock POwner mu
root POwner owner self
root Idx owner owner
