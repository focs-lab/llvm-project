# -tsan-lo-obj-spec for lo_obj_ptr.h: SQLite's shape, the owner holds a
# POINTER to its mutex.
lock POwner mu
root POwner owner self
root PPage owner owner
