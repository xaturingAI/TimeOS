# ----------------------------------------------------------------------------
# tmfs.cmake -- for kernels built with CMake (ReactOS-style trees, where
# ntoskrnl/CMakeLists.txt lists every source file).
#
# Option A (simplest): paste the list(APPEND ...) block below into
#   ntoskrnl/CMakeLists.txt, next to the other  list(APPEND SOURCE ...)  lines.
# Option B: save this file as ntoskrnl/tmfs/tmfs.cmake and add this line there:
#   include(tmfs/tmfs.cmake)
#
# If your tree is not CMake-based (check: is there a CMakeLists.txt in the
# ntoskrnl directory?) ignore this file and tell me what it uses instead.
# ----------------------------------------------------------------------------

list(APPEND SOURCE
    tmfs/tmfs_dentry.c
    tmfs/tmfs_dev.c
    tmfs/tmfs_dir.c
    tmfs/tmfs_fd.c
    tmfs/tmfs_file.c
    tmfs/tmfs_init.c
    tmfs/tmfs_inode.c
    tmfs/tmfs_inode_ops.c
    tmfs/tmfs_path.c
    tmfs/tmfs_mount.c
    tmfs/tmfs_pipe.c
    tmfs/tmfs_xattr.c
    tmfs/tmfs_proc.c
    tmfs/tmfs_pty.c
    tmfs/tmfs_store.c)
