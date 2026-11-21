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
#include "io.h"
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
long ktfs_writeat(struct io* io, unsigned long long pos, const void * buf, long len);
int ktfs_cntl(struct io *io, int cmd, void *arg);

int ktfs_create(const char* name);
int ktfs_delete(const char* name);

int ktfs_getblksz(struct ktfs_file *fd);
int ktfs_getend(struct ktfs_file *fd, void *arg);

int ktfs_flush(void);

// Helper functions
static int ktfs_find_free_file_slot();
static int ktfs_find_free_block(uint32_t *block_num_out);
static int ktfs_find_free_inode(uint16_t *inode_num_out);
static int ktfs_find_inode_by_name(const char *name, uint16_t *inode_num_out);
static int ktfs_read_inode(uint16_t inode_num, struct ktfs_inode *inode_out);
static int ktfs_write_inode(uint16_t inode_num, struct ktfs_inode *inode_data);
static int ktfs_get_data_block_num(struct ktfs_inode *inode, uint32_t file_block_idx, uint32_t *disk_block_num_out);
static int modify_bitmap_bit(uint8_t *bitmap_data, uint32_t bit_index, int set_to_one);
static int find_first_zero_bit(const uint8_t *bitmap_data);
static int ktfs_set_block_status(uint32_t block_num, int used);
static int ktfs_set_inode_status(uint16_t inode_num, int used);
static int ktfs_mark_dir_inodes_used(void);
static int ktfs_set_data_block_num(struct ktfs_inode *inode, uint16_t inode_num, uint32_t file_block_idx, uint32_t new_data_block_abs);
static int ktfs_free_inode_blocks(uint16_t inode_num, const struct ktfs_inode *inode);

// IO interace declaration
static const struct iointf ktfs_file_iointf = {
    .close = ktfs_close,
    .read = NULL,
    .write = NULL,
    .readat = ktfs_readat,
    .writeat = ktfs_writeat,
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

int fscreate(const char* name)
    __attribute__ ((alias("ktfs_create")));

int fsdelete(const char* name)
    __attribute__ ((alias("ktfs_delete")));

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

    // images from mkfs_ktfs leave inode flags clear, so mark every inode the
    // root directory references as in use before the allocator relies on them
    result = ktfs_mark_dir_inodes_used();
    if (result != 0) {
        kprintf("KTFS Error: Failed to mark directory inodes in use (%d).\n", result);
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
//      root directory, allocating a ktfs_file struct, wraps internal I/O with create_seekable_io
//      and returns seekable handle with ioptr.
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
    struct ktfs_file *kf = NULL;
    struct io *raw_ktfs_io = NULL;
    struct io *seekable_io = NULL;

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
    kf = &ktfs_open_files[file_slot_idx];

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

    // get pointer to raw io struct
    raw_ktfs_io = &kf->io;

    // wrap with seekio
    seekable_io = create_seekable_io(raw_ktfs_io);
    if(seekable_io == NULL) {
        kprintf("KTFS Error: Failed to create seekable IO wrapper.\n");
        lock_release(&kf->lock);
        lock_acquire(&ktfs_global_lock);
        kf->flags = 0;
        lock_release(&ktfs_global_lock);
        return -ENOMEM;
    }

    // set output pointer
    *ioptr = seekable_io;

    // release lock for current file
    lock_release(&kf->lock);

    // kprintf("KTFS: Opened file '%s' (inode %u) -> fd slot %d.\n", name, kf->inode_num, file_slot_idx);
    //kprintf("DEBUG ktfs_open: raw_ktfs_io=%p, raw_refcnt=%d\n",
    //    &kf->io, iorefcnt(&kf->io)); // Should print refcnt = 2
    //kprintf("DEBUG ktfs_open: seekable_io=%p, seekable_refcnt=%d\n",
    //        *ioptr, iorefcnt(*ioptr)); // Should print refcnt = 1 (*ioptr should == seekable_io)
return 0;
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
        // get proper block number into output buffer
        if(rel_block_num != 0) *disk_block_num_out = first_data_block + rel_block_num;
        // hole found
        else *disk_block_num_out = 0;
        //Special case for data block 0 in root directory inode
        if(rel_block_num == 0 && file_block_idx == 0 && (inode->size >= 12)){
            *disk_block_num_out = first_data_block + rel_block_num;
        }
        // kprintf("DEBUG: Direct lookup: file_idx=%u -> disk_blk=%u\n", file_block_idx, *disk_block_num_out); // Debug print
        return 0; // success
    }

    // calculate index relative to start of indirect blocks
    uint32_t indirect_idx_base = KTFS_NUM_DIRECT_DATA_BLOCKS;
    uint32_t blocks_per_indirect = KTFS_BLKSZ / sizeof(uint32_t); // 512 / 4 = 128

    // single indirect block
    uint32_t single_indirect_limit = indirect_idx_base + blocks_per_indirect;
    if (file_block_idx < single_indirect_limit) {
        uint32_t indirect_block_rel_num = inode->indirect; // physical block number of indirect block

        if (indirect_block_rel_num == 0) {
            *disk_block_num_out = 0; // represent hole by returning 0 absolute block num
            return 0;
        }

        uint32_t indirect_block_disk_num = first_data_block + indirect_block_rel_num;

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
        if(rel_block_num != 0) *disk_block_num_out = first_data_block + rel_block_num;
        else *disk_block_num_out = 0; // handle hole
        // kprintf("DEBUG: Single indirect lookup: file_idx=%u -> indirect_blk=%u -> idx_in=%u -> disk_blk=%u\n",
        //         file_block_idx, inode->indirect, idx_in_indirect, *disk_block_num_out); // Debug print
        return 0;   // success
    }

    // double indirect blocks
    uint32_t dindirect_idx_base = single_indirect_limit;
    uint32_t blocks_per_dindirect_level = blocks_per_indirect;
    uint32_t blocks_per_dindirect_total = blocks_per_dindirect_level  * blocks_per_dindirect_level;

    // iterate through double indirect blocks
    for (int i = 0; i < KTFS_NUM_DINDIRECT_BLOCKS; ++i) {
        uint32_t dindirect_limit = dindirect_idx_base + blocks_per_dindirect_total;
        if (file_block_idx < dindirect_limit) {
            uint32_t dindirect_block_rel_num = inode->dindirect[i];
            if (dindirect_block_rel_num == 0) {
                // kprintf("DEBUG: Double indirect block %d not allocated for file_idx=%u\n", i, file_block_idx);
                *disk_block_num_out = 0;    // hole
                return 0; // double indirect block is not allocated
            }

            // read double indirect block
            uint32_t dindirect_block_disk_num = first_data_block + dindirect_block_rel_num;
            result = cache_get_block(ktfs_cache, (unsigned long long)dindirect_block_disk_num * KTFS_BLKSZ, 
                                    &block_ptr);
            if (result != 0) {
                kprintf("KTFS Error: Failed to get double indirect block rel %u (%d)\n", dindirect_block_rel_num, result);
                return -EIO;
            }

            // calculate which entry in double indirect block points to needed indirect block
            uint32_t rel_idx = file_block_idx - dindirect_idx_base;
            uint32_t idx_in_dindirect = rel_idx / blocks_per_indirect;
            uint32_t intermediate_indirect_rel_num = ((uint32_t *)block_ptr)[idx_in_dindirect]; // physical block num of dindirect
            //uint32_t indirect_block_num = ((uint32_t *)block_ptr)[idx_in_dindirect];

            // release double indirect block
            cache_release_block(ktfs_cache, block_ptr, 0);
            block_ptr = NULL; // avoid reuse

            if (intermediate_indirect_rel_num == 0) {
                // kprintf("DEBUG: Intermediate indirect block (from dbl %d) not allocated for file_idx=%u\n", i, file_block_idx);
                *disk_block_num_out = 0; // hole
                return 0; // needed indirect block is not allocated
            }

            // read indirect block pointed to by double indirect entry
            uint32_t intermediate_indirect_disk_num = first_data_block + intermediate_indirect_rel_num;
            result = cache_get_block(ktfs_cache, (unsigned long long)intermediate_indirect_disk_num * KTFS_BLKSZ, &block_ptr);
            if (result != 0 || block_ptr == NULL) {
                kprintf("KTFS Error: Failed to get intermediate indirect block %u (%d)\n", intermediate_indirect_disk_num, result);
                return -EIO;
            }

            // calculate which entry in this indirect block points to needed data block
            uint32_t idx_in_intermediate = rel_idx % blocks_per_indirect; // offfset within indirect block
            rel_block_num  = ((uint32_t *)block_ptr)[idx_in_intermediate];

            // release intermediate indirect block
            cache_release_block(ktfs_cache, block_ptr, 0);

            if(rel_block_num != 0) {
                // add offset
                *disk_block_num_out = first_data_block + rel_block_num;
            } else {
                *disk_block_num_out = 0;
            }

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
//      struct ktfs_inode *inode: Pointer to inode structure to modify
//      uint16_t inode_num: Inode number (block number)
//      uint32_t file_block_idx: Block index in file
//      uint32_t new_data_block_abs: Absolute physical block number to point to.
//
// Outputs:
//      int: 0 on success, error code otherwise
//
// Description:
//      Updates the pointer mechanism (direct, indirect, dindirect) within the inode
//      structure (and potentially on disk) to associate file_block_idx with given 
//      absolute physical block number new_data_block_abs.
//      Allocates and zeroes intermediate indirect/dindirect blocks if they don't
//      exist and are needed to store new pointer. Converts absolute block number
//      to relative before storing. Handles clearing pointers if new_data_block_abs is 0.
//
// Side Effects:
//      Modifies pased in inode struct, may allocate blocks (updates bitmap via
//      ktfs_find_free_block), read/write inode/indirect/dindirect blocks via cache,
//      potentially calls ktfs_write_inode, calls cache_get_block and cache_release_block
static int ktfs_set_data_block_num(struct ktfs_inode *inode, uint16_t inode_num, uint32_t file_block_idx, uint32_t new_data_block_abs) {
    int result = 0;
    void *block_ptr = NULL;
    uint32_t first_data_block = 1 + ktfs_sb.bitmap_block_count + ktfs_sb.inode_block_count;
    uint32_t blocks_per_indirect = KTFS_BLKSZ / sizeof(uint32_t);

    // calculate relative block number to store
    uint32_t new_data_block_rel = (new_data_block_abs == 0) ? 0 : (new_data_block_abs - first_data_block);
    if (new_data_block_abs != 0 && new_data_block_abs < first_data_block) {
         kprintf("KTFS Error: Invalid absolute block number %u provided.\n", new_data_block_abs);
         return -EINVAL;
    }


    // direct blocks
    if (file_block_idx < KTFS_NUM_DIRECT_DATA_BLOCKS) {
        if (inode->block[file_block_idx] != new_data_block_rel) {
            inode->block[file_block_idx] = new_data_block_rel;
            // write the modified inode
            result = ktfs_write_inode(inode_num, inode);
            if (result != 0) {
                kprintf("KTFS Error: Failed writing inode %u after direct ptr update.\n", inode_num);
                return -EIO;
            }
        }
        return 0;
    }

    // single indirect block
    uint32_t indirect_idx_base = KTFS_NUM_DIRECT_DATA_BLOCKS;
    uint32_t single_indirect_limit = indirect_idx_base + blocks_per_indirect;

    if (file_block_idx < single_indirect_limit) {
        uint32_t indirect_block_rel = inode->indirect;
        uint32_t indirect_block_abs = 0;

        // check if indirect block needs allocation
        if (indirect_block_rel == 0) {
            if (new_data_block_rel == 0) {
                return 0; // indirect block doesn't exist
            }
            // allocate indirect block
            result = ktfs_find_free_block(&indirect_block_abs);
            if (result != 0) return -ENODATABLKS;

            // zero new indirect block
            result = cache_get_block(ktfs_cache, (unsigned long long)indirect_block_abs * KTFS_BLKSZ, &block_ptr);
            if (result != 0 || block_ptr == NULL) {
                kprintf("KTFS Error: Failed to get/zero indirect blk %u.\n", indirect_block_abs);
                ktfs_set_block_status(indirect_block_abs, 0); // free block
                return -EIO;
            }
            memset(block_ptr, 0, KTFS_BLKSZ);
            cache_release_block(ktfs_cache, block_ptr, 1); // release dirty
            block_ptr = NULL;

            // update inode pointer to this new indirect block
            indirect_block_rel = indirect_block_abs - first_data_block;
            inode->indirect = indirect_block_rel;
            result = ktfs_write_inode(inode_num, inode); // write inode
            if (result != 0) {
                kprintf("KTFS Error: Failed writing inode %u after indirect alloc.\n", inode_num);
                ktfs_set_block_status(indirect_block_abs, 0); // free block
                inode->indirect = 0;
                return -EIO;
            }
        } else {
            indirect_block_abs = first_data_block + indirect_block_rel;
        }

        // write data block pointer into indirect block
        result = cache_get_block(ktfs_cache, (unsigned long long)indirect_block_abs * KTFS_BLKSZ, &block_ptr);
        if (result != 0 || block_ptr == NULL) {
            kprintf("KTFS Error: Failed getting indirect block %u to write ptr.\n", indirect_block_abs);
            return -EIO;
        }

        uint32_t idx_in_indirect = file_block_idx - indirect_idx_base;
        ((uint32_t *)block_ptr)[idx_in_indirect] = new_data_block_rel; // write relative data ptr

        cache_release_block(ktfs_cache, block_ptr, 1); // indirect block dirty release
        return 0;
    }

    // double indirect blocks
    uint32_t dindirect_idx_base = single_indirect_limit;
    uint32_t blocks_per_dindirect_level = blocks_per_indirect;
    uint32_t blocks_per_dindirect_total = blocks_per_dindirect_level * blocks_per_dindirect_level;

    for (int i = 0; i < KTFS_NUM_DINDIRECT_BLOCKS; ++i) {
        uint32_t dindirect_limit = dindirect_idx_base + blocks_per_dindirect_total;

        if (file_block_idx < dindirect_limit) {
            uint32_t dindirect_block_rel = inode->dindirect[i]; // top level double indirect block (relative)
            uint32_t dindirect_block_abs = 0;

            // Check if top level double indirect block needs allocation
            if (dindirect_block_rel == 0) {
                if (new_data_block_rel == 0) return 0;

                result = ktfs_find_free_block(&dindirect_block_abs);
                if (result != 0) return -ENODATABLKS;

                // zero block
                result = cache_get_block(ktfs_cache, (unsigned long long)dindirect_block_abs * KTFS_BLKSZ, &block_ptr);
                if (result != 0 || block_ptr == NULL) { 
                    kprintf("KTFS Error: Failed to get/zero dindirect blk %u.\n", dindirect_block_abs);
                    ktfs_set_block_status(dindirect_block_abs, 0); // free block
                    return -EIO; 
                }
                memset(block_ptr, 0, KTFS_BLKSZ);
                cache_release_block(ktfs_cache, block_ptr, 1);
                block_ptr = NULL;

                // Update inode
                dindirect_block_rel = dindirect_block_abs - first_data_block;
                inode->dindirect[i] = dindirect_block_rel;
                result = ktfs_write_inode(inode_num, inode);
                if (result != 0) { 
                    kprintf("KTFS Error: Failed writing inode %u after dindirect alloc.\n", inode_num);
                    ktfs_set_block_status(dindirect_block_abs, 0); // free block
                    inode->dindirect[i] = 0;
                    return -EIO; 
                }
            } else {
                dindirect_block_abs = first_data_block + dindirect_block_rel;
            }

            // get top level double indirect block
            result = cache_get_block(ktfs_cache, (unsigned long long)dindirect_block_abs * KTFS_BLKSZ, &block_ptr);
            if (result != 0 || block_ptr == NULL) {
                kprintf("KTFS Error: Failed getting top level dindirect block %u \n", dindirect_block_abs);
                return -EIO;
            }

            uint32_t rel_idx_in_dindirect_range = file_block_idx - dindirect_idx_base;
            uint32_t idx_in_dindirect_block = rel_idx_in_dindirect_range / blocks_per_dindirect_level;
            uint32_t intermediate_indirect_rel = ((uint32_t *)block_ptr)[idx_in_dindirect_block];
            uint32_t intermediate_indirect_abs = 0;
            int top_level_block_dirty = 0; // track if top level block modified

            // check if intermediate indirect block needs allocation
            if (intermediate_indirect_rel == 0) {
                if (new_data_block_rel == 0) {
                    cache_release_block(ktfs_cache, block_ptr, 0); // release top level
                    return 0;
                }

                // allocate intermediate block
                result = ktfs_find_free_block(&intermediate_indirect_abs);
                if (result != 0) {
                    cache_release_block(ktfs_cache, block_ptr, 0); // release top level block
                    return -ENODATABLKS;
                }

                // zero intermediate block
                void *inter_block_ptr = NULL;
                result = cache_get_block(ktfs_cache, (unsigned long long)intermediate_indirect_abs * KTFS_BLKSZ, &inter_block_ptr);
                if (result != 0 || inter_block_ptr == NULL) {
                    kprintf("KTFS Error: Failed get/zero intermediate block %u.\n", intermediate_indirect_abs);
                    ktfs_set_block_status(intermediate_indirect_abs, 0); // free allocated intermediate block
                    cache_release_block(ktfs_cache, block_ptr, 0); // release top level block
                    return -EIO;
                }
                memset(inter_block_ptr, 0, KTFS_BLKSZ);
                cache_release_block(ktfs_cache, inter_block_ptr, 1); //release zeroed intermediate block

                // update pointer in top level block
                intermediate_indirect_rel = intermediate_indirect_abs - first_data_block;
                ((uint32_t *)block_ptr)[idx_in_dindirect_block] = intermediate_indirect_rel;
                top_level_block_dirty = 1; // mark top level dirty
            } else {
                intermediate_indirect_abs = first_data_block + intermediate_indirect_rel;
            }

            // release top level block
            cache_release_block(ktfs_cache, block_ptr, top_level_block_dirty);
            block_ptr = NULL;

            // get intermediate block to write final data pointer
            result = cache_get_block(ktfs_cache, (unsigned long long)intermediate_indirect_abs * KTFS_BLKSZ, &block_ptr);
            if (result != 0 || block_ptr == NULL) {
                kprintf("KTFS Error: Failed getting intermediate block %u .\n", intermediate_indirect_abs);
                return -EIO;
            }

            uint32_t idx_in_intermediate_block = rel_idx_in_dindirect_range % blocks_per_dindirect_level;
            ((uint32_t *)block_ptr)[idx_in_intermediate_block] = new_data_block_rel; // write relative data ptr

            cache_release_block(ktfs_cache, block_ptr, 1); // mark intermediate block dirty
            return 0;
        }
        // move base index for next double indirect block
        dindirect_idx_base = dindirect_limit;
    }


    // out of range
    kprintf("KTFS Error: file_block_idx %u is out of range in set_data_block_num().\n", file_block_idx);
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
    kf->flags &= ~KTFS_FILE_IN_USE;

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
//      struct io* io: The file's I/O endpoint (within a ktfs_file struct).
//      unsigned long long pos: Byte offset in the file
//      const void * buf: buffer pointer that contains data to write to file
//      long len: Max number of bytes to write from buffer
//
// Outputs:
//      long: The number of bytes actually written, error code if failure occurs.
//
// Description:
//      Write up to len bytes from the buffer to the file represented by the io parameter,
//      this starts at pos. The function doesn't update kf->pos and doesn't increase file size.
//      Writes are truncated to the end of file bound.
//
// Side Effects:
//      Acquires and releases file specific lock, calls ktfs_get_data_block_num, calls
//      cache_get_block and cache_release_block, modifies blocks in the cache and marks them dirty.
long ktfs_writeat(struct io* io, unsigned long long pos, const void * buf, long len) {
    // validate parameters
    if (io == NULL || buf == NULL) {
        return -EINVAL;
    }
    if (len < 0) {
        return -EINVAL;
    }
    if (len == 0) {
        return 0;
    }

    // check interface type and get struct
    if(io->intf != &ktfs_file_iointf) {
        kprintf("KTFS Error: ktfs_writeat called on non-KTFS io object.\n");
        return -EBADFD;
    }
    struct ktfs_file *kf = (struct ktfs_file *) io;

    // check if filesys is mounted
    if(!ktfs_mounted) {
        kprintf("KTFS Error: Writeat called but filesystem not mounted.\n");
        return -EIO;
    }

    // acquire lock for file instance and check use flag
    lock_acquire(&kf->lock);
    if(!(kf->flags & KTFS_FILE_IN_USE)) {
        lock_release(&kf->lock);
        kprintf("KTFS Warning: ktfs_writeat called on closed file slot.\n");
        return -EBADFD;
    }

    // find write range based on file size
    unsigned long long file_size = kf->inode.size;

    if(pos >= file_size) {
        lock_release(&kf->lock);
        return 0;
    }

    // calculate how many bytes from end of file pos is
    unsigned long long max_bytes_writable = file_size - pos;

    // determine the final number of bytes to write
    long bytes_to_write;
    if((unsigned long long)len > max_bytes_writable) {
        bytes_to_write = (long)max_bytes_writable;
    } 
    else bytes_to_write = len;

    // extra check for bounds
    if(bytes_to_write <= 0) {
        lock_release(&kf->lock);
        return 0;
    }

    // loop through blocks and write the data
    long total_bytes_written = 0;
    int result = 0;

    while(total_bytes_written < bytes_to_write) {
        // calculate current pos
        unsigned long long current_pos_in_file = pos + total_bytes_written;

        // determine block index and offset
        uint32_t file_block_idx = (uint32_t)(current_pos_in_file / KTFS_BLKSZ);
        uint32_t block_offset = (uint32_t)(current_pos_in_file % KTFS_BLKSZ);

        // find physical disk block number for the file idx
        uint32_t disk_block_num = 0;
        result = ktfs_get_data_block_num(&kf->inode, file_block_idx, &disk_block_num);

        if(result != 0) {
            // error for finding block num
            kprintf("KTFS Error: Failed to get block num for file block idx in writeat");
            total_bytes_written = result;
            break;
        }

        if(disk_block_num == 0) {
            // unallocated block
            kprintf("KTFS Error, Attempted write to unallocated block at file block idx %u inside writeat.\n", file_block_idx);
            total_bytes_written = -EIO;
            break;
        }

        // calculate how many bytes to write to this block
        long bytes_remaining = bytes_to_write - total_bytes_written;
        long bytes_available_in_block = KTFS_BLKSZ - block_offset;
        long bytes_for_this_block = bytes_remaining < bytes_available_in_block ? bytes_remaining : bytes_available_in_block;

        // get physical data block through cache
        void *data_block_ptr = NULL;
        result = cache_get_block(ktfs_cache, (unsigned long long)disk_block_num * KTFS_BLKSZ, &data_block_ptr);

        if(result != 0 || data_block_ptr == NULL) {
            kprintf("KTFS Error: Failed to get data block %u from cache (%d) in writeat.\n", disk_block_num, result);
            total_bytes_written = -EIO;
            data_block_ptr = NULL;
            break;
        }
        
        // copy data from buffer into cached block
        memcpy((char*)data_block_ptr + block_offset, (const char*)buf + total_bytes_written, bytes_for_this_block);

        // release block, mark as dirty
        cache_release_block(ktfs_cache, data_block_ptr, 1);

        // update total number of bytes written
        total_bytes_written += bytes_for_this_block;
    }

    // release file specific lock
    lock_release(&kf->lock);

    return total_bytes_written; // either returns bytes written or error code (negative)
}

// Inputs: 
//      uint16_t inode_num: Index number of inode to write
//      struct ktfs_inode *inode_data: Pointer to inode struct containing data to write
//
// Outputs:
//      int: 0 on success, error code on failure
//
// Description:
//      Writes provided inode data to inode table on disk through the block cache
//
// Side Effects:
//      Calls cache_get_block and cache_release_block, reads inode table block containing 
//      target inode and modifies it, may mark block as dirty
static int ktfs_write_inode(uint16_t inode_num, struct ktfs_inode *inode_data) {
    // validate parameters
    if(inode_data == NULL) return -EINVAL;

    // check if filesys is mounted
    if(!ktfs_mounted) {
        kprintf("KTFS Error: Writeat called but filesystem not mounted.\n");
        return -EIO;
    }

    // calculate which block contains inode and offset inside
    uint32_t inodes_per_block = KTFS_BLKSZ / sizeof(struct ktfs_inode);
    uint32_t inode_block_offset = inode_num / inodes_per_block;
    uint32_t index_in_block = inode_num % inodes_per_block;

    if(inode_block_offset >= ktfs_sb.inode_block_count) {
        kprintf("KTFS Error: Inode number %u out of range.\n", inode_num);
        return -EINVAL;
    }

    // caluclate absolute disk block nmber for inode table block
    uint32_t inode_disk_block_num = 1 + ktfs_sb.bitmap_block_count + inode_block_offset;

    // inode block from cache
    void *inode_block_ptr = NULL;
    int result = cache_get_block(ktfs_cache, (unsigned long long)inode_disk_block_num * KTFS_BLKSZ, &inode_block_ptr);

    if (result != 0 || inode_block_ptr == NULL) {
        kprintf("KTFS Error: Failed to get inode block %u .\n", inode_disk_block_num);
        return -EIO;
    }

    // calculate memory address of target inode slot in block
    struct ktfs_inode *target_inode_slot = ((struct ktfs_inode *)inode_block_ptr) + index_in_block;

    // copy inode data into cached block
    memcpy(target_inode_slot, inode_data, sizeof(struct ktfs_inode));

    cache_release_block(ktfs_cache, inode_block_ptr, 1); // release dirty block

    return 0;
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
        // set a new end
        case IOCTL_SETEND: {
            if(arg == NULL) {
                result = -EINVAL;
                break;
            }

            unsigned long long new_size = *(unsigned long long *)arg;
            unsigned long long current_size = kf->inode.size;
            

            if(new_size == current_size) result = 0;
            else if(new_size > current_size) {
                uint32_t first_needed_block_idx;
                 if (current_size == 0) {
                    first_needed_block_idx = 0;
                 } else {
                     // index of block after last byte
                     first_needed_block_idx = current_size / KTFS_BLKSZ;
                     if (current_size % KTFS_BLKSZ != 0) {
                        first_needed_block_idx++;
                     }
                 }
                 // index of block with last byte of new size
                 uint32_t last_needed_block_idx = (new_size == 0) ? (uint32_t)-1 : (new_size - 1) / KTFS_BLKSZ;
                
                result = 0;
                for(uint32_t i = first_needed_block_idx; i <= last_needed_block_idx; i++) {
                    uint32_t current_disk_block = 0;
                    int ret_val = ktfs_get_data_block_num(&kf->inode, i, &current_disk_block);
                    if(ret_val < 0) { // index > max file size
                        result = ret_val;
                        kprintf("SETEND Error: Failed lookup for block %u.\n", i);
                        break;
                    }
                    // block not allocated
                    if(current_disk_block == 0) {
                        uint32_t new_block_abs = 0;
                        int alloc_ret_val = ktfs_find_free_block(&new_block_abs);
                        if(alloc_ret_val != 0) {
                            kprintf("SETEND Error: No free blocks to extend file.\n");
                            result = -ENODATABLKS;
                            break;
                        }
                        // update inode and indirect pointers
                        int update_ret_val = ktfs_set_data_block_num(&kf->inode, kf->inode_num, i, new_block_abs);

                        if(update_ret_val != 0) {
                            kprintf("SETEND Error: Failed to set pointer for new block %u.\n", new_block_abs);
                             // pointer update failed, free the block
                             ktfs_set_block_status(new_block_abs, 0);
                             result = update_ret_val;
                             break;
                        }

                        // zero out new block
                        void *new_block_ptr = NULL;
                        int cache_ret_val = cache_get_block(ktfs_cache, 
                                                (unsigned long long)new_block_abs * KTFS_BLKSZ, &new_block_ptr);
                        if(cache_ret_val == 0 && new_block_ptr != NULL) {
                            memset(new_block_ptr, 0, KTFS_BLKSZ);
                            cache_release_block(ktfs_cache, new_block_ptr, 1); // release dirty block
                        } else {
                            kprintf("SETEND Error: Failed to zero new block %u.\n", new_block_abs);
                            ktfs_set_data_block_num(&kf->inode, kf->inode_num, i, 0); // clear ptr
                            ktfs_set_block_status(new_block_abs, 0); // free block
                            result = -EIO;
                            break;
                        }
                    }
                    // if current_disk_block != 0, block already exists
                }

                // update size and write inode after success
                if(result == 0) {
                    kf->inode.size = new_size;
                    int write_ret_val = ktfs_write_inode(kf->inode_num, &kf->inode);
                    if(write_ret_val != 0) {
                        kprintf("SETEND Error: Failed to write updated inode %u.\n", kf->inode_num);
                        result = -EIO;
                    }
                }
            } else {
                kprintf("SETEND: Truncation not implemented");
                result = -ENOTSUP;
            }
            break;
        }
        // get logical block size for file I/O
        case IOCTL_GETBLKSZ: {
            result = KTFS_BLKSZ;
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
//      uint16_t inode_num: inode number to modify
//      int used: 1 to mark as used, 0 for free
//
// Outputs:
//      int: 0 on success, error code otherwise
//
// Description:
//      Sets allocation status of an inode by modifying flag
//
// Side Effects:
//      Reads inode block, modifies flag, writes inode block, may marks block as dirty
static int ktfs_set_inode_status(uint16_t inode_num, int used) {
    struct ktfs_inode temp_inode;
    int result;

    // read current inode data
    result = ktfs_read_inode(inode_num, &temp_inode);
    if (result != 0) {
        kprintf("KTFS Error: Failed read inode %u.\n", inode_num);
        return result;
    }

    // modify flags
    uint8_t original_flags = temp_inode.flags;
    if (used) {
        temp_inode.flags |= KTFS_INODE_FLAG_IN_USE;
    } else {
        temp_inode.flags &= ~KTFS_INODE_FLAG_IN_USE;
    }

    // write back only if flags changed
    if (temp_inode.flags != original_flags) {
        result = ktfs_write_inode(inode_num, &temp_inode);
        if (result != 0) {
            kprintf("KTFS Error: Failed write inode %u.\n", inode_num);
            return result;
        }
    }

    return 0;
}

// Inputs:
//      None
//
// Outputs:
//      int: 0 on success, error code otherwise
//
// Description:
//      Scans every entry in the root directory and sets KTFS_INODE_FLAG_IN_USE
//      on the inode it references. Called at mount so that ktfs_find_free_inode
//      never hands out an inode that already belongs to a file.
//
// Side Effects:
//      Reads root directory blocks via cache, may write inode blocks
static int ktfs_mark_dir_inodes_used(void) {
    struct ktfs_inode root_inode;
    uint16_t found[KTFS_BLKSZ / sizeof(struct ktfs_dir_entry)];
    uint32_t max_inodes = ktfs_sb.inode_block_count * (KTFS_BLKSZ / sizeof(struct ktfs_inode));
    int result;

    result = ktfs_read_inode(ktfs_sb.root_directory_inode, &root_inode);
    if (result != 0)
        return result;

    for (uint32_t off = 0; off < root_inode.size; off += KTFS_BLKSZ) {
        uint32_t disk_block_num = 0;
        void *dir_block_ptr = NULL;
        int nfound = 0;

        result = ktfs_get_data_block_num(&root_inode, off / KTFS_BLKSZ, &disk_block_num);
        if (result != 0)
            return result;
        if (disk_block_num == 0)
            continue; // hole in directory data

        result = cache_get_block(ktfs_cache, (unsigned long long)disk_block_num * KTFS_BLKSZ, &dir_block_ptr);
        if (result != 0 || !dir_block_ptr)
            return -EIO;

        // collect inode numbers first so no block is held while inodes are written
        struct ktfs_dir_entry *dentries = dir_block_ptr;
        for (uint32_t i = 0; i < KTFS_BLKSZ / sizeof(struct ktfs_dir_entry); i++) {
            if (off + i * sizeof(struct ktfs_dir_entry) >= root_inode.size)
                break;
            if (dentries[i].inode != 0 && dentries[i].inode < max_inodes)
                found[nfound++] = dentries[i].inode;
        }
        cache_release_block(ktfs_cache, dir_block_ptr, 0);

        for (int i = 0; i < nfound; i++) {
            result = ktfs_set_inode_status(found[i], 1);
            if (result != 0)
                return result;
        }
    }

    return 0;
}

// Inputs:
//      uint16_t *inode_num_out: Pointer to store found free inode number
//
// Outputs:
//      int: 0 on success, error code otherwise
//
// Description:
//      Finds first free inode number by checking KTFS_INODE_FLAG_IN_USE
//
// Side Effects:
//      Reads inode struct via cache
static int ktfs_find_free_inode(uint16_t *inode_num_out) {
    struct ktfs_inode temp_inode;
    int result;
    uint32_t max_inodes = ktfs_sb.inode_block_count * (KTFS_BLKSZ / sizeof(struct ktfs_inode));

    if (!inode_num_out) return -EINVAL;
    *inode_num_out = 0;

    // skip root directory
    for (uint16_t i = 1; i < max_inodes; i++) {
        result = ktfs_read_inode(i, &temp_inode);
        if (result != 0) {
            kprintf("KTFS Error: Failed reading inode %u.\n", i);
            return -EIO;
        }

        // check if flag is not set
        if (!(temp_inode.flags & KTFS_INODE_FLAG_IN_USE)) {
            *inode_num_out = i;
            return 0;
        }
    }

    kprintf("KTFS Info: No free inodes found.\n");
    return -ENOINODEBLKS;
}

// Inputs:
//      const char *name: The name of the file to create. (Must not contain '/', be NULL or empty, 
//                          or have length exceeding KTFS_MAX_FILENAME_LEN
//
// Outputs:
//      int: 0 on success, error code otherwise
//
// Description:
//      Creates a new, empty file in the root directory. Finds and allocates free inode,
//      initializes and write inode struct, allocates root directory data block when needed,
//      writes new dentry, updates root directory inode size.
//
// Side Effects:
//      Modifies inode bitmap, modifies root directory, modifies inode table, marks cache blocks dirty,
//      acquires and releases global lock, can flush the cache
int ktfs_create(const char *name) {
    int result = 0;
    uint16_t existing_inode_num = 0;
    uint16_t new_inode_num = 0;
    struct ktfs_inode temp_inode;
    struct ktfs_inode root_inode;
    uint32_t root_inode_num = 0;
    int inode_allocated = 0;         // flag for allocated inode bitmap bit
    int dir_block_allocated = 0;     // flag for allocated dir data block
    uint32_t new_dir_data_block = 0; // holds allocated dir block number

    // validate parameters
    if(!name || *name == '\0') return -EINVAL;
    if(strchr(name, '/') != NULL) return -EINVAL;
    if(strlen(name) > KTFS_MAX_FILENAME_LEN) return -EINVAL;

    if(!ktfs_mounted || ktfs_cache == NULL) return -EIO;

    // calculate data block offset
    uint32_t first_data_block = 1 + ktfs_sb.bitmap_block_count + ktfs_sb.inode_block_count;

    // acquire ktfs lock
    lock_acquire(&ktfs_global_lock);

    // check if file already exists
    result = ktfs_find_inode_by_name(name, &existing_inode_num);
    if(result == 0) {
        // file name already present in ktfs
        kprintf("KTFS Error: File %s already exists (inode %u) create fail.\n", name, existing_inode_num);
        lock_release(&ktfs_global_lock);
        return -EINVAL;
    } else if(result != -ENOENT) {
        kprintf("KTFS Error: Error checking if file %s exists in create().\n", name);
        lock_release(&ktfs_global_lock);
        return result;
    }
    // result is -ENOENT, means file name can't be found in filesys

    // finda nd allocate free inode
    result = ktfs_find_free_inode(&new_inode_num);
    if(result != 0) {
        kprintf("KTFS Error: No free inodes available.\n");
        lock_release(&ktfs_global_lock);
        return -ENOINODEBLKS;
    }

    result = ktfs_set_inode_status(new_inode_num, 1); // mark used
    if (result != 0) {
         kprintf("KTFS Error: Failed to mark inode %u as used.\n", new_inode_num);
         lock_release(&ktfs_global_lock);
         return -EIO;
    }
    inode_allocated = 1;

    // initialize and write new inode struct
    memset(&temp_inode, 0, sizeof(struct ktfs_inode)); // zero the struct
    temp_inode.size = 0; // set zero size
    temp_inode.flags = KTFS_INODE_FLAG_IN_USE;
    result = ktfs_write_inode(new_inode_num, &temp_inode);
    if (result != 0) {
        kprintf("KTFS Error: Failed to write new inode %u struct.\n", new_inode_num);
        if (inode_allocated) ktfs_set_inode_status(new_inode_num, 0); // rollback bitmap
        lock_release(&ktfs_global_lock);
        return -EIO;
    }
    // kprintf("KTFS Create(): Initialized and wrote inode %u.\n", new_inode_num);

    // make directory entry info
    struct ktfs_dir_entry new_dentry;
    memset(&new_dentry, 0, sizeof(struct ktfs_dir_entry));
    new_dentry.inode = new_inode_num;
    strncpy(new_dentry.name, name, KTFS_MAX_FILENAME_LEN);
    // ensure null termination
    new_dentry.name[KTFS_MAX_FILENAME_LEN] = '\0';

    // find location and write dentry
    // read root dir inode
    root_inode_num = ktfs_sb.root_directory_inode;
    result = ktfs_read_inode(root_inode_num, &root_inode);
    if(result != 0) {
        kprintf("KTFS Error: Failed to read root inode %u in create().\n", root_inode_num);
        if(inode_allocated) ktfs_set_inode_status(new_inode_num, 0); // rollback bitmap
        lock_release(&ktfs_global_lock);
        return -EIO;
    }

    // calculate offset for new entry
    unsigned long long new_entry_offset = root_inode.size;
    uint32_t file_block_idx = (uint32_t)(new_entry_offset / KTFS_BLKSZ);
    uint32_t block_offset = (uint32_t)(new_entry_offset % KTFS_BLKSZ);

    // check if adding this entry requires extending block bounds
    int need_new_block = (block_offset == 0 && new_entry_offset > 0);
    
    // get disk block num for target directory data block
    uint32_t dir_data_disk_block_num = 0;
    result = ktfs_get_data_block_num(&root_inode, file_block_idx, &dir_data_disk_block_num);
    if(result < 0) {
        kprintf("KTFS Error: Root dir block lookup failed for idx %u in create().\n", file_block_idx);
        if (inode_allocated) ktfs_set_inode_status(new_inode_num, 0); // rollback bitmap
        lock_release(&ktfs_global_lock);
        return result;
    }

    // apply block offset
    if(root_inode_num == 0 && file_block_idx == 0 && 
        dir_data_disk_block_num == 0 && root_inode.size > 0) {
        dir_data_disk_block_num = first_data_block;
        need_new_block = 0;
    }

    // allocate new block for directory if necessary
    if(dir_data_disk_block_num == 0 || need_new_block) {
        uint32_t new_dir_data_block = 0;
        result = ktfs_find_free_block(&new_dir_data_block);
        if(result != 0) {
            kprintf("KTFS Error: No free data blocks for root directory extension indside create().\n");
            lock_release(&ktfs_global_lock);
            return -ENODATABLKS;
        }
        dir_block_allocated = 1; // track allocation

        result = ktfs_set_data_block_num(&root_inode, root_inode_num, file_block_idx, new_dir_data_block);
        if(result != 0) {
            kprintf("KTFS Error: Failed to set pointer for new dir block %u (idx %u).\n", new_dir_data_block, file_block_idx);
            // rollback, free dir data block and inode
            if (dir_block_allocated) ktfs_set_block_status(new_dir_data_block, 0);
            if (inode_allocated) ktfs_set_inode_status(new_inode_num, 0);
            lock_release(&ktfs_global_lock);
            return (result == -ENODATABLKS) ? -ENODATABLKS : -EIO;
        }

        // zero out new block before writing
        void *dir_block_ptr_zero = NULL;
        result = cache_get_block(ktfs_cache, (unsigned long long)dir_data_disk_block_num * KTFS_BLKSZ,
                                    &dir_block_ptr_zero);
        if(result == 0 && dir_block_ptr_zero != NULL) {
            memset(dir_block_ptr_zero, 0, KTFS_BLKSZ);
            cache_release_block(ktfs_cache, dir_block_ptr_zero, 1); // release block as dirty
        } else {
            kprintf("KTFS Warning: Failed to get/zero new dir block %u in create().\n", dir_data_disk_block_num);
            // rollback, undo pointer set, free dir block, free inode
            ktfs_set_data_block_num(&root_inode, root_inode_num, file_block_idx, 0); 
            if (dir_block_allocated) ktfs_set_block_status(new_dir_data_block, 0); 
            if (inode_allocated) ktfs_set_inode_status(new_inode_num, 0);
            lock_release(&ktfs_global_lock);
            return -EIO;
        }
        // use newly allocated block for subsequent dentry write
        dir_data_disk_block_num = new_dir_data_block;
        block_offset = 0;

    }
    // sanity check for valid data block number
    if(dir_data_disk_block_num == 0) {
        kprintf("KTFS Error: Target directory block resolved to 0 before dentry write (logical_idx %u).\n", file_block_idx);
        // rollback
        if (dir_block_allocated) {
            // try to undo pointer update
            ktfs_set_data_block_num(&root_inode, root_inode_num, file_block_idx, 0);
            ktfs_set_block_status(new_dir_data_block, 0); // free block
        }
        if (inode_allocated) {
            ktfs_set_inode_status(new_inode_num, 0); // free inode
        }
        lock_release(&ktfs_global_lock);
        return -EIO;
    }
    // write directory entry to block
    void *dir_block_ptr = NULL;
    result = cache_get_block(ktfs_cache, (unsigned long long)dir_data_disk_block_num * KTFS_BLKSZ, &dir_block_ptr);
    if (result != 0 || dir_block_ptr == NULL) {
        kprintf("KTFS Error: Failed to get dir data block %u for writing in create().\n", dir_data_disk_block_num);
        // roll back
        if (dir_block_allocated) {
            ktfs_set_data_block_num(&root_inode, root_inode_num, file_block_idx, 0); // clear ptr
            ktfs_set_block_status(new_dir_data_block, 0); // Free block
        }
        if (inode_allocated) ktfs_set_inode_status(new_inode_num, 0);
        lock_release(&ktfs_global_lock);
        return -EIO;
    }

    memcpy((char*) dir_block_ptr + block_offset, &new_dentry, sizeof(struct ktfs_dir_entry));
    cache_release_block(ktfs_cache, dir_block_ptr, 1); // release dirty block

    // update root inode size and write back
    root_inode.size = new_entry_offset + sizeof(struct ktfs_dir_entry);
    result = ktfs_write_inode(root_inode_num, &root_inode); // write final size update
    if(result != 0) {
        kprintf("KTFS Error: Failed to write updated root inode %u in create().\n", root_inode_num);
        lock_release(&ktfs_global_lock);
        return -EIO;
    }

    // kprintf("KTFS Info: Updated root inode size to %llu.\n", root_inode.size);
    // write back modified bitmap block
    result = cache_flush(ktfs_cache);
    if(result != 0) {
        kprintf("KTFS Error: Cache flush failed in create() - FS inconsistent.\n");
        lock_release(&ktfs_global_lock);
        return -EIO;
    }

    // release lock and return
    lock_release(&ktfs_global_lock);
    // kprintf("KTFS Info: Successfully created file '%s' (inode %u).\n", name, new_inode_num);
    return 0;
}

// Inputs:
//      const char *name: File name
//
// Outputs:
//      int: 0 on success, error code otherwise
//
// Description:
//      Finds file by name, closes all open instances, frees associated data and ptr blocks,
//      clears and frees inode, removes dentry from root directory, flushes the change to disk.
//
// Side Effects:
//      Modifies inode table, modifies data bitmap and inode bitmap, 
//      modifies root directory data block, modifies root inode, closes open file descriptor for 
//      specified file, acquires and releases global lock, flushes cache.
int ktfs_delete(const char * name) {
    int result = 0;
    uint16_t inode_num = 0; // inode num of file
    struct ktfs_inode inode_to_delete;
    struct ktfs_inode root_inode;
    uint32_t root_inode_num = 0;
    //uint32_t first_data_block = 0;

    // validation and setup
    if(!name || *name == '\0') return -EINVAL;
    if(strchr(name, '/') != NULL) return -EINVAL;
    if(strlen(name) > KTFS_MAX_FILENAME_LEN) return -EINVAL;
    if(!ktfs_mounted || ktfs_cache == NULL) return -EIO;

    //first_data_block = 1 + ktfs_sb.bitmap_block_count + ktfs_sb.inode_block_count;
    root_inode_num = ktfs_sb.root_directory_inode;

    // acquire global lock
    lock_acquire(&ktfs_global_lock);

    // find inode
    result = ktfs_find_inode_by_name(name, &inode_num);
    if(result != 0) {
        if (result == -ENOENT) {
            kprintf("KTFS Delete: File %s not found for deletion.\n", name);
        } else {
            kprintf("KTFS Delete Error: Finding file %s failed.\n", name);
        }
        lock_release(&ktfs_global_lock);
        return result;
    }

    // don't delete root directory
    if(inode_num == root_inode_num) {
        kprintf("KTFS Error: Attempted to delete root directory.\n");
        lock_release(&ktfs_global_lock);
        return -EINVAL;
    }

    // close open file descriptors
    for(int i=0; i<KTFS_MAX_OPEN_FILES; i++) {
        struct ktfs_file *kf = &ktfs_open_files[i];
        lock_acquire(&kf->lock); // acquire file lock
        if ((kf->flags & KTFS_FILE_IN_USE) && (kf->inode_num == inode_num)) {
            kf->flags = 0; // mark free
            kf->io.intf = NULL;
        }
        lock_release(&kf->lock); // release file lock
    }

    // read inode for block ptr
    result = ktfs_read_inode(inode_num, &inode_to_delete);
    if(result != 0) {
        kprintf("KTFS Error: Failed to read inode %u for deleting.\n", inode_num);
        lock_release(&ktfs_global_lock);
        return -EIO;
    }

    // free data blocks and ptr blocks
    result = ktfs_free_inode_blocks(inode_num, &inode_to_delete);
    if(result != 0) {
        kprintf("KTFS Error: Failed to free blocks for inode %u.\n", inode_num);
        lock_release(&ktfs_global_lock);
        return -EIO;
    }

    // clear and free inode
    memset(&inode_to_delete, 0, sizeof(struct ktfs_inode));
    
    result = ktfs_write_inode(inode_num, &inode_to_delete);
    if(result != 0) {
        kprintf("KTFS Error: Failed to zero inode %u.\n", inode_num);
        lock_release(&ktfs_global_lock);
        return -EIO;
    }
    
    // remove dentry
    result = ktfs_read_inode(root_inode_num, &root_inode);
    if(result != 0) {
        kprintf("KTFS Error: Failed to read root inode %u.\n", root_inode_num);
        lock_release(&ktfs_global_lock);
        return -EIO;
    }

    long found_entry_offset = -1;
    uint32_t found_entry_block_abs = 0;
    long last_entry_offset = -1;
    //uint32_t last_entry_block_abs = 0;
    struct ktfs_dir_entry last_dentry_data; // To store the last entry if needed

    unsigned long long bytes_scanned = 0;
    unsigned long long current_root_size = root_inode.size;

    // scan for entry to delete and last entry
    while(bytes_scanned < current_root_size) {
        uint32_t file_block_idx = (uint32_t)(bytes_scanned / KTFS_BLKSZ);
        uint32_t offset_in_block = (uint32_t)(bytes_scanned % KTFS_BLKSZ);
        uint32_t current_dir_block_abs = 0;

        result = ktfs_get_data_block_num(&root_inode, file_block_idx, &current_dir_block_abs);
        if (result < 0 || current_dir_block_abs == 0) {
            kprintf("KTFS Error: Failed to retrieve data block num %u.\n", file_block_idx);
            lock_release(&ktfs_global_lock); 
            return -EIO;
        }

        void *dir_block_ptr = NULL;
        result = cache_get_block(ktfs_cache, (unsigned long long)current_dir_block_abs * KTFS_BLKSZ, &dir_block_ptr);
        if (result != 0 || dir_block_ptr == NULL) {
            kprintf("KTFS Error: Failed to retrieve data block inside ktfs_delet().\n");
            lock_release(&ktfs_global_lock); 
            return -EIO; 
        }

        char *entry_ptr = (char*)dir_block_ptr + offset_in_block;
        char *block_end_ptr = (char*)dir_block_ptr + KTFS_BLKSZ;

        while (entry_ptr < block_end_ptr && bytes_scanned < current_root_size) {
            struct ktfs_dir_entry *dentry = (struct ktfs_dir_entry *)entry_ptr;
            long current_entry_offset = bytes_scanned;

            if (dentry->inode == inode_num) { // entry found
                found_entry_offset = current_entry_offset;
                found_entry_block_abs = current_dir_block_abs;
            }

            // check if last entry
            if (current_entry_offset == (long)(current_root_size - sizeof(struct ktfs_dir_entry))) {
                last_entry_offset = current_entry_offset;
                //last_entry_block_abs = current_dir_block_abs;
                memcpy(&last_dentry_data, dentry, sizeof(struct ktfs_dir_entry)); // copy data
            }

            entry_ptr += sizeof(struct ktfs_dir_entry);
            bytes_scanned += sizeof(struct ktfs_dir_entry);
        }
        cache_release_block(ktfs_cache, dir_block_ptr, 0); // release block
    }

    // fill in dentry gap if found dentry isn't last one
    if (found_entry_offset != -1 && found_entry_offset != last_entry_offset) {
        void *target_block_ptr = NULL;
        result = cache_get_block(ktfs_cache, (unsigned long long)found_entry_block_abs * KTFS_BLKSZ, &target_block_ptr);
        if (result != 0 || target_block_ptr == NULL) {
            kprintf("KTFS Error: Failed to retrieve dentry block.\n");
            lock_release(&ktfs_global_lock); 
            return -EIO; 
        }

        uint32_t target_offset_in_block = (uint32_t)(found_entry_offset % KTFS_BLKSZ);
        memcpy((char*)target_block_ptr + target_offset_in_block, &last_dentry_data, sizeof(struct ktfs_dir_entry));

        cache_release_block(ktfs_cache, target_block_ptr, 1); // release dirty block
        target_block_ptr = NULL;
    } else if(found_entry_offset == -1) {
        kprintf("KTFS PANIC: Couldn't find dentry for inode %u during delete.\n", inode_num);
        lock_release(&ktfs_global_lock);
        return -EIO;
    }

    // update root inode size
    root_inode.size -= sizeof(struct ktfs_dir_entry);
    result = ktfs_write_inode(root_inode_num, &root_inode);
    if (result != 0) {
        kprintf("KTFS Error: Failed to write root inode %u size update.\n", root_inode_num);
        lock_release(&ktfs_global_lock);
        return -EIO;
    }

    // flush cache
    result = cache_flush(ktfs_cache);
    if(result != 0) kprintf("KTFS Warning: Cache flush failed at end of ktfs_delete().\n");

    lock_release(&ktfs_global_lock);

    return 0;
}

// Inputs:
//      uint8_t *bitmap_data: Ptr to raw byte data of one bitmap block
//      uint32_t bit_index: bit index
//      int set_to_one: bit value desired
//
// Outputs:
//      int: 1 if bit modified, 0 if not modified
// 
// Description:
//      Modifies a bit in a given bitmap block to the specified value.
//
// Side Effects:
//      Potentially modifies a bit in a single bitmap block
static int modify_bitmap_bit(uint8_t *bitmap_data, uint32_t bit_index, int set_to_one) {
    uint32_t byte_index = bit_index/8;
    uint8_t bit_mask = 1 << (bit_index %8);
    uint8_t current_byte = bitmap_data[byte_index];
    int bit_is_set = (current_byte & bit_mask) != 0;

    if(set_to_one && !bit_is_set) {
        // set bit
        bitmap_data[byte_index] = current_byte | bit_mask;
        return 1;
    } else if(!set_to_one && bit_is_set) {
        // clear bit
        bitmap_data[byte_index] = current_byte & ~bit_mask;
        return 1;
    } else {
        // bit already in desired state
        return 0;
    }
}

// Input:
//      uint16_t inode_num: Inode number for error messages
//      const struct ktfs_inode *inode: Pointer to inode struct to have blocks freed
//
// Outputs:
//      int: 0 on success, error code otherwise
//
// Description:
//      Frees all data blocks and intermediate pointer blocks associated with an inode
//
// Side Effects:
//      Reads indirect and double indirect blocks with cache, calls ktfs_set_block_status()
//      to modify bitmap for data and pointer data blocks, calls cache_get_block() and 
//      cache_release_block()
static int ktfs_free_inode_blocks(uint16_t inode_num, const struct ktfs_inode *inode) {
    int result = 0;
    int final_result = 0;
    void *block_ptr = NULL;
    uint32_t first_data_block = 1 + ktfs_sb.bitmap_block_count + ktfs_sb.inode_block_count;
    uint32_t blocks_per_indirect = KTFS_BLKSZ / sizeof(uint32_t);

    // free dir blocks
    for (int i = 0; i < KTFS_NUM_DIRECT_DATA_BLOCKS; i++) {
        if (inode->block[i] != 0) {
            uint32_t block_to_free_abs = first_data_block + inode->block[i];
            result = ktfs_set_block_status(block_to_free_abs, 0);
            if (result != 0) {
                kprintf("KTFS Error (free_blocks): Failed freeing direct block %u for inode %u.\n", i, inode_num);
                final_result = result;
            }
        }
    }

    // free indir blocks
    if (inode->indirect != 0) {
        uint32_t indirect_block_rel = inode->indirect;
        uint32_t indirect_block_abs = first_data_block + indirect_block_rel;

        // get indir block
        result = cache_get_block(ktfs_cache, (unsigned long long)indirect_block_abs * KTFS_BLKSZ, &block_ptr);
        if (result != 0 || block_ptr == NULL) {
            kprintf("KTFS Error: Failed get indirect block %u for inode %u.\n", indirect_block_abs, inode_num);
            final_result = -EIO;
        } else {
            //free data blocks pointed to by indirect block
            uint32_t *ptrs = (uint32_t *)block_ptr;
            for (uint32_t i = 0; i < blocks_per_indirect; i++) {
                if (ptrs[i] != 0) {
                    uint32_t data_block_to_free_abs = first_data_block + ptrs[i];
                    result = ktfs_set_block_status(data_block_to_free_abs, 0);
                    if (result != 0) {
                        kprintf("KTFS Error: Failed freeing data block for inode %u.\n", inode_num);
                        final_result = result;
                    }
                }
            }
            cache_release_block(ktfs_cache, block_ptr, 0); // release indirect block
            block_ptr = NULL;
        }

        // free indirect block itself
        result = ktfs_set_block_status(indirect_block_abs, 0);
        if (result != 0) {
            kprintf("KTFS Error: Failed freeing indirect block %u for inode %u.\n", indirect_block_abs, inode_num);
            final_result = result;
        }
    }

    // free dindir block
    uint32_t blocks_per_dindirect_level = blocks_per_indirect;
    for (int i = 0; i < KTFS_NUM_DINDIRECT_BLOCKS; i++) {
        if (inode->dindirect[i] != 0) {
            uint32_t dindirect_block_rel = inode->dindirect[i];
            uint32_t dindirect_block_abs = first_data_block + dindirect_block_rel;

            // Get top-level dindirect block
            result = cache_get_block(ktfs_cache, (unsigned long long)dindirect_block_abs * KTFS_BLKSZ, &block_ptr);
            if (result != 0 || block_ptr == NULL) {
                kprintf("KTFS Error: Failed get dindirect block %u for inode %u.\n", dindirect_block_abs, inode_num);
                final_result = -EIO;
            } else {
                uint32_t *top_ptrs = (uint32_t *)block_ptr;
                // go through ptrs to intermediate indirect blocks
                for (uint32_t j = 0; j < blocks_per_dindirect_level; j++) {
                    if (top_ptrs[j] != 0) {
                        uint32_t inter_indirect_rel = top_ptrs[j];
                        uint32_t inter_indirect_abs = first_data_block + inter_indirect_rel;
                        void *inter_block_ptr = NULL;

                        // get intermediate indirect block
                        result = cache_get_block(ktfs_cache, (unsigned long long)inter_indirect_abs * KTFS_BLKSZ, &inter_block_ptr);
                        if (result != 0 || inter_block_ptr == NULL) {
                            kprintf("KTFS Error (free_blocks): Failed get inter-indirect block %u for inode %u.\n", inter_indirect_abs, inode_num);
                            final_result = -EIO;
                        } else {
                            uint32_t *inter_pointers = (uint32_t *)inter_block_ptr;
                            // free data blocks pointed to by intermediate block
                            for (uint32_t k = 0; k < blocks_per_dindirect_level; k++) {
                                if (inter_pointers[k] != 0) {
                                    uint32_t data_block_to_free_abs = first_data_block + inter_pointers[k];
                                    result = ktfs_set_block_status(data_block_to_free_abs, 0);
                                    if (result != 0) {
                                        kprintf("KTFS Error: Failed freeing data block for inode %u.\n", inode_num);
                                        final_result = result;
                                    }
                                }
                            }
                            cache_release_block(ktfs_cache, inter_block_ptr, 0); // release intermediate block
                        }

                        // free intermediate indirect block
                        result = ktfs_set_block_status(inter_indirect_abs, 0);
                         if (result != 0) {
                            kprintf("KTFS Error: Failed to free inter-indirect block %u for inode %u.\n", 
                                    inter_indirect_abs, inode_num);
                            final_result = result;
                         }
                    } 
                }
                cache_release_block(ktfs_cache, block_ptr, 0); // release top level block
                block_ptr = NULL;
            }

            // free top level double indirect block
            result = ktfs_set_block_status(dindirect_block_abs, 0);
            if (result != 0) {
                kprintf("KTFS Error (free_blocks): Failed freeing dindirect block %u for inode %u.\n",
                        dindirect_block_abs, inode_num);
                final_result = result;
            }
        }
    }

    return final_result;
}

// Inputs:
//      uint32_t block_num: Absolute disk block number to modify
//      int used: 1 for block mark as used, 0 for free
//      
// Outputs:
//      int: 0 for success, error code otherwise
//
// Description:
//      Updates status of specific block in bitmap by modifying correct bit. 
//      Reads and modifies relevant bitmap block via cache.
//
// Side Effects
//      Calls cache_get_block and cache_release_block, calls modify_bitmap_bit,
//      reads and potentially modifies a bitmap block in cache,
//      can mark a block as dirty
static int ktfs_set_block_status(uint32_t block_num, int used) {
    // validate parameters
    if(block_num >= ktfs_sb.block_count) {
        kprintf("KTFS Error: Block num %u out of range.\n", block_num);
        return -EINVAL;
    }

    // calculate bitmap block and bit within block
    uint32_t bits_per_block = KTFS_BLKSZ * 8;
    uint32_t bitmap_block_index = block_num / bits_per_block;
    uint32_t bit_index_in_block = block_num % bits_per_block;

    // validate calculated values
    if(bitmap_block_index >= ktfs_sb.bitmap_block_count) {
        kprintf("KTFS Error: Calculated bitmap block index %u out of range.\n", bitmap_block_index);
        return -EIO;
    }

    // calculate absolute disk block number of bitmap block
    uint32_t bitmap_disk_block_num = 1 + bitmap_block_index;

    // get bitmap block through cache
    void *bitmap_block_ptr = NULL;
    int result = cache_get_block(ktfs_cache, (unsigned long long)bitmap_disk_block_num * KTFS_BLKSZ, &bitmap_block_ptr);
    if(result != 0 || bitmap_block_ptr == NULL) {
        kprintf("KTFS Error: Failed to get bitmap block %u in ktfs_set_block_status().\n", bitmap_disk_block_num);
        return -EIO;
    }

    // modify bit
    int changed = modify_bitmap_bit((uint8_t *)bitmap_block_ptr, bit_index_in_block, used);
    
    // release bitmap block
    cache_release_block(ktfs_cache, bitmap_block_ptr, changed); // mark dirty if changed

    return 0;
}

// Inputs:
//      const uint8_t *bitmap_data: Bitmap block that we search through
//      uint32_t block_size_bytes: Size of block
//
// Outputs:
//      int: bit index of 0 in bitmap block, -1 if none are found in the given block
//
// Description:
//      Returns the index of the first 0 in the given bitmap block.
//
// Side Effects:
//      None
static int find_first_zero_bit(const uint8_t *bitmap_data) {
    for (uint32_t byte_idx = 0; byte_idx < KTFS_BLKSZ; byte_idx++) {
        uint8_t current_byte = bitmap_data[byte_idx];
        if (current_byte != 0xFF) {
            for(int bit_idx=0; bit_idx < 8; bit_idx++) {
                if (!((current_byte >> bit_idx) & 1)) {
                    return (int)((byte_idx * 8) + bit_idx);
                }
            }
        }
    }
    // no zero bit found
    return -1;
}

// Inputs:
//      uint32_t *block_num_out: Pointer to store found free block number
//
// Outputs:
//      int: 0 on success, error code otherwise
//
// Description:
//      Scans filesystem block bitmap sequentially to find first available block.
//      Marks the block as used in the bitmap and returns allocated block number 
//      through *block_num_out.
//
// Side Effects:
//      Calls cache_get_block and cache_release_block, modifies value pointed to
//      by block_num_out, modifies bit corresponding to found block in cache,
//      marks modified bitmap block dirty in cache
static int ktfs_find_free_block(uint32_t *block_num_out) {
    // validate parameters
    if (!block_num_out) return -EINVAL;

    // start searching after metadata blocks
    uint32_t first_data_block = 1 + ktfs_sb.bitmap_block_count + ktfs_sb.inode_block_count;
    uint32_t bits_per_block = KTFS_BLKSZ * 8;

    // iterate through bitmap blocks
    for(uint32_t bitmap_block_idx = 0; bitmap_block_idx < ktfs_sb.bitmap_block_count; bitmap_block_idx++) {
        uint32_t bitmap_disk_block_num = 1 + bitmap_block_idx;

        // get bitmap block from cache
        void *bitmap_block_ptr = NULL;
        int result = cache_get_block(ktfs_cache, (unsigned long long)bitmap_disk_block_num * KTFS_BLKSZ,
                        &bitmap_block_ptr);
        if(result != 0 || bitmap_block_ptr == NULL) {
            kprintf("KTFS Error: Failed to get bitmap block %u in ktfs_find_free_block().\n", bitmap_disk_block_num);
            return -EIO;
        }

        // scan block for zero bit
        int bit_index_in_block = find_first_zero_bit((uint8_t*)bitmap_block_ptr);

        if(bit_index_in_block != -1) {
            // found 0 in bitmap block
            uint32_t potential_block_num = (bitmap_block_idx * bits_per_block) + bit_index_in_block;

            // ensure found block is in valid range
            if(potential_block_num < ktfs_sb.block_count && potential_block_num >= first_data_block) {
                modify_bitmap_bit((uint8_t *)bitmap_block_ptr, bit_index_in_block, 1); // set used

                // release bitmap block
                cache_release_block(ktfs_cache, bitmap_block_ptr, 1); // mark dirty

                *block_num_out = potential_block_num;

                return 0;
            } else {
                // check next block
                kprintf("KTFS Warning: Found zero bit for invalid block %u (Metadata or OOB).\n", 
                        potential_block_num);
            }

        }
        // no usable free bit in this bitmap block or found but invalid
        cache_release_block(ktfs_cache, bitmap_block_ptr, 0);
    }

    kprintf("KTFS Error: No free data blocks found.\n");

    return -ENODATABLKS;
}

// Inputs:
//      None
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
