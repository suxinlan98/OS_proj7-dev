#ifndef _ABI_VFS_ABI_H_
#define _ABI_VFS_ABI_H_

// Process-local capability name inherited by user processes for central vfsd
#define CAP_NAME_VFSD         "vfsd"

// Max filesystem type name buffer size (including NUL) for VFS_OP_MOUNT / VFS_OP_FSCK
#define VFS_MAX_FSTYPE        16U

// POSIX FD & namespace opcodes (client -> vfsd via CAP_NAME_VFSD)
#define VFS_OP_OPEN           1
#define VFS_OP_READ           2
#define VFS_OP_WRITE          3
#define VFS_OP_CLOSE          4
#define VFS_OP_DUP            5
#define VFS_OP_FSTAT          6
#define VFS_OP_PIPE           7
#define VFS_OP_PING           8
#define VFS_OP_CHDIR          9
#define VFS_OP_MKDIR          10
#define VFS_OP_MKNOD          11
#define VFS_OP_UNLINK         12
#define VFS_OP_LINK           13
#define VFS_OP_MOUNT          14
#define VFS_OP_UMOUNT         15
#define VFS_OP_GETDENTS       16
#define VFS_OP_STAT           17
#define VFS_OP_FSCK           18
// Request a data-plane CAP_W capability for direct regular-file read/write
// (called via ipc_call_caps(vfs_cap(), &req, &resp, 1)):
//   req.data[0] = VFS_FS_* (1..3), req.data[1] = force_new (0 = reuse slot, 1 = mint new)
//   resp.status = capability slot (>= 0) or <0 on error
//   resp.data[0] = active vfsd session epoch (low 56 bits)
#define VFS_OP_DATA_CAP       19

// Logical filesystem IDs for direct data-plane routing hints
#define VFS_FS_NONE           0U
#define VFS_FS_XV6            1U
#define VFS_FS_EXT2           2U
#define VFS_FS_FAT32          3U
#define VFS_FS_MAX            4U

// Route hint returned in ipc_reply_msg.data[0] by VFS_OP_OPEN, VFS_OP_DUP,
// VFS_OP_READ, and VFS_OP_WRITE:
//   bits [7:0]  : VFS_FS_* (non-zero only for regular T_FILE descriptors)
//   bits [63:8] : active vfsd session epoch (low 56 bits, > 0)
#define VFS_ROUTE_EPOCH_MASK  ((1ULL << 56) - 1ULL)
#define VFS_ROUTE_PACK(fs, ep) \
  (((((uint64)(ep)) & VFS_ROUTE_EPOCH_MASK) << 8) | ((uint64)(fs) & 0xffULL))
#define VFS_ROUTE_FS(d0)      ((uint)((d0) & 0xffULL))
#define VFS_ROUTE_EPOCH(d0)   ((uint64)((d0) >> 8))

// Async notification bits delivered to vfsd via CAP_N
#define VFS_NOTIFY_CONSOLE_RX   (1ULL << 0)
#define VFS_NOTIFY_ROOT_RESTART (1ULL << 1)
#define VFS_NOTIFY_ROOT_DOWN    (1ULL << 2)
#define VFS_NOTIFY_EXT2_DOWN    (1ULL << 3)
#define VFS_NOTIFY_FAT32_DOWN   (1ULL << 4)
#define VFS_NOTIFY_EXT2_RESTART (1ULL << 5)
#define VFS_NOTIFY_FAT32_RESTART (1ULL << 6)

#endif // _ABI_VFS_ABI_H_
