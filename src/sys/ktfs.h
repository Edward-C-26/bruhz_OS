/**
 * @file ktfs.h
 * @brief KTFS v2 on-disk format
 */
#ifndef _KTFS_H_
#define _KTFS_H_

#include <stdint.h>
#include "ioimpl.h"

#define KTFS_MAGIC              0x3246544B  // "KTF2" in little-endian byte order
#define KTFS_VERSION            2

#define KTFS_BLKSZ              512
#define KTFS_INOSZ              64
#define KTFS_DENSZ              64
#define KTFS_MAX_FILENAME_LEN        (KTFS_DENSZ - sizeof(uint16_t) - sizeof(uint8_t))
#define KTFS_NUM_DIRECT_DATA_BLOCKS  7
#define KTFS_NUM_INDIRECT_BLOCKS     1
#define KTFS_NUM_DINDIRECT_BLOCKS    2
#define KTFS_NUM_TINDIRECT_BLOCKS    1

#define KTFS_PATH_MAX           256 // longest path, including the null terminator
#define KTFS_SYMLINK_MAX_DEPTH  8   // symlinks followed before giving up on a lookup

#define KTFS_RESERVED_INODE     0   // never used; a directory entry with inode 0 is empty
#define KTFS_ROOT_INODE         1

#define KTFS_FILE_IN_USE (1 << 0)
#define KTFS_FILE_FREE (0 << 0)

#define KTFS_INODE_FLAG_IN_USE  (1 << 0)
#define KTFS_INODE_FLAG_DIR     (1 << 1)
#define KTFS_INODE_FLAG_SYMLINK (1 << 2)

/*
Overall filesystem image layout

+------------------+
|   Superblock     |  block 0
+------------------+
|   Bitmap Blk 0   |  blocks 1 .. bitmap_block_count
+------------------+
|      ...         |
+------------------+
|   Inode Blk 0    |  next inode_block_count blocks, 8 inodes per block
+------------------+
|      ...         |
+------------------+
|    Data Blk 0    |  first data block (reserved, never allocated)
+------------------+
|    Data Blk 1    |
+------------------+
|      ...         |
+------------------+

Rules shared by the kernel and util/ktfs.py:

- Bit n of the bitmap describes absolute block n. The superblock, bitmap, inode
  blocks and data block 0 are always marked used.
- Block pointers in inodes and indirect blocks are relative to the first data
  block. Data block 0 is reserved, so a 0 pointer always means "no block".
- Inode 0 is reserved and inode 1 is the root directory.
- A directory is an inode with KTFS_INODE_FLAG_DIR whose data is a packed
  array of directory entries with no gaps. Its first two entries are "." and
  "..". The root's ".." points to itself.
- nlink counts the directory entries that name an inode. For a directory that
  is 2 (its name in the parent and its own ".") plus one per subdirectory.
- A symbolic link is an inode with KTFS_INODE_FLAG_SYMLINK whose data is the
  target path (no null terminator).
- Times are seconds since 1970-01-01 UTC.
*/

// Superblock
struct ktfs_superblock {
    uint32_t magic;                 // KTFS_MAGIC
    uint32_t version;               // KTFS_VERSION
    uint32_t block_count;
    uint32_t bitmap_block_count;
    uint32_t inode_block_count;
    uint16_t root_directory_inode;
} __attribute__((packed));

// Inode with indirect, doubly-indirect and triply-indirect blocks
struct ktfs_inode {
    uint32_t size;                                  // Size in bytes
    uint32_t flags;                                 // KTFS_INODE_FLAG_*
    uint16_t nlink;                                 // Number of directory entries naming this inode
    uint16_t reserved;
    uint32_t ctime;                                 // Creation time
    uint32_t mtime;                                 // Last modification time
    uint32_t block[KTFS_NUM_DIRECT_DATA_BLOCKS];    // Direct block indices
    uint32_t indirect;                              // Indirect block index
    uint32_t dindirect[KTFS_NUM_DINDIRECT_BLOCKS];  // Doubly-indirect block indices
    uint32_t tindirect;                             // Triply-indirect block index
} __attribute__((packed));

// Directory entry
struct ktfs_dir_entry {
    uint16_t inode;                                         // Inode number
    char     name[KTFS_MAX_FILENAME_LEN+sizeof(uint8_t)];   // File name (plus null terminator)
} __attribute__((packed));

// Bitmap block
struct ktfs_bitmap {
    uint8_t bytes[KTFS_BLKSZ];
} __attribute__((packed));


struct ktfs_data_block {
    uint8_t data[KTFS_BLKSZ];
}__attribute__((packed));

_Static_assert(sizeof(struct ktfs_inode) == KTFS_INOSZ, "KTFS inode must be 64 bytes");
_Static_assert(sizeof(struct ktfs_dir_entry) == KTFS_DENSZ, "KTFS directory entry must be 64 bytes");

#endif // _KTFS_H_
