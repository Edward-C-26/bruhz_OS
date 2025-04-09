// ktfs.c - KTFS implementation
//
// Copyright (c) 2024-2025 University of Illinois
// SPDX-License-identifier: NCSA
//

#ifdef KTFS_TRACE
#define TRACE
#endif

#ifdef KTFS_DEBUG
#define DEBUG
#endif


#include "heap.h"
#include "fs.h"
#include "ioimpl.h"
#include "ktfs.h"
#include "error.h"
#include "thread.h"
#include "string.h"
#include "console.h"
#include "cache.h"

// INTERNAL TYPE DEFINITIONS
//

struct ktfs_file {
    // io endpoint
    struct io io;
    // inode data
    struct ktfs_inode inode;
    // io num of this file
    uint16_t inode_num;
    // current position in file
    unsigned long long pos;
    // current state of file
    int flags;
    // lock on this file
    struct lock lock;
};


// GLOBAL/STATIC VARIABLES

// Maximum number of files that can be open simultaneously
#define KTFS_MAX_OPEN_FILES 64

// Cached superblock info
static struct ktfs_superblock ktfs_sb;

// Pointer to the block cache instance
static struct cache* ktfs_cache = NULL;

// Pool of structures for open files
static struct ktfs_file ktfs_open_files[KTFS_MAX_OPEN_FILES];

// Lock for global filesystem state
static struct lock ktfs_global_lock;

// Filesystem mount status flag
static int ktfs_mounted = 0;

// INTERNAL FUNCTION DECLARATIONS
//

int ktfs_mount(struct io * io);

int ktfs_open(const char * name, struct io ** ioptr);
void ktfs_close(struct io* io);
long ktfs_readat(struct io* io, unsigned long long pos, void * buf, long len);
int ktfs_cntl(struct io *io, int cmd, void *arg);

int ktfs_getblksz(struct ktfs_file *fd);
int ktfs_getend(struct ktfs_file *fd, void *arg);

int ktfs_flush(void);

// Helper functions
static int ktfs_find_free_file_slot();
static int ktfs_read_inode(uint16_t inode_num, struct ktfs_inode *inode_out);
static int ktfs_find_inode_by_name(const char *name, uint16_t *inode_num_out);
static int ktfs_get_data_block_num(struct ktfs_inode *inode, uint32_t file_block_idx, uint32_t *disk_block_num_out);

// IO interace declaration
static const struct iointf ktfs_file_iointf = {
    .close = ktfs_close,
    .read = NULL,
    .write = NULL,
    .readat = ktfs_readat,
    .writeat = NULL,
    .cntl = ktfs_cntl,
};

// FUNCTION ALIASES
//

int fsmount(struct io * io)
    __attribute__ ((alias("ktfs_mount")));

int fsopen(const char * name, struct io ** ioptr)
    __attribute__ ((alias("ktfs_open")));

int fsflush(void)
    __attribute__ ((alias("ktfs_flush")));

// EXPORTED FUNCTION DEFINITIONS
//

// Inputs:
//      struct io * io: Pointer to the I/O endpoint for the backing block device.
//
// Outputs:
//      int: 0 on successful mount.
//           Negative error code on failure (-EBUSY, -EINVAL, -EMFILE, -EIO).
//
// Description:
//      Initializes KTFS filesystem driver. Creates a cache for the backing io device, reads and
//      validates the superblock, and prepares global state (locks, file table).
//      Makes the filesystem ready for operations like ktfs_open.
//
// Side Effects:
//      Sets mounted flag, populates ktfs_sb, initializes the cache, initializes ktfs global lock, kprints with errors
int ktfs_mount(struct io * io)
{
    int result = 0;
    void *superblock_block_ptr = NULL;

    // Initialize the global lock
    static int ktfs_lock_initialized = 0;
    if (!ktfs_lock_initialized) {
        lock_init(&ktfs_global_lock);
        ktfs_lock_initialized = 1;
    }

    // Prevent double mounting
    lock_acquire(&ktfs_global_lock);
    if (ktfs_mounted) {
        lock_release(&ktfs_global_lock);
        kprintf("KTFS: Filesystem already mounted.\n");
        return -EBUSY;
    }

    // Mark as potentially mounted to prevent race condition
    ktfs_mounted = 1;
    lock_release(&ktfs_global_lock);

    // validate input device
    if (io == NULL) {
        kprintf("KTFS Error: mount called with NULL io device.\n");
        result = -EINVAL;
        goto cleanup_mount;
    }

    // check io block device size
    //long io_blksz = ioctl(io, IOCTL_GETBLKSZ, NULL);
    // if (io_blksz != KTFS_BLKSZ) {
    //     kprintf("KTFS Error: Backing device block size (%ld) doesn't match KTFS block size.\n", io_blksz, KTFS_BLKSZ);
    //     result = -EINVAL;
    //     goto cleanup_mount;
    // }

    // create block cache
    result = create_cache(io, &ktfs_cache);
    if (result != 0) {
        kprintf("KTFS Error: Failed to create block cache (%d).\n", result);
        // Cache creation failed, jump directly to cleanup_mount
        goto cleanup_mount;
    }
    if (ktfs_cache == NULL) {
        kprintf("KTFS Error: create_cache succeeded but returned NULL cache pointer.\n");
        result = -EIO;
        // Cache creation gave NULL, no cache to clean up.
        goto cleanup_mount;
    }

    // read and validate superblock
    result = cache_get_block(ktfs_cache, 0*KTFS_BLKSZ, &superblock_block_ptr);  // assume superblock at index 0
    if (result != 0) {
        kprintf("KTFS Error: Failed to read superblock block (%d).\n", result);
        goto cleanup_cache;
    }
    if (superblock_block_ptr == NULL) {
        kprintf("KTFS Error: cache_get_block succeeded but returned NULL block pointer.\n");
        result = -EIO;
        goto cleanup_cache;
    }

    // copy read data into the superblock block location
    memcpy(&ktfs_sb, superblock_block_ptr, sizeof(struct ktfs_superblock));
    // allow cache to be overwritten
    cache_release_block(ktfs_cache, superblock_block_ptr, 0);
    // pointer is null after cache release
    superblock_block_ptr = NULL;

    // sanity check on superblock variables
    if (ktfs_sb.block_count == 0 || ktfs_sb.bitmap_block_count == 0 || ktfs_sb.inode_block_count == 0 
        || (1 + ktfs_sb.bitmap_block_count + ktfs_sb.inode_block_count) > ktfs_sb.block_count) {
        kprintf("KTFS Error: Invalid superblock values found.\n");
        kprintf("  block_count: %u, bitmap_blocks: %u, inode_blocks: %u, root_inode: %u\n",
                ktfs_sb.block_count, ktfs_sb.bitmap_block_count,
                ktfs_sb.inode_block_count, ktfs_sb.root_directory_inode);
        result = -EINVAL;
        goto cleanup_cache;
    }

    return 0;

    // error handling for cache and mount
cleanup_cache:
    // cache was successfully created but a later step failed
    if (ktfs_cache) {
        cache_flush(ktfs_cache);
        ktfs_cache = NULL;
    }
    // go to cleanup_mount to reset the flag

cleanup_mount:
    // mount fails at any point after tentatively setting the flag
    // reset the mounted flag using the lock
    
    // only reset flag once
    lock_acquire(&ktfs_global_lock);
    ktfs_mounted = 0;
    lock_release(&ktfs_global_lock);
    kprintf("KTFS: Mount failed (%d).\n", result);
    return result;
}

//  Inputs: 
//      None
//
//  Outputs:
//      int: Free file slot index, -1 if not free slots
//  
//  Description:
//      When called, finds among open files the lowest index flagged not in use
//
//  Side Effects:
//      Marks returned index as in use
static int ktfs_find_free_file_slot() {
    for (int i = 0; i < KTFS_MAX_OPEN_FILES; ++i) {
        // check the flag without acquiring the individual file lock
        if (!(ktfs_open_files[i].flags & KTFS_FILE_IN_USE)) {
            // mark as potentially in use before returning, while global lock is held
            ktfs_open_files[i].flags = KTFS_FILE_IN_USE;
            return i;
        }
    }
    return -1; // no free slots
}

//  Inputs:
//      uint16_t inode_num: inode index
//      struct ktfs_inode *inode_out: buffer for data to be put into
//
//  Outputs:
//      int: 0 on success, error code otherwise
//  
//  Description:
//      Given the inode number, calculates disk block and proper offset
//      to the inode and read into given buffer
//
//  Side Effects:
//      Calls cache_get_block, creates inode pointer and performs memcpy, calls cache_release_block
//  
static int ktfs_read_inode(uint16_t inode_num, struct ktfs_inode *inode_out) {
    // validate parameters
    if (inode_out == NULL) return -EINVAL;

    // calculates which inode block contains given inode
    uint32_t inodes_per_block = KTFS_BLKSZ / sizeof(struct ktfs_inode); // 512 / 32 = 16
    uint32_t inode_block_offset = inode_num / inodes_per_block; // inode block
    uint32_t index_in_block = inode_num % inodes_per_block;     // index in block

    // calculate absolute disk block number for inode block
    // Superblock (1) + Bitmap Blocks + Inode Block Offset
    uint32_t first_inode_disk_block = 1 + ktfs_sb.bitmap_block_count;
    if (inode_block_offset >= ktfs_sb.inode_block_count) {
        kprintf("KTFS Error: Inode number %u is out of range (needs block offset %u, only %u available).\n",
                inode_num, inode_block_offset, ktfs_sb.inode_block_count);
        return -EINVAL; // Inode number too high for allocated inode blocks
    }
    uint32_t inode_disk_block_num = first_inode_disk_block + inode_block_offset;

    // get inode block from cache
    void *inode_block_ptr = NULL;
    int result = cache_get_block(ktfs_cache, (unsigned long long)inode_disk_block_num * KTFS_BLKSZ, &inode_block_ptr);
    if (result != 0) {
        kprintf("KTFS Error: Failed to get inode block %u (%d)\n", inode_disk_block_num, result);
        return -EIO;
    }
    // validation check
    if (inode_block_ptr == NULL) {
         kprintf("KTFS Error: cache_get_block for inode block %u returned NULL pointer.\n", inode_disk_block_num);
         return -EIO;
    }

    // cast raw pointer to ktfs_inode pointer type
    struct ktfs_inode *inode_in_block = (struct ktfs_inode *)inode_block_ptr;
    // copy inode data to caller's output buffer with calculated inode index
    memcpy(inode_out, &inode_in_block[index_in_block], sizeof(struct ktfs_inode));

    // release inode block
    cache_release_block(ktfs_cache, inode_block_ptr, 0);

    return 0;
}

//  Inputs:
//      const char *name: Name of file to search for
//      uint16_t *inode_num_out: Pointer for inode number to be stored in
//
//  Outputs:
//      int: 0 on success, error code on otherwise
//
//  Description:
//      Acts as a directory lookup. Reads the root directory's data blocks
//      and scans the directory entries. This is done by reading root directory,
//      using the block pointer inside to locate and read actual directory data
//      block (via cache). It scans dentries within the block, comparing against 
//      the name parameter, and returns the inode number when found.
//  
//  Side Effects:
//      Calls ktfs_get_data_block_num, calls cache_get_block, calls cache_release_block,
//      modifies inode_num_out
static int ktfs_find_inode_by_name(const char *name, uint16_t *inode_num_out) {
    //  validate parameters
    if (!name || !inode_num_out || *name == '\0') {
        return -EINVAL;
    }
    if (strlen(name) > KTFS_MAX_FILENAME_LEN) {
        return -EINVAL;
    }
    // get root directory inode struct
    struct ktfs_inode root_inode;
    int result = ktfs_read_inode(ktfs_sb.root_directory_inode, &root_inode);
    if (result != 0) {
        kprintf("KTFS Error: Failed to read root directory inode %u (%d)\n", ktfs_sb.root_directory_inode, result);
        return result; // propagate error
    }

    // search through directory entries in root inode's data blocks
    unsigned long long bytes_scanned = 0;
    unsigned long long root_dir_size = root_inode.size;

    while (bytes_scanned < root_dir_size) {
        uint32_t file_block_idx = (uint32_t)(bytes_scanned / KTFS_BLKSZ);
        uint32_t offset_in_block = (uint32_t)(bytes_scanned % KTFS_BLKSZ);

        // find physical disk block for this part of directory data
        uint32_t disk_block_num = 0;
        // call ktfs_get_data_block_num
        result = ktfs_get_data_block_num(&root_inode, file_block_idx, &disk_block_num);
         if (result != 0) {
            kprintf("KTFS Error: Failed lookup for root dir block idx %u (%d)\n", file_block_idx, result);
            return result; // propagate error
        }

        if (disk_block_num == 0) {
            kprintf("KTFS Warning: Found hole in root directory data at block index %u.\n", file_block_idx);
            // skip a block's worth of potential entries
            bytes_scanned = (file_block_idx + 1) * KTFS_BLKSZ;
            continue;
        }

        // read directory data block using cache
        void *dir_block_ptr = NULL;
        result = cache_get_block(ktfs_cache, (unsigned long long)disk_block_num * KTFS_BLKSZ, &dir_block_ptr);
        // check valid results
        if (result != 0) {
             kprintf("KTFS Error: Failed to get root dir data block %u (%d)\n", disk_block_num, result);
             return -EIO;
        }
        if (!dir_block_ptr) return -EIO;

        // scan directory entries within block
        char *current_entry_ptr = (char*)dir_block_ptr + offset_in_block;
        char *block_end_ptr = (char*)dir_block_ptr + KTFS_BLKSZ;

        while (current_entry_ptr < block_end_ptr && bytes_scanned < root_dir_size) {
            struct ktfs_dir_entry *dentry = (struct ktfs_dir_entry *)current_entry_ptr;

            // check if inode number is valid
            if (dentry->inode != 0) {
                // compare names up to max len
                if (strncmp(name, dentry->name, KTFS_MAX_FILENAME_LEN) == 0) {
                    // ensure length matches
                    size_t name_len = strlen(name);

                    if (name_len < KTFS_MAX_FILENAME_LEN && // ensure we don't read past boundary
                        dentry->name[name_len] == '\0')
                    {
                        // found file
                        *inode_num_out = dentry->inode;
                        cache_release_block(ktfs_cache, dir_block_ptr, 0); // release the block
                        return 0; // success
                    }
                }
            }

            // move to next entry
            current_entry_ptr += sizeof(struct ktfs_dir_entry);
            bytes_scanned += sizeof(struct ktfs_dir_entry);
        }

        // release directory block we finished scanning
        cache_release_block(ktfs_cache, dir_block_ptr, 0);

    }

    // scanned all directory data without finding name
    return -ENOENT; // file not found
}

//  Inputs:
//      const char * name: Path/filename to open. (KTFS only supports names in the root directory).
//      struct io ** ioptr: Pointer to store resulting file I/O endpoint
//
//  Outputs:
//      int: 0 on success, error code on failure
//
//  Description:
//      Opens an existing file given a name. Finds the file inode number through
//      root directory, allocating a ktfs_file struct, reads the file's inode data into
//      the struct, and returns pointer to struct io within allocated ktfs_file struct.
//
// Side Effects:
//      Calls ktfs_find_inode_by_name, calls ktfs_find_free_file_slot, calls ktfs_read_inode,
//      accesses ktfs_open_files, holds and releases file lock, holds and releases 
//      global file system lock, reads root directory block and target file's inode block 
//      (via cache), populates ktfs_file struct, modifies value pointed to by ioptr
int ktfs_open(const char * name, struct io ** ioptr) {
    int result = 0;
    uint16_t target_inode_num = 0;
    int file_slot_idx = -1;

    // validate parameters
    if (!ioptr || !name || *name == '\0') {
        return -EINVAL;
    }
    *ioptr = NULL;

    // check if filesystem is mounted
    if (!ktfs_mounted) {
        kprintf("KTFS Error: Filesystem not mounted.\n");
        return -EIO;
    }

    // basic path check for root dir
    if (strchr(name, '/') != NULL) {
        kprintf("KTFS Error: Paths with '/' not supported ('%s').\n", name);
        return -EINVAL;
    }
    if (strlen(name) > KTFS_MAX_FILENAME_LEN) {
        return -EINVAL;
    }

    // find inode number given name
    result = ktfs_find_inode_by_name(name, &target_inode_num);
    if (result != 0) {
        if (result == -ENOENT) {
             kprintf("KTFS Info: File '%s' not found.\n", name);
        } else {
             kprintf("KTFS Error: Failed to find inode for '%s' (%d).\n", name, result);
        }
        return result;
    }
    // kprintf("DEBUG: Found inode %u for file '%s'\n", target_inode_num, name);

    // allocate slot for file
    lock_acquire(&ktfs_global_lock);
    file_slot_idx = ktfs_find_free_file_slot();
    lock_release(&ktfs_global_lock);

    if (file_slot_idx < 0) {
        kprintf("KTFS Error: No free file slots available (max %d).\n", KTFS_MAX_OPEN_FILES);
        return -EMFILE;
    }

    // get pointer to allocated slot
    struct ktfs_file *kf = &ktfs_open_files[file_slot_idx];

    // initialize file struct
    lock_acquire(&kf->lock);

    // read inode data for file
    result = ktfs_read_inode(target_inode_num, &kf->inode);
    if (result != 0) {
        kprintf("KTFS Error: Failed to read inode %u for file '%s' (%d).\n", target_inode_num, name, result);
        // on error, release allocated slot
        lock_release(&kf->lock);

        // clear flag under the global lock
        lock_acquire(&ktfs_global_lock);
        kf->flags = 0; // slot is free
        lock_release(&ktfs_global_lock);

        return result; // propagate error
    }

    // initialize struct variables
    kf->inode_num = target_inode_num;
    kf->pos = 0;
    // kf->flags set by find_free_file_slot
    kf->io.intf = &ktfs_file_iointf;
    kf->io.refcnt = 1;

    // set output pointer
    *ioptr = &kf->io;

    // release lock for current file
    lock_release(&kf->lock);

    // kprintf("KTFS: Opened file '%s' (inode %u) -> fd slot %d.\n", name, kf->inode_num, file_slot_idx);
    return 0;
}

//  Inputs:
//      struct ktfs_inode *inode: Pointer to inode structure in memory for file
//      uint32_t file_block_idx: Block index within file
//      uint32_t *disk_block_num_out: Pointer where physical disk block number goes,
//                                    0 if block not allocated
//  Outputs:
//      int: 0 on success, error code otherwise
//
//  Description:
//      Does diret, single indirect, and double indirect block lookup with provided inode 
//      struct and uses the cache to read indirect blocks.
//
//  Side Effects:
//      Calls cache_get_block and cache_release_block, modifies value pointed to by disk_block_num_out
static int ktfs_get_data_block_num(struct ktfs_inode *inode, uint32_t file_block_idx, uint32_t *disk_block_num_out) {
    int result = 0;
    void *block_ptr = NULL;
    uint32_t rel_block_num = 0;

    // validate output pointer
    if (disk_block_num_out == NULL) {
        return -EINVAL;
    }
    *disk_block_num_out = 0; // default value

    // calculate offset
    uint32_t first_data_block = 1 + ktfs_sb.bitmap_block_count + ktfs_sb.inode_block_count;

    // direct block
    if (file_block_idx < KTFS_NUM_DIRECT_DATA_BLOCKS) {
        rel_block_num = inode->block[file_block_idx];
        *disk_block_num_out = first_data_block + rel_block_num; // get proper block number into output buffer
        // kprintf("DEBUG: Direct lookup: file_idx=%u -> disk_blk=%u\n", file_block_idx, *disk_block_num_out); // Debug print
        return 0; // success
    }

    // calculate index relative to start of indirect blocks
    uint32_t indirect_idx_base = KTFS_NUM_DIRECT_DATA_BLOCKS;
    uint32_t blocks_per_indirect = KTFS_BLKSZ / sizeof(uint32_t); // 512 / 4 = 128

    // single indirect block
    uint32_t single_indirect_limit = indirect_idx_base + blocks_per_indirect;
    if (file_block_idx < single_indirect_limit) {
        uint32_t indirect_block_disk_num = inode->indirect + first_data_block; // physical block number of indirect block

        if (indirect_block_disk_num == 0) {
            *disk_block_num_out = 0; // represent hole by returning 0 absolute block num
            return 0;
        }

        // read single indirect block
        result = cache_get_block(ktfs_cache, (unsigned long long)indirect_block_disk_num * KTFS_BLKSZ, &block_ptr);
        if (result != 0) {
            kprintf("KTFS Error: Failed to get single indirect block %u (%d)\n", indirect_block_disk_num, result);
            return -EIO;
        }

        // calculate index within indirect block
        uint32_t idx_in_indirect = file_block_idx - indirect_idx_base;
        // read data block number from correct offset in indirect block
        rel_block_num  = ((uint32_t *)block_ptr)[idx_in_indirect];

        // release indirect block
        cache_release_block(ktfs_cache, block_ptr, 0); // Not dirty
        *disk_block_num_out = first_data_block + rel_block_num;
        // kprintf("DEBUG: Single indirect lookup: file_idx=%u -> indirect_blk=%u -> idx_in=%u -> disk_blk=%u\n",
        //         file_block_idx, inode->indirect, idx_in_indirect, *disk_block_num_out); // Debug print
        return 0;   // success
    }

    // double indirect blocks
    uint32_t dindirect_idx_base = single_indirect_limit;
    uint32_t blocks_per_dindirect = blocks_per_indirect * blocks_per_indirect; // 128 * 128 = 16384

    // iterate through double indirect blocks
    for (int i = 0; i < KTFS_NUM_DINDIRECT_BLOCKS; ++i) {
        uint32_t dindirect_limit = dindirect_idx_base + blocks_per_dindirect;
        if (file_block_idx < dindirect_limit) {
            uint32_t dindirect_block_num = inode->dindirect[i];
            if (dindirect_block_num == 0) {
                // kprintf("DEBUG: Double indirect block %d not allocated for file_idx=%u\n", i, file_block_idx);
                *disk_block_num_out = 0;    // hole
                return 0; // double indirect block is not allocated
            }

            // read double indirect block
            result = cache_get_block(ktfs_cache, (unsigned long long)dindirect_block_num * KTFS_BLKSZ, &block_ptr);
            if (result != 0) {
                kprintf("KTFS Error: Failed to get double indirect block %u (%d)\n", dindirect_block_num, result);
                return -EIO;
            }

            // calculate which entry in double indirect block points to needed indirect block
            uint32_t rel_idx = file_block_idx - dindirect_idx_base;
            uint32_t idx_in_dindirect = rel_idx / blocks_per_indirect;
            uint32_t intermediate_indirect_disk_num = ((uint32_t *)block_ptr)[idx_in_dindirect]; // physical block num of dindirect
            //uint32_t indirect_block_num = ((uint32_t *)block_ptr)[idx_in_dindirect];

            // release double indirect block
            cache_release_block(ktfs_cache, block_ptr, 0);
            block_ptr = NULL; // avoid reuse

            if (intermediate_indirect_disk_num == 0) {
                // kprintf("DEBUG: Intermediate indirect block (from dbl %d) not allocated for file_idx=%u\n", i, file_block_idx);
                *disk_block_num_out = 0; // hole
                return 0; // needed indirect block is not allocated
            }

            // read indirect block pointed to by double indirect entry
            result = cache_get_block(ktfs_cache, (unsigned long long)intermediate_indirect_disk_num * KTFS_BLKSZ, &block_ptr);
            if (result != 0 || block_ptr == NULL) {
                kprintf("KTFS Error: Failed to get intermediate indirect block %u (%d)\n", intermediate_indirect_disk_num, result);
                return -EIO;
            }

            // calculate which entry in this indirect block points to needed data block
            uint32_t idx_in_indirect = rel_idx % blocks_per_indirect; // offfset within indirect block
            rel_block_num  = ((uint32_t *)block_ptr)[idx_in_indirect];

            // release intermediate indirect block
            cache_release_block(ktfs_cache, block_ptr, 0);

            *disk_block_num_out = first_data_block + rel_block_num; // add offset

            return 0;   // success
        }
        // move base index for next double indirect block
        dindirect_idx_base = dindirect_limit;
    }

    // block index out of range
    kprintf("KTFS Warning: file_block_idx %u is out of range for KTFS file structure.\n", file_block_idx);
    return -EINVAL;
}

// Inputs:
//      struct io *io: Pointer to the I/O endpoint structure being closed
//
// Outputs:
//      None
//
// Description:
//      Releases resources associated with an open KTFS file instance by
//      marking the corresponding slot in ktfs_open_files array as free
//
// Side Effects:
//      modifies ktfs_open_files flag, acquires and releases the ktfs_global_lock
void ktfs_close(struct io* io)
{
    // parameter validation
    if (io == NULL) {
        kprintf("KTFS Warning: ktfs_file_close called with NULL io pointer.\n");
        return;
    }

    // check for proper interface
    if (io->intf != &ktfs_file_iointf) {
        kprintf("KTFS Error: ktfs_file_close called on non-KTFS io object.\n");
        return;
    }

    // get pointer to ktfs_file struct
    struct ktfs_file *kf = (struct ktfs_file *)io;

    // acquire the global lock
    lock_acquire(&ktfs_global_lock);

    // check if slot is marked as in use
    if (!(kf->flags & KTFS_FILE_IN_USE)) {
        kprintf("KTFS Warning: Attempting to close an already closed file slot.\n");
        lock_release(&ktfs_global_lock);
        return;
    }

    // mark slot as free
    kf->flags &= KTFS_FILE_FREE;

    // clear interface pointer, prevents use after close
    kf->io.intf = NULL;

    // release global lock
    lock_release(&ktfs_global_lock);
}

// Inputs:
//      struct io *io: The file's I/O endpoint (within a ktfs_file struct).
//      unsigned long long pos: Byte offset within the file to start reading from.
//      void * buf: Buffer provided by the caller to store the read data.
//      long len: Maximum number of bytes to read into the buffer.
//
// Outputs:
//      long: The number of bytes actually read, error code if failure occurs.
//
// Description:
//      Reads up to len bytes from the given file. Starts at byte offset of pos
//      and copies the data into buf. The function doesn't update pos. The number
//      of bytes written can be less than len if end of file is reached or if
//      there is a unallocated block "hole" in the file.
//
// Side Effects:
//      Acquires and releases file specific lock, calls ktfs_get_data_block_num, 
//      calls cache_get_block and cache_release_block, reads data from cache,
//      modifies value pointed to by buf.
long ktfs_readat(struct io* io, unsigned long long pos, void * buf, long len)
{
    // validate inputs
    if (io == NULL || buf == NULL) {
        return -EINVAL;
    }
    if (len < 0) {
        return -EINVAL;
    }
    if (len == 0) {
        return 0;
    }

    // check interface type and acquire file struct
    if (io->intf != &ktfs_file_iointf) {
         kprintf("KTFS Error: ktfs_readat called on non-KTFS io object.\n");
         return -EBADFD;
    }
    struct ktfs_file *kf = (struct ktfs_file *)io;

    // check if filesystem is mounted
    if (!ktfs_mounted) {
        kprintf("KTFS Error: Read attempted but filesystem not mounted.\n");
        return -EIO;
    }

    // acquire lock for this file instance and check file use
    lock_acquire(&kf->lock);
    if (!(kf->flags & KTFS_FILE_IN_USE)) {
        lock_release(&kf->lock);
        kprintf("KTFS Warning: ktfs_readat called on closed file slot.\n");
        return -EBADFD; // Bad file descriptor (closed)
    }

    // determine read range based on file size
    unsigned long long file_size = kf->inode.size;

    // don't read if start position is at/past end of file
    if (pos >= file_size) {
        lock_release(&kf->lock);
        return 0;
    }

    // calculate bytes available from pos to EOF
    unsigned long long max_bytes_available = file_size - pos;

    // determine the final number of bytes to read (minimum of requested and available)
    long bytes_to_read;
    if ((unsigned long long)len > max_bytes_available) {
        bytes_to_read = (long)max_bytes_available;
    } else {
        bytes_to_read = len;
    }

    // don't read if bytes_to_read is not >= 1
    if (bytes_to_read <= 0) {
         lock_release(&kf->lock);
         return 0;
    }

    // loop through blocks and read data
    long total_bytes_read = 0;
    int result = 0; // error catching

    while (total_bytes_read < bytes_to_read) {
        // calculate current position within file for this iteration
        unsigned long long current_pos_in_file = pos + total_bytes_read;

        // determine logical block index and offset within block
        uint32_t file_block_idx = (uint32_t)(current_pos_in_file / KTFS_BLKSZ);
        uint32_t offset_in_block = (uint32_t)(current_pos_in_file % KTFS_BLKSZ);

        // find physical disk block number corresponding to logical block index
        uint32_t disk_block_num = 0;
        result = ktfs_get_data_block_num(&kf->inode, file_block_idx, &disk_block_num);

        if (result != 0) {
            // cache error
            kprintf("KTFS Error: Failed getting block num for file block idx %u (%d)\n", file_block_idx, result);
            total_bytes_read = result;
            break; // exit loop on error
        }

        if (disk_block_num == 0) {
            // reached unallocated block in file.
            break; // Stop reading
        }

        // calculate bytes to copy from the block in this iteration
        long bytes_remaining_in_op = bytes_to_read - total_bytes_read;
        long bytes_available_in_block = KTFS_BLKSZ - offset_in_block;
        long bytes_from_this_block = bytes_remaining_in_op < bytes_available_in_block
                                     ? bytes_remaining_in_op
                                     : bytes_available_in_block;

        // get physical data block from cache
        void *data_block_ptr = NULL;
        result = cache_get_block(ktfs_cache, (unsigned long long)disk_block_num * KTFS_BLKSZ, &data_block_ptr);

        if (result != 0 || data_block_ptr == NULL) {
            kprintf("KTFS Error: Failed getting data block %u from cache (%d)\n", disk_block_num, result);
            total_bytes_read = -EIO;
            // ensure block_ptr is NULL if cache_get_block failed but didn't set it
            data_block_ptr = NULL;
            break; // exit loop on error
        }

        // copy data from cached block into caller's buffer
        memcpy((char *)buf + total_bytes_read,          // destination buffer + offset
               (char *)data_block_ptr + offset_in_block, // source cache buffer + offset
               bytes_from_this_block);                  // number of bytes to copy

        // release block back to cache
        cache_release_block(ktfs_cache, data_block_ptr, 0);

        // update total number of bytes read so far
        total_bytes_read += bytes_from_this_block;

    }

    // release specific file lock
    lock_release(&kf->lock);

    // return total bytes successfully read or negative error code
    return total_bytes_read;
}


// Inputs:
//      struct io *io: Pointer to I/O endpoint (within a ktfs_file struct).
//      int cmd: Command code
//      void *arg: Argument pointer / buffer
//
// Outputs:
//      int: Command-specific return value. 0 for success on GET/SET operations,
//           block size for GETBLKSZ, negative error code on failure.
//
// Description:
//      Performs control operations on an open KTFS file. Supports getting/setting
//      file position, getting file size, and getting the
//      logical block size (1 for byte-addressable files).
//
// Side Effects:
//      Can read or modify pos within `ktfs_file` struct, 
//      acquires and releases the file-specific lock.
int ktfs_cntl(struct io *io, int cmd, void *arg) {
    int result = -ENOTSUP; // default to not supported

    // validation of parameters
    if (io == NULL) {
        return -EINVAL;
    }
    if (io->intf != &ktfs_file_iointf) {
        // non KTFS io object
        return -EBADFD;
    }

    // get ktfs_file structure (no offset since io is first elem)
    struct ktfs_file *kf = (struct ktfs_file *)io;

    // acquire lock, check if file descriptor is valid
    lock_acquire(&kf->lock);
    if (!(kf->flags & KTFS_FILE_IN_USE)) {
        lock_release(&kf->lock);
        kprintf("KTFS Warning: ktfs_file_cntl called on closed file slot.\n");
        return -EBADFD; // bad file descriptor (closed)
    }

    // handle given command
    switch (cmd) {
        // get current file position
        case IOCTL_GETPOS: {
            if (arg == NULL) {
                result = -EINVAL; // invalid buffer
            } else {
                // copy current position to argument buffer
                *(unsigned long long *)arg = kf->pos;
                result = 0;
            }
            break;
        }
        // set current file position
        case IOCTL_SETPOS: {
            if (arg == NULL) {
                result = -EINVAL; // invalid buffer
            } else {
                // read position from buffer
                unsigned long long new_pos = *(unsigned long long *)arg;
                // set field
                kf->pos = new_pos;
                result = 0;
            }
            break;
        }
        // get file size / end position
        case IOCTL_GETEND: {
            if (arg == NULL) {
                result = -EINVAL; // invalid buffer
            } else {
                // copy file size from inode data to buffer
                *(unsigned long long *)arg = kf->inode.size;
                result = 0;
            }
            break;
        }
        // get logical block size for file I/O
        case IOCTL_GETBLKSZ: {
            // files are byte-addressable with memio, so the logical block size is 1
            result = 1;
            break;
        }

        default: {
            // command not supported
            result = -ENOTSUP;
            break;
        }
    }

    // release lock and return
    lock_release(&kf->lock);
    return result;
}

// Inputs:
//
// Outputs:
//      0 on success, negative error code on failure
//
// Description:
//      Writes any buffered data from dirty blocks held in the block cache to
//      storage device. This ensures data persistence up to the point of the flush.
//
// Side Effects:
//      Calls cache_flush() on global ktfs_cache. Acquires and releases ktfs_global_lock.
int ktfs_flush(void) {
    int result = 0;

    // use lock to safely check mount status and cache pointer
    lock_acquire(&ktfs_global_lock);
    if (!ktfs_mounted) {
        lock_release(&ktfs_global_lock);
        //kprintf("KTFS Info: Flush called but filesystem not mounted.\n");
        return 0; // nothing to flush
    }

    // error state if mounted but cache is NULL
    if (ktfs_cache == NULL) {
         lock_release(&ktfs_global_lock);
         kprintf("KTFS Error: Flush called, FS mounted but cache is NULL\n");
         return -EIO;
    }
    lock_release(&ktfs_global_lock);


    // flush cache
    result = cache_flush(ktfs_cache);

    // check result
    if (result != 0) {
        kprintf("KTFS Error: Cache flush operation failed (%d).\n", result);
        // propagate the error code from cache_flush call
    }

    return result;
}
