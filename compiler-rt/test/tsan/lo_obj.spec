# -tsan-lo-obj-spec for lo_obj.h (SQLite's shape): an owner's mutex guards the
# owner and the pages that point back to it.
lock Owner mu
root Owner owner self
root Page owner owner
