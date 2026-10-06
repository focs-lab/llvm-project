# -tsan-lo-obj-spec for lo_obj_ptr.h with a param directive, SQLite's
# btreeParseCellPtr shape: the bytes parse_cell's pCell points to are guarded
# by pPage's owner.
lock POwner mu
root POwner owner self
root PPage owner owner
param parse_cell pCell owner pPage
