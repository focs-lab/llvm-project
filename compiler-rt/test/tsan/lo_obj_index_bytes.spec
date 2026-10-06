# -tsan-lo-obj-spec for lo_obj_report_shared_index.c's control: the same, but
# claiming, wrongly, that each Idx's owner guards the memory its shm member
# points to.
lock POwner mu
root POwner owner self
root Idx owner owner
bytes Idx shm
