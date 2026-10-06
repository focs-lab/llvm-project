# -tsan-lo-obj-spec for lo_obj_private.c (G-EA): SQLite's pointer-lock shape;
# an owner whose mutex pointer is null is private while g_cfg.separate is
# set and g_list (the list of shared owners) is null.
lock POwner mu
root POwner owner self
root PPage owner owner
private nonzero g_cfg separate
private null g_list
