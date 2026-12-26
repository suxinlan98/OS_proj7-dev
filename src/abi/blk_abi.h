#ifndef _ABI_BLK_ABI_H_
#define _ABI_BLK_ABI_H_

// Process-local capability name for virtio_diskd endpoint
#define CAP_NAME_BLKD         "virtio_diskd"

// Logical block and hardware sector sizes (bytes)
#define BLK_BSIZE             1024U
#define BLK_SECTOR_SIZE       512U

// Max logical blocks per single IPC read/write RPC (8 * 1024 = 8 KiB = 2 pages,
// exercising scatter-gather DMA across non-contiguous pmem_alloc() pages).
#define BLK_MAX_IO_BLOCKS     8U

// Block driver IPC opcodes (FS service -> virtio_diskd)
//   BLK_OP_PING  : initialize hardware & verify driver ready; resp.status = 0
//   BLK_OP_INFO  : resp.data[0] = volume capacity in BLK_BSIZE blocks,
//                  resp.data[1] = BLK_BSIZE,
//                  resp.data[2] = BLK_MAX_IO_BLOCKS,
//                  resp.data[3] = volume start offset in BLK_BSIZE blocks
//   BLK_OP_READ  : req.data[0] = start blockno, req.data[1] = nblocks
//                  grant[0] (W): caller buffer (>= nblocks * BLK_BSIZE bytes)
//                  resp.status = bytes read (>= 0) or < 0 on error
//   BLK_OP_WRITE : req.data[0] = start blockno, req.data[1] = nblocks
//                  grant[0] (R): caller buffer (>= nblocks * BLK_BSIZE bytes)
//                  resp.status = bytes written (>= 0) or < 0 on error
#define BLK_OP_PING           1
#define BLK_OP_INFO           2
#define BLK_OP_READ           3
#define BLK_OP_WRITE          4

// Capability badges stamped on CAP_W handles for hardware-enforced slice isolation.
// Badge 0 (unbadged control/supervisor handle) is never valid for disk I/O.
//   - BLK_VOL_RAW (bit 62 == 0): full raw disk [0, disk_blocks)
//   - BLK_SLICE_BADGE(base, count) (bit 63 == 0, bit 62 == 1):
//       bits 60:30 = 31-bit start offset in BLK_BSIZE blocks
//       bits 29:0  = 30-bit length in BLK_BSIZE blocks (0 => disk_blocks - base)
#define BLK_VOL_RAW           0x524157ULL

#define BLK_BADGE_SLICE_BIT   (1ULL << 62)
#define BLK_SLICE_COUNT_BITS  30U
#define BLK_SLICE_BASE_BITS   31U
#define BLK_SLICE_COUNT_MASK  ((1ULL << BLK_SLICE_COUNT_BITS) - 1ULL)
#define BLK_SLICE_BASE_MASK   ((1ULL << BLK_SLICE_BASE_BITS) - 1ULL)

#define BLK_SLICE_BADGE(base, count) \
  (BLK_BADGE_SLICE_BIT | \
   (((uint64)(base) & BLK_SLICE_BASE_MASK) << BLK_SLICE_COUNT_BITS) | \
   ((uint64)(count) & BLK_SLICE_COUNT_MASK))

#define BLK_SLICE_BASE(b) \
  ((((uint64)(b)) >> BLK_SLICE_COUNT_BITS) & BLK_SLICE_BASE_MASK)

#define BLK_SLICE_COUNT(b) \
  (((uint64)(b)) & BLK_SLICE_COUNT_MASK)

#endif // _ABI_BLK_ABI_H_
