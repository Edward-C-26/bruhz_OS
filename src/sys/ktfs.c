/**
 * @file ktfs.c
 * @brief KTFS v2 implementation (folders, links, timestamps, triple-indirect blocks)
 */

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
#include "fsinfo.h"
#include "error.h"
#include "thread.h"
#include "string.h"
#include "console.h"
#include "cache.h"
#include "dev/rtc.h"

// INTERNAL TYPE DEFINITIONS
//

/**
 * @brief The in-memory copy of an open inode, shared by every open handle on it
 *
 * Every open handle on an inode points at the same node, so a write through one
 * handle (new size, new blocks) is seen by all the others, and none of them can
 * write an old copy of the inode back (Fix #10). While a node is in use it is the
 * authoritative copy: ktfs_read_inode() returns it and ktfs_write_inode() updates
 * it, then writes it through to disk.
 */
struct ktfs_node {
    struct ktfs_inode inode;    ///< Inode contents, kept equal to the disk copy (written through)
    uint16_t inode_num;         ///< Inode number (meaningful only while refcnt > 0)
    int refcnt;                 ///< Open handles (ktfs_file slots) on this inode; 0 means the node is free
    struct lock lock;           ///< Serializes reads, writes and growth of this inode's data
};

/**
 * @brief One open handle: its position, and the inode it shares with other handles
 */
struct ktfs_file {
    struct io io;               ///< I/O endpoint (wrapped in a seekio by ktfs_open)
    struct ktfs_node *node;     ///< Shared in-memory inode, NULL while the slot is free
    unsigned long long pos;     ///< Position for IOCTL_GETPOS/SETPOS on this endpoint
    int flags;                  ///< KTFS_FILE_IN_USE while the slot is taken
};


// GLOBAL/STATIC VARIABLES

/// Maximum number of files that can be open simultaneously
#define KTFS_MAX_OPEN_FILES 64

/// Block pointers held by one indirect block (512 / 4 = 128)
#define KTFS_PTRS_PER_BLOCK (KTFS_BLKSZ / sizeof(uint32_t))

/// Cached superblock info
static struct ktfs_superblock ktfs_sb;

/// Pointer to the block cache instance
static struct cache* ktfs_cache = NULL;

/// Pool of structures for open files
static struct ktfs_file ktfs_open_files[KTFS_MAX_OPEN_FILES];

/// In-memory inodes of open files: at most one per open file, so the same size
static struct ktfs_node ktfs_nodes[KTFS_MAX_OPEN_FILES];

/// Lock for global filesystem state. It also guards ktfs_nodes and
/// ktfs_open_files (taking and freeing entries). Lock order: this lock first,
/// then a node's lock
static struct lock ktfs_global_lock;

/// Filesystem mount status flag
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
int ktfs_mkdir(const char * path);
int ktfs_rmdir(const char * path);
int ktfs_rename(const char * oldpath, const char * newpath);
int ktfs_link(const char * oldpath, const char * newpath);
int ktfs_symlink(const char * target, const char * linkpath);
int ktfs_readdir(const char * path, int index, struct fsinfo * info);
int ktfs_stat(const char * path, struct fsinfo * info);
long ktfs_readlink(const char * path, char * buf, long bufsz);

int ktfs_flush(void);

static int ktfs_find_free_file_slot();
static int ktfs_find_free_block(uint32_t *block_num_out);
static int ktfs_alloc_zeroed_block(uint32_t *block_num_out);
static int ktfs_find_free_inode(uint16_t *inode_num_out);
static int ktfs_read_inode(uint16_t inode_num, struct ktfs_inode *inode_out);
static int ktfs_write_inode(uint16_t inode_num, struct ktfs_inode *inode_data);
static int ktfs_get_data_block_num(struct ktfs_inode *inode, uint32_t file_block_idx, uint32_t *disk_block_num_out);
static int ktfs_set_data_block_num(struct ktfs_inode *inode, uint16_t inode_num, uint32_t file_block_idx, uint32_t new_data_block_abs);
static int ktfs_tree_get(uint32_t root_rel, int depth, uint32_t idx, uint32_t *rel_out);
static int ktfs_tree_set(uint32_t *root_rel, int depth, uint32_t idx, uint32_t new_rel, int *root_changed);
static int ktfs_tree_free(uint32_t rel, int depth, uint16_t inode_num);
static int ktfs_free_inode_blocks(uint16_t inode_num, const struct ktfs_inode *inode);
static long ktfs_inode_read(struct ktfs_inode *inode, unsigned long long pos, void *buf, long len);
static long ktfs_inode_write(struct ktfs_inode *inode, unsigned long long pos, const void *buf, long len);
static int ktfs_inode_extend(uint16_t inode_num, struct ktfs_inode *inode, unsigned long long new_size);
static int ktfs_alloc_inode(uint32_t flags, uint16_t *inode_num_out, struct ktfs_inode *inode_out);
static int ktfs_release_inode(uint16_t inode_num, struct ktfs_inode *inode);
static int ktfs_drop_link(uint16_t inode_num);
static int ktfs_dir_entry_io(struct ktfs_inode *dir, unsigned long long offset, struct ktfs_dir_entry *entry, int write);
static int ktfs_dir_find(uint16_t dir_num, const char *name, uint16_t *inode_num_out, unsigned long long *offset_out);
static int ktfs_dir_add(uint16_t dir_num, const char *name, uint16_t inode_num);
static int ktfs_dir_remove(uint16_t dir_num, const char *name);
static int ktfs_dir_set_inode(uint16_t dir_num, const char *name, uint16_t inode_num);
static int ktfs_lookup(const char *path, int follow_last, uint16_t *inode_num_out);
static int ktfs_lookup_parent(const char *path, uint16_t *parent_num_out, char *name_out);
static void ktfs_fill_info(uint16_t inode_num, const struct ktfs_inode *inode, const char *name, struct fsinfo *info);
static int ktfs_set_block_status(uint32_t block_num, int used);
static int ktfs_open_node_count(uint16_t inode_num);
static struct ktfs_node *ktfs_node_find(uint16_t inode_num);
static int ktfs_node_get(uint16_t inode_num, struct ktfs_node **node_out);
static void ktfs_node_put(struct ktfs_node *node);

/// I/O interface of an open file (before ktfs_open wraps it in a seekio)
static const struct iointf ktfs_file_iointf = {
    .close = ktfs_close,
    .read = NULL,
    .write = NULL,
    .readat = ktfs_readat,
    .writeat = ktfs_writeat,
    .cntl = ktfs_cntl,
};

// FUNCTION ALIASES
// The fs* names declared in fs.h are the same functions as the ktfs_* ones.

/** @copydoc ktfs_mount() */
int fsmount(struct io * io)
    __attribute__ ((alias("ktfs_mount")));

/** @copydoc ktfs_open() */
int fsopen(const char * name, struct io ** ioptr)
    __attribute__ ((alias("ktfs_open")));

/** @copydoc ktfs_flush() */
int fsflush(void)
    __attribute__ ((alias("ktfs_flush")));

/** @copydoc ktfs_create() */
int fscreate(const char* name)
    __attribute__ ((alias("ktfs_create")));

/** @copydoc ktfs_delete() */
int fsdelete(const char* name)
    __attribute__ ((alias("ktfs_delete")));

/** @copydoc ktfs_mkdir() */
int fsmkdir(const char * path)
    __attribute__ ((alias("ktfs_mkdir")));

/** @copydoc ktfs_rmdir() */
int fsrmdir(const char * path)
    __attribute__ ((alias("ktfs_rmdir")));

/** @copydoc ktfs_rename() */
int fsrename(const char * oldpath, const char * newpath)
    __attribute__ ((alias("ktfs_rename")));

/** @copydoc ktfs_link() */
int fslink(const char * oldpath, const char * newpath)
    __attribute__ ((alias("ktfs_link")));

/** @copydoc ktfs_symlink() */
int fssymlink(const char * target, const char * linkpath)
    __attribute__ ((alias("ktfs_symlink")));

/** @copydoc ktfs_readdir() */
int fsreaddir(const char * path, int index, struct fsinfo * info)
    __attribute__ ((alias("ktfs_readdir")));

/** @copydoc ktfs_stat() */
int fsstat(const char * path, struct fsinfo * info)
    __attribute__ ((alias("ktfs_stat")));

/** @copydoc ktfs_readlink() */
long fsreadlink(const char * path, char * buf, long bufsz)
    __attribute__ ((alias("ktfs_readlink")));

// INTERNAL HELPERS
//

/**
 * @return uint32_t: Absolute block number of the first data block
 */
static inline uint32_t ktfs_first_data_block(void) {
    return 1 + ktfs_sb.bitmap_block_count + ktfs_sb.inode_block_count;
}

/**
 * Converts a block pointer stored in an inode or indirect block to an absolute block number
 *
 * @param rel Pointer relative to the first data block (0 means no block)
 *
 * @return uint32_t: Absolute block number, 0 if rel is 0
 */
static inline uint32_t ktfs_rel_to_abs(uint32_t rel) {
    return (rel == 0) ? 0 : ktfs_first_data_block() + rel;
}

/**
 * @return uint32_t: Current time in seconds since 1970 for inode timestamps
 */
static inline uint32_t ktfs_now(void) {
    return (uint32_t)rtc_seconds();
}

// EXPORTED FUNCTION DEFINITIONS
//

/**
 * Initializes KTFS filesystem driver. Creates a cache for the backing io device, reads and
 * validates the superblock (KTFS v2 magic and version), and prepares global state (locks, file table).
 * Makes the filesystem ready for operations like ktfs_open.
 *
 * @param io Pointer to the I/O endpoint for the backing block device.
 *
 * @return int: 0 on successful mount.
 *         Negative error code on failure (-EBUSY, -EINVAL, -EMFILE, -EIO, -EBADFMT).
 *
 * @note Side effects: Sets mounted flag, populates ktfs_sb, initializes the cache, initializes ktfs global lock, kprints with errors
 */
int ktfs_mount(struct io * io)
{
    int result = 0;
    void *superblock_block_ptr = NULL;
    struct ktfs_inode root_inode;

    // Initialize the global lock
    static int ktfs_lock_initialized = 0;
    if (!ktfs_lock_initialized) {
        lock_init(&ktfs_global_lock);
        for (int i = 0; i < KTFS_MAX_OPEN_FILES; i++)
            lock_init(&ktfs_nodes[i].lock);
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

    // create block cache
    result = create_cache(io, &ktfs_cache);
    if (result != 0) {
        kprintf("KTFS Error: Failed to create block cache (%d).\n", result);
        goto cleanup_mount;
    }
    if (ktfs_cache == NULL) {
        kprintf("KTFS Error: create_cache succeeded but returned NULL cache pointer.\n");
        result = -EIO;
        goto cleanup_mount;
    }

    // read and validate superblock
    result = cache_get_block(ktfs_cache, 0*KTFS_BLKSZ, &superblock_block_ptr);  // superblock at index 0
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
    cache_release_block(ktfs_cache, superblock_block_ptr, 0);
    superblock_block_ptr = NULL;

    // refuse anything that is not a KTFS v2 image
    if (ktfs_sb.magic != KTFS_MAGIC || ktfs_sb.version != KTFS_VERSION) {
        kprintf("KTFS: not a v2 image (magic %x, version %u), rebuild it with make disk.\n",
                ktfs_sb.magic, ktfs_sb.version);
        result = -EBADFMT;
        goto cleanup_cache;
    }

    // sanity check on superblock variables
    if (ktfs_sb.block_count == 0 || ktfs_sb.bitmap_block_count == 0 || ktfs_sb.inode_block_count == 0
        || ktfs_first_data_block() >= ktfs_sb.block_count
        || ktfs_sb.bitmap_block_count * KTFS_BLKSZ * 8 < ktfs_sb.block_count
        || ktfs_sb.root_directory_inode != KTFS_ROOT_INODE) {
        kprintf("KTFS Error: Invalid superblock values found.\n");
        kprintf("  block_count: %u, bitmap_blocks: %u, inode_blocks: %u, root_inode: %u\n",
                ktfs_sb.block_count, ktfs_sb.bitmap_block_count,
                ktfs_sb.inode_block_count, ktfs_sb.root_directory_inode);
        result = -EINVAL;
        goto cleanup_cache;
    }

    // the root must be a directory
    result = ktfs_read_inode(KTFS_ROOT_INODE, &root_inode);
    if (result != 0 || !(root_inode.flags & KTFS_INODE_FLAG_DIR)) {
        kprintf("KTFS Error: Root inode %u is not a directory.\n", KTFS_ROOT_INODE);
        result = -EBADFMT;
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

cleanup_mount:
    // mount fails at any point after tentatively setting the flag
    lock_acquire(&ktfs_global_lock);
    ktfs_mounted = 0;
    lock_release(&ktfs_global_lock);
    kprintf("KTFS: Mount failed (%d).\n", result);
    return result;
}

/**
 * When called, finds among open files the lowest index flagged not in use
 *
 * @return int: Free file slot index, -1 if not free slots
 *
 * @note Side effects: Marks returned index as in use
 */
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

/**
 * Given the inode number, calculates disk block and proper offset
 * to the inode and read into given buffer. If the inode is open, its shared
 * in-memory copy is returned instead (it is the authoritative one).
 *
 * @param inode_num inode index
 * @param inode_out buffer for data to be put into
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Calls cache_get_block, creates inode pointer and performs memcpy, calls cache_release_block
 */
static int ktfs_read_inode(uint16_t inode_num, struct ktfs_inode *inode_out) {
    // validate parameters
    if (inode_out == NULL) return -EINVAL;

    // an open inode: the node is never older than the disk copy
    struct ktfs_node *node = ktfs_node_find(inode_num);
    if (node != NULL) {
        memcpy(inode_out, &node->inode, sizeof(struct ktfs_inode));
        return 0;
    }

    // calculates which inode block contains given inode
    uint32_t inodes_per_block = KTFS_BLKSZ / sizeof(struct ktfs_inode); // 512 / 64 = 8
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
    if (result != 0 || inode_block_ptr == NULL) {
        kprintf("KTFS Error: Failed to get inode block %u (%d)\n", inode_disk_block_num, result);
        return -EIO;
    }

    // copy inode data to caller's output buffer with calculated inode index
    struct ktfs_inode *inode_in_block = (struct ktfs_inode *)inode_block_ptr;
    memcpy(inode_out, &inode_in_block[index_in_block], sizeof(struct ktfs_inode));

    // release inode block
    cache_release_block(ktfs_cache, inode_block_ptr, 0);

    return 0;
}

/**
 * Writes provided inode data to inode table on disk through the block cache. If the
 * inode is open, its shared in-memory copy is updated first, so open handles see the
 * change (for example a link count from link or delete) and never write back an
 * older copy.
 *
 * @param inode_num Index number of inode to write
 * @param inode_data Pointer to inode struct containing data to write
 *
 * @return int: 0 on success, error code on failure
 *
 * @note Side effects: Calls cache_get_block and cache_release_block, reads inode table block containing
 *       target inode and modifies it, may mark block as dirty, updates the open inode's node
 */
static int ktfs_write_inode(uint16_t inode_num, struct ktfs_inode *inode_data) {
    // validate parameters
    if(inode_data == NULL) return -EINVAL;

    // check if filesys is mounted
    if(!ktfs_mounted) {
        kprintf("KTFS Error: Write inode called but filesystem not mounted.\n");
        return -EIO;
    }

    // update the open inode before anything can block, so a caller's read, change
    // and write of it cannot interleave with another thread's
    struct ktfs_node *node = ktfs_node_find(inode_num);
    if (node != NULL && inode_data != &node->inode)
        memcpy(&node->inode, inode_data, sizeof(struct ktfs_inode));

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

    // copy inode data into cached block
    struct ktfs_inode *target_inode_slot = ((struct ktfs_inode *)inode_block_ptr) + index_in_block;
    memcpy(target_inode_slot, inode_data, sizeof(struct ktfs_inode));

    cache_release_block(ktfs_cache, inode_block_ptr, 1); // release dirty block

    return 0;
}

/**
 * Looks up a leaf pointer in a tree of indirect blocks. depth 1 is a single
 * indirect block, depth 2 a doubly-indirect block and depth 3 a triply-indirect block.
 *
 * @param root_rel Relative block number of the top indirect block (0 if not allocated)
 * @param depth Number of indirect levels below root_rel
 * @param idx Index of the leaf within this tree
 * @param rel_out Relative block number of the leaf, 0 for a hole
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Reads indirect blocks through the cache
 */
static int ktfs_tree_get(uint32_t root_rel, int depth, uint32_t idx, uint32_t *rel_out) {
    uint32_t rel = root_rel;
    uint32_t span = 1;

    // number of leaves below one pointer of the top level
    for (int i = 1; i < depth; i++) span *= KTFS_PTRS_PER_BLOCK;

    for (int level = depth; level > 0; level--) {
        if (rel == 0) break; // hole

        void *block_ptr = NULL;
        uint32_t abs = ktfs_rel_to_abs(rel);
        int result = cache_get_block(ktfs_cache, (unsigned long long)abs * KTFS_BLKSZ, &block_ptr);
        if (result != 0 || block_ptr == NULL) {
            kprintf("KTFS Error: Failed to get indirect block %u (%d)\n", abs, result);
            return -EIO;
        }
        rel = ((uint32_t *)block_ptr)[idx / span];
        cache_release_block(ktfs_cache, block_ptr, 0);

        idx %= span;
        span /= KTFS_PTRS_PER_BLOCK;
    }

    *rel_out = rel;
    return 0;
}

/**
 * Stores a leaf pointer in a tree of indirect blocks, allocating zeroed indirect
 * blocks on the way down when a non-zero pointer is stored.
 *
 * @param root_rel Pointer to the top indirect block number, updated if it gets allocated
 * @param depth Number of indirect levels below *root_rel
 * @param idx Index of the leaf within this tree
 * @param new_rel Relative block number to store (0 clears the leaf)
 * @param root_changed Set to 1 if *root_rel was allocated
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: May allocate blocks, modifies indirect blocks through the cache
 */
static int ktfs_tree_set(uint32_t *root_rel, int depth, uint32_t idx, uint32_t new_rel, int *root_changed) {
    uint32_t first_data_block = ktfs_first_data_block();
    uint32_t span = 1;
    int result;

    for (int i = 1; i < depth; i++) span *= KTFS_PTRS_PER_BLOCK;

    // allocate the top indirect block if needed
    if (*root_rel == 0) {
        if (new_rel == 0) return 0; // clearing a pointer that does not exist
        uint32_t abs = 0;
        result = ktfs_alloc_zeroed_block(&abs);
        if (result != 0) return result;
        *root_rel = abs - first_data_block;
        *root_changed = 1;
    }

    uint32_t rel = *root_rel;
    for (int level = depth; level > 0; level--) {
        uint32_t slot = idx / span;
        uint32_t abs = ktfs_rel_to_abs(rel);
        void *block_ptr = NULL;

        result = cache_get_block(ktfs_cache, (unsigned long long)abs * KTFS_BLKSZ, &block_ptr);
        if (result != 0 || block_ptr == NULL) {
            kprintf("KTFS Error: Failed to get indirect block %u (%d)\n", abs, result);
            return -EIO;
        }

        // last level holds the data block pointers
        if (level == 1) {
            ((uint32_t *)block_ptr)[slot] = new_rel;
            cache_release_block(ktfs_cache, block_ptr, 1);
            return 0;
        }

        uint32_t child = ((uint32_t *)block_ptr)[slot];
        cache_release_block(ktfs_cache, block_ptr, 0);

        // allocate the next level down if needed
        if (child == 0) {
            if (new_rel == 0) return 0;
            uint32_t child_abs = 0;
            result = ktfs_alloc_zeroed_block(&child_abs);
            if (result != 0) return result;
            child = child_abs - first_data_block;

            result = cache_get_block(ktfs_cache, (unsigned long long)abs * KTFS_BLKSZ, &block_ptr);
            if (result != 0 || block_ptr == NULL) {
                ktfs_set_block_status(child_abs, 0);
                return -EIO;
            }
            ((uint32_t *)block_ptr)[slot] = child;
            cache_release_block(ktfs_cache, block_ptr, 1);
        }

        rel = child;
        idx %= span;
        span /= KTFS_PTRS_PER_BLOCK;
    }

    return 0;
}

/**
 * Frees every data block and indirect block in a tree of indirect blocks
 *
 * @param rel Relative block number of the tree's top block (0 does nothing)
 * @param depth Number of indirect levels; 0 means rel is a data block
 * @param inode_num Inode number for error messages
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Clears bits in the block bitmap, reads indirect blocks through the cache
 */
static int ktfs_tree_free(uint32_t rel, int depth, uint16_t inode_num) {
    int final_result = 0;
    int result;

    if (rel == 0) return 0;
    uint32_t abs = ktfs_rel_to_abs(rel);

    if (depth > 0) {
        void *block_ptr = NULL;
        result = cache_get_block(ktfs_cache, (unsigned long long)abs * KTFS_BLKSZ, &block_ptr);
        if (result != 0 || block_ptr == NULL) {
            kprintf("KTFS Error: Failed get indirect block %u for inode %u.\n", abs, inode_num);
            final_result = -EIO;
        } else {
            uint32_t *ptrs = (uint32_t *)block_ptr;
            for (uint32_t i = 0; i < KTFS_PTRS_PER_BLOCK; i++) {
                result = ktfs_tree_free(ptrs[i], depth - 1, inode_num);
                if (result != 0) final_result = result;
            }
            cache_release_block(ktfs_cache, block_ptr, 0);
        }
    }

    result = ktfs_set_block_status(abs, 0);
    if (result != 0) {
        kprintf("KTFS Error: Failed freeing block %u for inode %u.\n", abs, inode_num);
        final_result = result;
    }
    return final_result;
}

/**
 * Does direct, single indirect, double indirect and triple indirect block lookup
 * with provided inode struct and uses the cache to read indirect blocks.
 *
 * @param inode Pointer to inode structure in memory for file
 * @param file_block_idx Block index within file
 * @param disk_block_num_out Pointer where physical disk block number goes,
 *        0 if block not allocated
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Calls cache_get_block and cache_release_block, modifies value pointed to by disk_block_num_out
 */
static int ktfs_get_data_block_num(struct ktfs_inode *inode, uint32_t file_block_idx, uint32_t *disk_block_num_out) {
    uint32_t rel_block_num = 0;
    uint32_t idx = file_block_idx;
    int result = 0;

    // validate output pointer
    if (disk_block_num_out == NULL) {
        return -EINVAL;
    }
    *disk_block_num_out = 0; // default value

    // direct block
    if (idx < KTFS_NUM_DIRECT_DATA_BLOCKS) {
        *disk_block_num_out = ktfs_rel_to_abs(inode->block[idx]);
        return 0;
    }
    idx -= KTFS_NUM_DIRECT_DATA_BLOCKS;

    // single indirect block
    if (idx < KTFS_PTRS_PER_BLOCK) {
        result = ktfs_tree_get(inode->indirect, 1, idx, &rel_block_num);
        if (result == 0) *disk_block_num_out = ktfs_rel_to_abs(rel_block_num);
        return result;
    }
    idx -= KTFS_PTRS_PER_BLOCK;

    // double indirect blocks
    for (int i = 0; i < KTFS_NUM_DINDIRECT_BLOCKS; ++i) {
        if (idx < KTFS_PTRS_PER_BLOCK * KTFS_PTRS_PER_BLOCK) {
            result = ktfs_tree_get(inode->dindirect[i], 2, idx, &rel_block_num);
            if (result == 0) *disk_block_num_out = ktfs_rel_to_abs(rel_block_num);
            return result;
        }
        idx -= KTFS_PTRS_PER_BLOCK * KTFS_PTRS_PER_BLOCK;
    }

    // triple indirect block
    if (idx < KTFS_PTRS_PER_BLOCK * KTFS_PTRS_PER_BLOCK * KTFS_PTRS_PER_BLOCK) {
        result = ktfs_tree_get(inode->tindirect, 3, idx, &rel_block_num);
        if (result == 0) *disk_block_num_out = ktfs_rel_to_abs(rel_block_num);
        return result;
    }

    // block index out of range
    kprintf("KTFS Warning: file_block_idx %u is out of range for KTFS file structure.\n", file_block_idx);
    return -EINVAL;
}

/**
 * Updates the pointer mechanism (direct, indirect, dindirect, tindirect) within the inode
 * structure (and potentially on disk) to associate file_block_idx with given
 * absolute physical block number new_data_block_abs.
 * Allocates and zeroes intermediate indirect blocks if they don't
 * exist and are needed to store new pointer. Converts absolute block number
 * to relative before storing. Handles clearing pointers if new_data_block_abs is 0.
 *
 * @param inode Pointer to inode structure to modify
 * @param inode_num Inode number (block number)
 * @param file_block_idx Block index in file
 * @param new_data_block_abs Absolute physical block number to point to.
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Modifies pased in inode struct, may allocate blocks (updates bitmap via
 *       ktfs_find_free_block), read/write inode/indirect blocks via cache,
 *       potentially calls ktfs_write_inode
 */
static int ktfs_set_data_block_num(struct ktfs_inode *inode, uint16_t inode_num, uint32_t file_block_idx, uint32_t new_data_block_abs) {
    uint32_t first_data_block = ktfs_first_data_block();
    uint32_t idx = file_block_idx;
    uint32_t root = 0;
    int depth = 0;
    int root_changed = 0;
    int result = 0;

    // calculate relative block number to store
    if (new_data_block_abs != 0 && new_data_block_abs <= first_data_block) {
         kprintf("KTFS Error: Invalid absolute block number %u provided.\n", new_data_block_abs);
         return -EINVAL;
    }
    uint32_t new_data_block_rel = (new_data_block_abs == 0) ? 0 : (new_data_block_abs - first_data_block);

    // direct blocks
    if (idx < KTFS_NUM_DIRECT_DATA_BLOCKS) {
        if (inode->block[idx] != new_data_block_rel) {
            inode->block[idx] = new_data_block_rel;
            result = ktfs_write_inode(inode_num, inode);
            if (result != 0) {
                kprintf("KTFS Error: Failed writing inode %u after direct ptr update.\n", inode_num);
                return -EIO;
            }
        }
        return 0;
    }
    idx -= KTFS_NUM_DIRECT_DATA_BLOCKS;

    // pick the indirect tree that holds this index (tree 0 = indirect, 1..2 = dindirect, 3 = tindirect)
    int tree = -1;
    if (idx < KTFS_PTRS_PER_BLOCK) {
        tree = 0;
        depth = 1;
    } else {
        idx -= KTFS_PTRS_PER_BLOCK;
        for (int i = 0; i < KTFS_NUM_DINDIRECT_BLOCKS && tree < 0; ++i) {
            if (idx < KTFS_PTRS_PER_BLOCK * KTFS_PTRS_PER_BLOCK) {
                tree = 1 + i;
                depth = 2;
            } else {
                idx -= KTFS_PTRS_PER_BLOCK * KTFS_PTRS_PER_BLOCK;
            }
        }
        if (tree < 0 && idx < KTFS_PTRS_PER_BLOCK * KTFS_PTRS_PER_BLOCK * KTFS_PTRS_PER_BLOCK) {
            tree = 1 + KTFS_NUM_DINDIRECT_BLOCKS;
            depth = 3;
        }
    }

    if (tree < 0) {
        kprintf("KTFS Error: file_block_idx %u is out of range in set_data_block_num().\n", file_block_idx);
        return -EINVAL;
    }

    // work on a copy of the tree's top pointer (the inode is packed)
    if (tree == 0) root = inode->indirect;
    else if (depth == 2) root = inode->dindirect[tree - 1];
    else root = inode->tindirect;

    result = ktfs_tree_set(&root, depth, idx, new_data_block_rel, &root_changed);
    if (result != 0) return result;

    if (root_changed) {
        if (tree == 0) inode->indirect = root;
        else if (depth == 2) inode->dindirect[tree - 1] = root;
        else inode->tindirect = root;
    }

    // a newly allocated top indirect block lives in the inode
    if (root_changed) {
        result = ktfs_write_inode(inode_num, inode);
        if (result != 0) {
            kprintf("KTFS Error: Failed writing inode %u after indirect alloc.\n", inode_num);
            return -EIO;
        }
    }
    return 0;
}

/**
 * Opens an existing file given a path. Finds the file inode number by walking the
 * directory tree (following symbolic links), allocating a ktfs_file struct, wraps internal
 * I/O with create_seekable_io and returns seekable handle with ioptr.
 *
 * @param name Absolute path of the file to open
 * @param ioptr Pointer to store resulting file I/O endpoint
 *
 * @return int: 0 on success, error code on failure (-EISDIR for a directory)
 *
 * @note Side effects: Calls ktfs_lookup, calls ktfs_find_free_file_slot, takes a reference on
 *       the inode's shared node (reading the inode if it is not open yet), accesses
 *       ktfs_open_files, holds and releases the global file system lock, populates
 *       ktfs_file struct, modifies value pointed to by ioptr
 */
int ktfs_open(const char * name, struct io ** ioptr) {
    int result = 0;
    uint16_t target_inode_num = 0;
    int file_slot_idx = -1;
    struct ktfs_file *kf = NULL;
    struct ktfs_node *node = NULL;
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

    // hold the global lock from the lookup until the handle holds its node, so a
    // delete cannot free the inode in between (it sees the open and keeps an orphan)
    lock_acquire(&ktfs_global_lock);

    // find inode number given path
    result = ktfs_lookup(name, 1, &target_inode_num);
    if (result != 0) {
        lock_release(&ktfs_global_lock);
        return result;
    }

    // allocate slot for file
    file_slot_idx = ktfs_find_free_file_slot();
    if (file_slot_idx < 0) {
        lock_release(&ktfs_global_lock);
        kprintf("KTFS Error: No free file slots available (max %d).\n", KTFS_MAX_OPEN_FILES);
        return -EMFILE;
    }
    kf = &ktfs_open_files[file_slot_idx];

    // share the inode with other handles on it, or read it in (-EISDIR for a directory)
    result = ktfs_node_get(target_inode_num, &node);
    if (result != 0) {
        kf->flags = 0; // slot is free
        lock_release(&ktfs_global_lock);
        return result;
    }

    // initialize struct variables
    kf->node = node;
    kf->pos = 0;
    kf->io.intf = &ktfs_file_iointf;
    kf->io.refcnt = 0;

    // wrap with seekio
    seekable_io = create_seekable_io(&kf->io);
    if(seekable_io == NULL) {
        kprintf("KTFS Error: Failed to create seekable IO wrapper.\n");
        kf->flags = 0;
        kf->node = NULL;
        kf->io.intf = NULL;
        ktfs_node_put(node);
        lock_release(&ktfs_global_lock);
        return -ENOMEM;
    }

    // set output pointer
    *ioptr = seekable_io;

    lock_release(&ktfs_global_lock);
    return 0;
}

/**
 * Releases resources associated with an open KTFS file instance by
 * marking the corresponding slot in ktfs_open_files array as free and dropping its
 * reference on the shared node. If this was the last open instance of an orphan
 * (deleted while open), frees the inode.
 *
 * @param io Pointer to the I/O endpoint structure being closed
 *
 * @note Side effects: modifies ktfs_open_files flag, acquires and releases the ktfs_global_lock,
 *       may free the node and the inode (ktfs_node_put)
 */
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

    lock_acquire(&ktfs_global_lock);

    // check if slot is marked as in use
    if (!(kf->flags & KTFS_FILE_IN_USE)) {
        kprintf("KTFS Warning: Attempting to close an already closed file slot.\n");
        lock_release(&ktfs_global_lock);
        return;
    }

    // mark slot as free and prevent use after close
    struct ktfs_node *node = kf->node;
    kf->flags &= ~KTFS_FILE_IN_USE;
    kf->node = NULL;
    kf->io.intf = NULL;

    // the last close of an orphan (deleted while open) frees it
    if (node != NULL) ktfs_node_put(node);

    lock_release(&ktfs_global_lock);
}

/**
 * Reads up to len bytes of an inode's data starting at byte offset pos. Stops early
 * at end of file or at an unallocated block "hole". Does not lock anything.
 *
 * @param inode Inode whose data is read
 * @param pos Byte offset within the file to start reading from
 * @param buf Buffer to store the data
 * @param len Maximum number of bytes to read
 *
 * @return long: The number of bytes actually read, error code if failure occurs.
 *
 * @note Side effects: Calls ktfs_get_data_block_num, reads blocks through the cache, modifies buf
 */
static long ktfs_inode_read(struct ktfs_inode *inode, unsigned long long pos, void *buf, long len) {
    unsigned long long file_size = inode->size;
    long total_bytes_read = 0;
    int result = 0;

    // don't read if start position is at/past end of file
    if (len <= 0 || pos >= file_size) return 0;

    // determine the final number of bytes to read (minimum of requested and available)
    long bytes_to_read = len;
    if ((unsigned long long)len > file_size - pos) {
        bytes_to_read = (long)(file_size - pos);
    }

    while (total_bytes_read < bytes_to_read) {
        unsigned long long current_pos_in_file = pos + total_bytes_read;

        // determine logical block index and offset within block
        uint32_t file_block_idx = (uint32_t)(current_pos_in_file / KTFS_BLKSZ);
        uint32_t offset_in_block = (uint32_t)(current_pos_in_file % KTFS_BLKSZ);

        // find physical disk block number corresponding to logical block index
        uint32_t disk_block_num = 0;
        result = ktfs_get_data_block_num(inode, file_block_idx, &disk_block_num);
        if (result != 0) {
            kprintf("KTFS Error: Failed getting block num for file block idx %u (%d)\n", file_block_idx, result);
            return result;
        }

        if (disk_block_num == 0) {
            break; // reached unallocated block in file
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
            return -EIO;
        }

        memcpy((char *)buf + total_bytes_read, (char *)data_block_ptr + offset_in_block, bytes_from_this_block);
        cache_release_block(ktfs_cache, data_block_ptr, 0);

        total_bytes_read += bytes_from_this_block;
    }

    return total_bytes_read;
}

/**
 * Writes up to len bytes into an inode's data starting at byte offset pos. Writes are
 * truncated to the current end of file; the blocks must already be allocated
 * (see ktfs_inode_extend). Does not lock anything.
 *
 * @param inode Inode whose data is written
 * @param pos Byte offset in the file
 * @param buf Data to write
 * @param len Max number of bytes to write
 *
 * @return long: The number of bytes actually written, error code if failure occurs.
 *
 * @note Side effects: Calls ktfs_get_data_block_num, modifies blocks in the cache and marks them dirty
 */
static long ktfs_inode_write(struct ktfs_inode *inode, unsigned long long pos, const void *buf, long len) {
    unsigned long long file_size = inode->size;
    long total_bytes_written = 0;
    int result = 0;

    if (len <= 0 || pos >= file_size) return 0;

    // determine the final number of bytes to write
    long bytes_to_write = len;
    if ((unsigned long long)len > file_size - pos) {
        bytes_to_write = (long)(file_size - pos);
    }

    while (total_bytes_written < bytes_to_write) {
        unsigned long long current_pos_in_file = pos + total_bytes_written;

        // determine block index and offset
        uint32_t file_block_idx = (uint32_t)(current_pos_in_file / KTFS_BLKSZ);
        uint32_t block_offset = (uint32_t)(current_pos_in_file % KTFS_BLKSZ);

        // find physical disk block number for the file idx
        uint32_t disk_block_num = 0;
        result = ktfs_get_data_block_num(inode, file_block_idx, &disk_block_num);
        if (result != 0) {
            kprintf("KTFS Error: Failed to get block num for file block idx in writeat.\n");
            return result;
        }
        if (disk_block_num == 0) {
            kprintf("KTFS Error, Attempted write to unallocated block at file block idx %u inside writeat.\n", file_block_idx);
            return -EIO;
        }

        // calculate how many bytes to write to this block
        long bytes_remaining = bytes_to_write - total_bytes_written;
        long bytes_available_in_block = KTFS_BLKSZ - block_offset;
        long bytes_for_this_block = bytes_remaining < bytes_available_in_block ? bytes_remaining : bytes_available_in_block;

        // get physical data block through cache
        void *data_block_ptr = NULL;
        result = cache_get_block(ktfs_cache, (unsigned long long)disk_block_num * KTFS_BLKSZ, &data_block_ptr);
        if (result != 0 || data_block_ptr == NULL) {
            kprintf("KTFS Error: Failed to get data block %u from cache (%d) in writeat.\n", disk_block_num, result);
            return -EIO;
        }

        memcpy((char*)data_block_ptr + block_offset, (const char*)buf + total_bytes_written, bytes_for_this_block);
        cache_release_block(ktfs_cache, data_block_ptr, 1);

        total_bytes_written += bytes_for_this_block;
    }

    return total_bytes_written;
}

/**
 * Grows an inode to new_size bytes, allocating and zeroing every block the new
 * range needs, then writes the updated inode.
 *
 * @param inode_num Inode number
 * @param inode Inode struct to grow (updated in place). For an open inode this must be
 *        its node's copy, or the node would be overwritten with this one
 * @param new_size New size in bytes, must be at least the current size
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Allocates data and indirect blocks, writes the inode
 */
static int ktfs_inode_extend(uint16_t inode_num, struct ktfs_inode *inode, unsigned long long new_size) {
    unsigned long long current_size = inode->size;
    int result = 0;

    if (new_size < current_size) return -EINVAL;
    if (new_size > 0xFFFFFFFFULL) return -EINVAL; // size is stored in 32 bits
    if (new_size == current_size) return 0;

    // first block not yet covered by the file, and the block holding the new last byte
    uint32_t first_needed_block_idx = (uint32_t)((current_size + KTFS_BLKSZ - 1) / KTFS_BLKSZ);
    uint32_t last_needed_block_idx = (uint32_t)((new_size - 1) / KTFS_BLKSZ);

    for (uint32_t i = first_needed_block_idx; i <= last_needed_block_idx; i++) {
        uint32_t current_disk_block = 0;
        result = ktfs_get_data_block_num(inode, i, &current_disk_block);
        if (result < 0) {
            kprintf("SETEND Error: Failed lookup for block %u.\n", i);
            return result;
        }
        if (current_disk_block != 0) continue; // block already exists

        uint32_t new_block_abs = 0;
        result = ktfs_alloc_zeroed_block(&new_block_abs);
        if (result != 0) {
            kprintf("SETEND Error: No free blocks to extend file.\n");
            return result;
        }

        // update inode and indirect pointers
        result = ktfs_set_data_block_num(inode, inode_num, i, new_block_abs);
        if (result != 0) {
            kprintf("SETEND Error: Failed to set pointer for new block %u.\n", new_block_abs);
            ktfs_set_block_status(new_block_abs, 0);
            return result;
        }
    }

    // update size and write inode after success
    inode->size = (uint32_t)new_size;
    inode->mtime = ktfs_now();
    result = ktfs_write_inode(inode_num, inode);
    if (result != 0) {
        kprintf("SETEND Error: Failed to write updated inode %u.\n", inode_num);
        return -EIO;
    }
    return 0;
}

/**
 * Reads up to len bytes from the given file. Starts at byte offset of pos
 * and copies the data into buf. The function doesn't update pos. The number
 * of bytes read can be less than len if end of file is reached or if
 * there is a unallocated block "hole" in the file.
 *
 * @param io The file's I/O endpoint (within a ktfs_file struct).
 * @param pos Byte offset within the file to start reading from.
 * @param buf Buffer provided by the caller to store the read data.
 * @param len Maximum number of bytes to read into the buffer.
 *
 * @return long: The number of bytes actually read, error code if failure occurs.
 *
 * @note Side effects: Acquires and releases the shared node's lock, calls ktfs_inode_read
 */
long ktfs_readat(struct io* io, unsigned long long pos, void * buf, long len)
{
    // validate inputs
    if (io == NULL || buf == NULL || len < 0) {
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

    // check file use, then lock the inode shared with other handles on it
    struct ktfs_node *node = kf->node;
    if (!(kf->flags & KTFS_FILE_IN_USE) || node == NULL) {
        kprintf("KTFS Warning: ktfs_readat called on closed file slot.\n");
        return -EBADFD; // Bad file descriptor (closed)
    }
    lock_acquire(&node->lock);

    long total_bytes_read = ktfs_inode_read(&node->inode, pos, buf, len);

    lock_release(&node->lock);
    return total_bytes_read;
}

/**
 * Write up to len bytes from the buffer to the file represented by the io parameter,
 * this starts at pos. The function doesn't update kf->pos and doesn't increase file size.
 * Writes are truncated to the end of file bound. Updates the modification time.
 *
 * @param io The file's I/O endpoint (within a ktfs_file struct).
 * @param pos Byte offset in the file
 * @param buf buffer pointer that contains data to write to file
 * @param len Max number of bytes to write from buffer
 *
 * @return long: The number of bytes actually written, error code if failure occurs.
 *
 * @note Side effects: Acquires and releases the shared node's lock, calls ktfs_inode_write,
 *       writes the inode
 */
long ktfs_writeat(struct io* io, unsigned long long pos, const void * buf, long len) {
    // validate parameters
    if (io == NULL || buf == NULL || len < 0) {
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

    // check use flag, then lock the inode shared with other handles on it
    struct ktfs_node *node = kf->node;
    if(!(kf->flags & KTFS_FILE_IN_USE) || node == NULL) {
        kprintf("KTFS Warning: ktfs_writeat called on closed file slot.\n");
        return -EBADFD;
    }
    lock_acquire(&node->lock);

    long total_bytes_written = ktfs_inode_write(&node->inode, pos, buf, len);

    // record the modification time (the node holds the current link count, so
    // writing it back cannot undo a link or delete done while the file was open)
    if (total_bytes_written > 0) {
        node->inode.mtime = ktfs_now();
        ktfs_write_inode(node->inode_num, &node->inode);
    }

    lock_release(&node->lock);
    return total_bytes_written; // either returns bytes written or error code (negative)
}

/**
 * Performs control operations on an open KTFS file. Supports getting/setting
 * file position, getting and growing the file size, and getting the
 * logical block size (1, files are byte-addressable).
 *
 * @param io Pointer to I/O endpoint (within a ktfs_file struct).
 * @param cmd Command code
 * @param arg Argument pointer / buffer
 *
 * @return int: Command-specific return value. 0 for success on GET/SET operations,
 *         block size for GETBLKSZ, negative error code on failure.
 *
 * @note Side effects: Can read or modify pos within `ktfs_file` struct,
 *       acquires and releases the shared node's lock, SETEND allocates blocks.
 */
int ktfs_cntl(struct io *io, int cmd, void *arg) {
    int result = -ENOTSUP; // default to not supported

    // validation of parameters
    if (io == NULL) {
        return -EINVAL;
    }
    if (io->intf != &ktfs_file_iointf) {
        return -EBADFD; // non KTFS io object
    }

    struct ktfs_file *kf = (struct ktfs_file *)io;

    // SETEND allocates blocks from the shared bitmap; take the global lock first so
    // the lock order (global, then node) matches delete and the other operations
    if (cmd == IOCTL_SETEND) lock_acquire(&ktfs_global_lock);

    // check if file descriptor is valid, then lock the shared inode
    struct ktfs_node *node = kf->node;
    if (!(kf->flags & KTFS_FILE_IN_USE) || node == NULL) {
        if (cmd == IOCTL_SETEND) lock_release(&ktfs_global_lock);
        kprintf("KTFS Warning: ktfs_file_cntl called on closed file slot.\n");
        return -EBADFD; // bad file descriptor (closed)
    }
    lock_acquire(&node->lock);

    switch (cmd) {
        // get current file position
        case IOCTL_GETPOS:
            if (arg == NULL) {
                result = -EINVAL;
            } else {
                *(unsigned long long *)arg = kf->pos;
                result = 0;
            }
            break;
        // set current file position
        case IOCTL_SETPOS:
            if (arg == NULL) {
                result = -EINVAL;
            } else {
                kf->pos = *(unsigned long long *)arg;
                result = 0;
            }
            break;
        // get file size / end position
        case IOCTL_GETEND:
            if (arg == NULL) {
                result = -EINVAL;
            } else {
                *(unsigned long long *)arg = node->inode.size; // shared: includes other handles' writes
                result = 0;
            }
            break;
        // set a new end (growing only)
        case IOCTL_SETEND: {
            if(arg == NULL) {
                result = -EINVAL;
                break;
            }
            unsigned long long new_size = *(unsigned long long *)arg;
            if (new_size < node->inode.size) {
                kprintf("SETEND: Truncation not implemented.\n");
                result = -ENOTSUP;
                break;
            }
            result = ktfs_inode_extend(node->inode_num, &node->inode, new_size);
            break;
        }
        // files are byte-addressable
        case IOCTL_GETBLKSZ:
            result = 1;
            break;

        default:
            result = -ENOTSUP;
            break;
    }

    // release lock and return
    lock_release(&node->lock);
    if (cmd == IOCTL_SETEND) lock_release(&ktfs_global_lock);
    return result;
}

/**
 * Finds the first inode whose in-use flag is clear. Inode 0 is reserved and
 * inode 1 is the root, so the search starts at inode 2.
 *
 * @param inode_num_out Pointer to store the free inode number
 *
 * @return int: 0 on success, -ENOINODEBLKS if every inode is in use
 *
 * @note Side effects: Reads inode blocks through the cache
 */
static int ktfs_find_free_inode(uint16_t *inode_num_out) {
    struct ktfs_inode temp_inode;
    int result;
    uint32_t max_inodes = ktfs_sb.inode_block_count * (KTFS_BLKSZ / sizeof(struct ktfs_inode));

    if (!inode_num_out) return -EINVAL;
    *inode_num_out = 0;

    if (max_inodes > 0xFFFF) max_inodes = 0xFFFF; // directory entries hold 16-bit inode numbers

    for (uint32_t i = KTFS_ROOT_INODE + 1; i < max_inodes; i++) {
        result = ktfs_read_inode((uint16_t)i, &temp_inode);
        if (result != 0) {
            kprintf("KTFS Error: Failed reading inode %u.\n", i);
            return -EIO;
        }

        // check if flag is not set
        if (!(temp_inode.flags & KTFS_INODE_FLAG_IN_USE)) {
            *inode_num_out = (uint16_t)i;
            return 0;
        }
    }

    kprintf("KTFS Info: No free inodes found.\n");
    return -ENOINODEBLKS;
}

/**
 * Allocates a fresh inode: finds a free one, sets its flags, link count 1 and
 * timestamps, and writes it to disk.
 *
 * @param flags Type flags (KTFS_INODE_FLAG_DIR, KTFS_INODE_FLAG_SYMLINK or 0 for a file)
 * @param inode_num_out Pointer to store the new inode number
 * @param inode_out Pointer to store the new inode contents
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Writes the inode table
 */
static int ktfs_alloc_inode(uint32_t flags, uint16_t *inode_num_out, struct ktfs_inode *inode_out) {
    int result = ktfs_find_free_inode(inode_num_out);
    if (result != 0) return result;

    memset(inode_out, 0, sizeof(struct ktfs_inode));
    inode_out->flags = KTFS_INODE_FLAG_IN_USE | flags;
    inode_out->nlink = 1;
    inode_out->ctime = ktfs_now();
    inode_out->mtime = inode_out->ctime;

    result = ktfs_write_inode(*inode_num_out, inode_out);
    if (result != 0) {
        kprintf("KTFS Error: Failed to write new inode %u.\n", *inode_num_out);
        return -EIO;
    }
    return 0;
}

/**
 * Frees an inode completely: frees its blocks and zeroes the inode so it can be
 * reused. The inode must not be open: an open inode whose last name is removed is
 * kept as an orphan and freed by its last close (ktfs_node_put).
 *
 * @param inode_num Inode number
 * @param inode Current inode contents
 *
 * @return int: 0 on success, -EBUSY if the inode is open, error code otherwise
 *
 * @note Side effects: Modifies bitmap and inode table
 */
static int ktfs_release_inode(uint16_t inode_num, struct ktfs_inode *inode) {
    int result;

    // open handles still read and write its blocks
    if (ktfs_node_find(inode_num) != NULL) {
        kprintf("KTFS Error: Inode %u is still open, not freed.\n", inode_num);
        return -EBUSY;
    }

    // free data blocks and ptr blocks
    result = ktfs_free_inode_blocks(inode_num, inode);
    if(result != 0) {
        kprintf("KTFS Error: Failed to free blocks for inode %u.\n", inode_num);
        return -EIO;
    }

    // clear and free inode
    memset(inode, 0, sizeof(struct ktfs_inode));
    result = ktfs_write_inode(inode_num, inode);
    if(result != 0) {
        kprintf("KTFS Error: Failed to zero inode %u.\n", inode_num);
        return -EIO;
    }
    return 0;
}

/**
 * Removes one link from an inode: decrements nlink and frees the inode when no
 * directory entry names it any more and it is not open. If it is still open it
 * is kept as an orphan (nlink 0) and freed by the last ktfs_close().
 *
 * @param inode_num Inode number
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Writes or frees the inode
 */
static int ktfs_drop_link(uint16_t inode_num) {
    struct ktfs_inode inode;
    int result = ktfs_read_inode(inode_num, &inode);
    if (result != 0) return result;
    if (inode.nlink == 0) return -EINVAL; // nothing names it: corrupt disk

    inode.nlink--;
    if (inode.nlink > 0 || ktfs_open_node_count(inode_num) > 0) {
        // still named elsewhere, or an orphan freed by the last ktfs_close
        return ktfs_write_inode(inode_num, &inode);
    }
    return ktfs_release_inode(inode_num, &inode);
}

/**
 * Reads or writes one directory entry at a byte offset in a directory's data
 *
 * @param dir Directory inode
 * @param offset Byte offset of the entry (a multiple of KTFS_DENSZ)
 * @param entry Entry to fill (read) or store (write)
 * @param write 1 to write the entry, 0 to read it
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Reads (and for writes, dirties) a directory block in the cache
 */
static int ktfs_dir_entry_io(struct ktfs_inode *dir, unsigned long long offset, struct ktfs_dir_entry *entry, int write) {
    uint32_t disk_block_num = 0;
    void *block_ptr = NULL;

    int result = ktfs_get_data_block_num(dir, (uint32_t)(offset / KTFS_BLKSZ), &disk_block_num);
    if (result != 0) return result;
    if (disk_block_num == 0) {
        kprintf("KTFS Error: Hole in directory data at offset %u.\n", (unsigned)offset);
        return -EIO;
    }

    result = cache_get_block(ktfs_cache, (unsigned long long)disk_block_num * KTFS_BLKSZ, &block_ptr);
    if (result != 0 || block_ptr == NULL) {
        kprintf("KTFS Error: Failed to get dir data block %u (%d)\n", disk_block_num, result);
        return -EIO;
    }

    char *entry_ptr = (char *)block_ptr + (offset % KTFS_BLKSZ);
    if (write) memcpy(entry_ptr, entry, sizeof(struct ktfs_dir_entry));
    else memcpy(entry, entry_ptr, sizeof(struct ktfs_dir_entry));

    cache_release_block(ktfs_cache, block_ptr, write);
    return 0;
}

/**
 * Acts as a directory lookup. Scans the entries of one directory, comparing
 * against the name parameter, and returns the inode number when found.
 *
 * @param dir_num Inode number of the directory to search
 * @param name Name of file to search for
 * @param inode_num_out Pointer for inode number to be stored in
 * @param offset_out Optional pointer for the byte offset of the entry
 *
 * @return int: 0 on success, -ENOENT if not found, -ENOTDIR if dir_num is not a directory
 *
 * @note Side effects: Reads directory blocks through the cache
 */
static int ktfs_dir_find(uint16_t dir_num, const char *name, uint16_t *inode_num_out, unsigned long long *offset_out) {
    struct ktfs_inode dir;
    struct ktfs_dir_entry dentry;

    //  validate parameters
    if (!name || !inode_num_out || *name == '\0') return -EINVAL;
    if (strlen(name) > KTFS_MAX_FILENAME_LEN) return -ENAMETOOLONG;

    int result = ktfs_read_inode(dir_num, &dir);
    if (result != 0) return result;
    if (!(dir.flags & KTFS_INODE_FLAG_DIR)) return -ENOTDIR;

    for (unsigned long long off = 0; off < dir.size; off += sizeof(struct ktfs_dir_entry)) {
        result = ktfs_dir_entry_io(&dir, off, &dentry, 0);
        if (result != 0) return result;

        if (dentry.inode != KTFS_RESERVED_INODE &&
            strncmp(name, dentry.name, sizeof(dentry.name)) == 0) {
            *inode_num_out = dentry.inode;
            if (offset_out) *offset_out = off;
            return 0; // found file
        }
    }

    return -ENOENT; // file not found
}

/**
 * Appends an entry to a directory, growing the directory by one entry
 *
 * @param dir_num Inode number of the directory
 * @param name Entry name (must fit in a directory entry)
 * @param inode_num Inode the entry names
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: May allocate a directory block, writes the entry and the directory inode
 */
static int ktfs_dir_add(uint16_t dir_num, const char *name, uint16_t inode_num) {
    struct ktfs_inode dir;
    struct ktfs_dir_entry dentry;

    if (strlen(name) > KTFS_MAX_FILENAME_LEN) return -ENAMETOOLONG;

    int result = ktfs_read_inode(dir_num, &dir);
    if (result != 0) return result;
    if (!(dir.flags & KTFS_INODE_FLAG_DIR)) return -ENOTDIR;

    // grow the directory by one entry (allocates and zeroes a new block when needed)
    unsigned long long new_entry_offset = dir.size;
    result = ktfs_inode_extend(dir_num, &dir, new_entry_offset + sizeof(struct ktfs_dir_entry));
    if (result != 0) return result;

    memset(&dentry, 0, sizeof(dentry));
    dentry.inode = inode_num;
    strncpy(dentry.name, name, KTFS_MAX_FILENAME_LEN);
    dentry.name[KTFS_MAX_FILENAME_LEN] = '\0';

    return ktfs_dir_entry_io(&dir, new_entry_offset, &dentry, 1);
}

/**
 * Removes an entry from a directory. The last entry is moved into the gap so the
 * entries stay packed, and a directory block left empty at the end is freed.
 *
 * @param dir_num Inode number of the directory
 * @param name Name of the entry to remove
 *
 * @return int: 0 on success, -ENOENT if there is no such entry, error code otherwise
 *
 * @note Side effects: Modifies directory blocks and the directory inode, may free a block
 */
static int ktfs_dir_remove(uint16_t dir_num, const char *name) {
    struct ktfs_inode dir;
    struct ktfs_dir_entry last;
    uint16_t found_inode = 0;
    unsigned long long found_offset = 0;

    int result = ktfs_dir_find(dir_num, name, &found_inode, &found_offset);
    if (result != 0) return result;

    result = ktfs_read_inode(dir_num, &dir);
    if (result != 0) return result;

    // fill in dentry gap if found dentry isn't last one
    unsigned long long last_offset = dir.size - sizeof(struct ktfs_dir_entry);
    if (found_offset != last_offset) {
        result = ktfs_dir_entry_io(&dir, last_offset, &last, 0);
        if (result != 0) return result;
        result = ktfs_dir_entry_io(&dir, found_offset, &last, 1);
        if (result != 0) return result;
    }

    // free the last block if it no longer holds any entry
    if (last_offset % KTFS_BLKSZ == 0) {
        uint32_t file_block_idx = (uint32_t)(last_offset / KTFS_BLKSZ);
        uint32_t disk_block_num = 0;
        result = ktfs_get_data_block_num(&dir, file_block_idx, &disk_block_num);
        if (result == 0 && disk_block_num != 0) {
            result = ktfs_set_data_block_num(&dir, dir_num, file_block_idx, 0);
            if (result == 0) ktfs_set_block_status(disk_block_num, 0);
        }
    }

    // update directory size
    dir.size = (uint32_t)last_offset;
    dir.mtime = ktfs_now();
    return ktfs_write_inode(dir_num, &dir);
}

/**
 * Changes the inode an existing directory entry points to (used to update ".."
 * when a directory moves)
 *
 * @param dir_num Inode number of the directory
 * @param name Name of the entry
 * @param inode_num New inode number for the entry
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Modifies one directory block
 */
static int ktfs_dir_set_inode(uint16_t dir_num, const char *name, uint16_t inode_num) {
    struct ktfs_inode dir;
    struct ktfs_dir_entry dentry;
    uint16_t old_inode = 0;
    unsigned long long offset = 0;

    int result = ktfs_dir_find(dir_num, name, &old_inode, &offset);
    if (result != 0) return result;
    result = ktfs_read_inode(dir_num, &dir);
    if (result != 0) return result;
    result = ktfs_dir_entry_io(&dir, offset, &dentry, 0);
    if (result != 0) return result;
    dentry.inode = inode_num;
    return ktfs_dir_entry_io(&dir, offset, &dentry, 1);
}

/**
 * Walks a path from the root directory to an inode. Each component is looked up
 * in the directory reached so far; "." and ".." are ordinary directory entries.
 * Symbolic links are followed (up to KTFS_SYMLINK_MAX_DEPTH times): a relative
 * target continues from the directory holding the link, an absolute one from the root.
 *
 * @param path Path to look up; a missing leading '/' is treated as starting at the root
 * @param follow_last 1 to follow a symlink in the last component, 0 to return the link itself
 * @param inode_num_out Pointer to store the inode number found
 *
 * @return int: 0 on success, -ENOENT, -ENOTDIR, -ELOOP, -ENAMETOOLONG or another error code
 *
 * @note Side effects: Reads directory and inode blocks through the cache, allocates temporary buffers
 */
static int ktfs_lookup(const char *path, int follow_last, uint16_t *inode_num_out) {
    char name[KTFS_MAX_FILENAME_LEN + 1];
    struct ktfs_inode inode;
    uint16_t cur = KTFS_ROOT_INODE;
    uint16_t next = 0;
    int symlinks_followed = 0;
    int result = 0;

    if (!path || !inode_num_out) return -EINVAL;
    if (strlen(path) >= KTFS_PATH_MAX) return -ENAMETOOLONG;

    // buf holds the path still to walk, tmp is used to splice in symlink targets
    char *buf = kmalloc(KTFS_PATH_MAX);
    char *tmp = kmalloc(KTFS_PATH_MAX);
    if (!buf || !tmp) {
        if (buf) kfree(buf);
        if (tmp) kfree(tmp);
        return -ENOMEM;
    }
    strncpy(buf, path, KTFS_PATH_MAX);
    buf[KTFS_PATH_MAX - 1] = '\0';
    char *p = buf;

    for (;;) {
        while (*p == '/') p++;
        if (*p == '\0') {
            *inode_num_out = cur;
            result = 0;
            break;
        }

        // extract next component
        char *end = p;
        while (*end != '\0' && *end != '/') end++;
        size_t len = end - p;
        if (len > KTFS_MAX_FILENAME_LEN) {
            result = -ENAMETOOLONG;
            break;
        }
        memcpy(name, p, len);
        name[len] = '\0';

        char *rest = end;
        while (*rest == '/') rest++;
        int is_last = (*rest == '\0');

        result = ktfs_dir_find(cur, name, &next, NULL);
        if (result != 0) break;

        result = ktfs_read_inode(next, &inode);
        if (result != 0) break;

        if ((inode.flags & KTFS_INODE_FLAG_SYMLINK) && (!is_last || follow_last)) {
            if (++symlinks_followed > KTFS_SYMLINK_MAX_DEPTH) {
                result = -ELOOP;
                break;
            }
            if (inode.size >= KTFS_PATH_MAX) {
                result = -ENAMETOOLONG;
                break;
            }
            long n = ktfs_inode_read(&inode, 0, tmp, inode.size);
            if (n < 0) {
                result = (int)n;
                break;
            }
            tmp[n] = '\0';

            // new path to walk is the link target followed by the rest of this path
            if ((size_t)n + 1 + strlen(rest) >= KTFS_PATH_MAX) {
                result = -ENAMETOOLONG;
                break;
            }
            if (*rest != '\0') {
                tmp[n] = '/';
                strncpy(tmp + n + 1, rest, KTFS_PATH_MAX - n - 1);
                tmp[KTFS_PATH_MAX - 1] = '\0';
            }
            memcpy(buf, tmp, KTFS_PATH_MAX);
            p = buf;
            if (*p == '/') cur = KTFS_ROOT_INODE; // absolute target restarts at the root
            continue;
        }

        if (!is_last && !(inode.flags & KTFS_INODE_FLAG_DIR)) {
            result = -ENOTDIR;
            break;
        }

        cur = next;
        p = rest;
    }

    kfree(buf);
    kfree(tmp);
    return result;
}

/**
 * Splits a path into its parent directory and final name, and looks up the parent.
 * Used by operations that create or remove a name.
 *
 * @param path Path whose parent is wanted
 * @param parent_num_out Pointer to store the parent directory's inode number
 * @param name_out Buffer of at least KTFS_MAX_FILENAME_LEN+1 bytes for the final name
 *
 * @return int: 0 on success; -EINVAL if the final name is empty, "." or "..";
 *         -ENOTDIR if the parent is not a directory; another error code otherwise
 *
 * @note Side effects: Calls ktfs_lookup, allocates a temporary buffer
 */
static int ktfs_lookup_parent(const char *path, uint16_t *parent_num_out, char *name_out) {
    struct ktfs_inode parent;
    int result;

    if (!path || strlen(path) >= KTFS_PATH_MAX) return path ? -ENAMETOOLONG : -EINVAL;

    char *dir = kmalloc(KTFS_PATH_MAX);
    if (!dir) return -ENOMEM;
    strncpy(dir, path, KTFS_PATH_MAX);
    dir[KTFS_PATH_MAX - 1] = '\0';

    // drop trailing slashes, then split at the last '/'
    size_t len = strlen(dir);
    while (len > 1 && dir[len - 1] == '/') dir[--len] = '\0';

    char *slash = strrchr(dir, '/');
    char *base = slash ? slash + 1 : dir;

    if (*base == '\0' || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) {
        kfree(dir);
        return -EINVAL;
    }
    if (strlen(base) > KTFS_MAX_FILENAME_LEN) {
        kfree(dir);
        return -ENAMETOOLONG;
    }
    strncpy(name_out, base, KTFS_MAX_FILENAME_LEN + 1);

    // the parent is everything before the last '/', or the root
    if (slash) *slash = '\0';
    else dir[0] = '\0';

    result = ktfs_lookup(dir, 1, parent_num_out);
    kfree(dir);
    if (result != 0) return result;

    result = ktfs_read_inode(*parent_num_out, &parent);
    if (result != 0) return result;
    if (!(parent.flags & KTFS_INODE_FLAG_DIR)) return -ENOTDIR;
    return 0;
}

/**
 * Fills a struct fsinfo from an inode
 *
 * @param inode_num Inode number
 * @param inode Inode contents
 * @param name Name to report
 * @param info Struct to fill
 */
static void ktfs_fill_info(uint16_t inode_num, const struct ktfs_inode *inode, const char *name, struct fsinfo *info) {
    memset(info, 0, sizeof(struct fsinfo));
    info->inode = inode_num;
    if (inode->flags & KTFS_INODE_FLAG_DIR) info->type = FSINFO_TYPE_DIR;
    else if (inode->flags & KTFS_INODE_FLAG_SYMLINK) info->type = FSINFO_TYPE_SYMLINK;
    else info->type = FSINFO_TYPE_FILE;
    info->size = inode->size;
    info->nlink = inode->nlink;
    info->ctime = inode->ctime;
    info->mtime = inode->mtime;
    strncpy(info->name, name, FSINFO_NAME_MAX);
    info->name[FSINFO_NAME_MAX - 1] = '\0';
}

/**
 * Creates a new, empty file. Finds and allocates a free inode and adds an entry
 * for it to the parent directory.
 *
 * @param name Absolute path of the file to create; its parent directory must exist
 *
 * @return int: 0 on success, -EEXIST if the name is taken, error code otherwise
 *
 * @note Side effects: Modifies the inode table, the parent directory and the bitmap,
 *       acquires and releases global lock, flushes the cache
 */
int ktfs_create(const char *name) {
    char base[KTFS_MAX_FILENAME_LEN + 1];
    struct ktfs_inode new_inode;
    uint16_t parent_num = 0;
    uint16_t existing_inode_num = 0;
    uint16_t new_inode_num = 0;
    int result;

    // validate parameters
    if(!name || *name == '\0') return -EINVAL;
    if(!ktfs_mounted || ktfs_cache == NULL) return -EIO;

    lock_acquire(&ktfs_global_lock);

    result = ktfs_lookup_parent(name, &parent_num, base);
    if (result == 0) {
        // check if file already exists
        result = ktfs_dir_find(parent_num, base, &existing_inode_num, NULL);
        if (result == 0) result = -EEXIST;
        else if (result == -ENOENT) result = 0;
    }
    if (result == 0) result = ktfs_alloc_inode(0, &new_inode_num, &new_inode);
    if (result == 0) {
        result = ktfs_dir_add(parent_num, base, new_inode_num);
        if (result != 0) ktfs_release_inode(new_inode_num, &new_inode); // roll back the inode
    }

    if (result == 0 && cache_flush(ktfs_cache) != 0) {
        kprintf("KTFS Error: Cache flush failed in create() - FS inconsistent.\n");
        result = -EIO;
    }

    lock_release(&ktfs_global_lock);
    return result;
}

/**
 * Removes a name for a file or symbolic link. The inode and its blocks are freed
 * once no directory entry names it (nlink reaches 0) and the last open instance is
 * closed; until then open instances keep reading and writing it.
 *
 * @param name Absolute path of the file (a symlink itself is removed, not its target)
 *
 * @return int: 0 on success, -EISDIR for a directory (use rmdir), error code otherwise
 *
 * @note Side effects: Modifies the parent directory, inode table and bitmap,
 *       acquires and releases global lock, flushes cache.
 */
int ktfs_delete(const char * name) {
    char base[KTFS_MAX_FILENAME_LEN + 1];
    struct ktfs_inode inode;
    uint16_t parent_num = 0;
    uint16_t inode_num = 0;
    int result;

    // validation and setup
    if(!name || *name == '\0') return -EINVAL;
    if(!ktfs_mounted || ktfs_cache == NULL) return -EIO;

    lock_acquire(&ktfs_global_lock);

    result = ktfs_lookup_parent(name, &parent_num, base);
    if (result == 0) result = ktfs_dir_find(parent_num, base, &inode_num, NULL);
    if (result == 0) result = ktfs_read_inode(inode_num, &inode);
    if (result == 0 && (inode.flags & KTFS_INODE_FLAG_DIR)) result = -EISDIR;
    if (result == 0) result = ktfs_dir_remove(parent_num, base);
    if (result == 0) result = ktfs_drop_link(inode_num);

    if (result == 0 && cache_flush(ktfs_cache) != 0) {
        kprintf("KTFS Warning: Cache flush failed at end of ktfs_delete().\n");
    }

    lock_release(&ktfs_global_lock);
    return result;
}

/**
 * Creates a directory containing "." and "..", and adds it to its parent
 *
 * @param path Absolute path of the new directory
 *
 * @return int: 0 on success, -EEXIST if the name is taken, error code otherwise
 *
 * @note Side effects: Modifies the inode table, bitmap and parent directory (whose
 *       link count grows by one), acquires and releases global lock, flushes cache
 */
int ktfs_mkdir(const char * path) {
    char base[KTFS_MAX_FILENAME_LEN + 1];
    struct ktfs_inode new_dir;
    struct ktfs_inode parent;
    uint16_t parent_num = 0;
    uint16_t existing = 0;
    uint16_t new_num = 0;
    int result;

    if (!path || *path == '\0') return -EINVAL;
    if (!ktfs_mounted || ktfs_cache == NULL) return -EIO;

    lock_acquire(&ktfs_global_lock);

    result = ktfs_lookup_parent(path, &parent_num, base);
    if (result == 0) {
        result = ktfs_dir_find(parent_num, base, &existing, NULL);
        if (result == 0) result = -EEXIST;
        else if (result == -ENOENT) result = 0;
    }
    if (result == 0) result = ktfs_alloc_inode(KTFS_INODE_FLAG_DIR, &new_num, &new_dir);
    if (result == 0) {
        // nlink 2: the entry in the parent and the directory's own "."
        new_dir.nlink = 2;
        result = ktfs_write_inode(new_num, &new_dir);
        if (result == 0) result = ktfs_dir_add(new_num, ".", new_num);
        if (result == 0) result = ktfs_dir_add(new_num, "..", parent_num);
        if (result == 0) result = ktfs_dir_add(parent_num, base, new_num);
        if (result != 0) {
            ktfs_read_inode(new_num, &new_dir);
            ktfs_release_inode(new_num, &new_dir); // roll back the half-made directory
        }
    }
    if (result == 0) {
        // the new ".." links to the parent
        result = ktfs_read_inode(parent_num, &parent);
        if (result == 0) {
            parent.nlink++;
            result = ktfs_write_inode(parent_num, &parent);
        }
    }

    if (result == 0 && cache_flush(ktfs_cache) != 0) result = -EIO;

    lock_release(&ktfs_global_lock);
    return result;
}

/**
 * Removes an empty directory
 *
 * @param path Absolute path of the directory
 *
 * @return int: 0 on success, -ENOTEMPTY if it holds anything besides "." and "..",
 *         -ENOTDIR if it is not a directory, -EINVAL for the root, error code otherwise
 *
 * @note Side effects: Modifies the parent directory (link count drops by one), inode table
 *       and bitmap, acquires and releases global lock, flushes cache
 */
int ktfs_rmdir(const char * path) {
    char base[KTFS_MAX_FILENAME_LEN + 1];
    struct ktfs_inode dir;
    struct ktfs_inode parent;
    uint16_t parent_num = 0;
    uint16_t dir_num = 0;
    int result;

    if (!path || *path == '\0') return -EINVAL;
    if (!ktfs_mounted || ktfs_cache == NULL) return -EIO;

    lock_acquire(&ktfs_global_lock);

    // lookup_parent rejects "/", "." and ".." as final names
    result = ktfs_lookup_parent(path, &parent_num, base);
    if (result == 0) result = ktfs_dir_find(parent_num, base, &dir_num, NULL);
    if (result == 0) result = ktfs_read_inode(dir_num, &dir);
    if (result == 0 && !(dir.flags & KTFS_INODE_FLAG_DIR)) result = -ENOTDIR;
    if (result == 0 && dir.size > 2 * sizeof(struct ktfs_dir_entry)) result = -ENOTEMPTY;
    if (result == 0) result = ktfs_dir_remove(parent_num, base);
    if (result == 0) result = ktfs_release_inode(dir_num, &dir);
    if (result == 0) {
        // the removed directory's ".." no longer links to the parent
        result = ktfs_read_inode(parent_num, &parent);
        if (result == 0) {
            parent.nlink--;
            result = ktfs_write_inode(parent_num, &parent);
        }
    }

    if (result == 0 && cache_flush(ktfs_cache) != 0) result = -EIO;

    lock_release(&ktfs_global_lock);
    return result;
}

/**
 * Renames or moves a file, symlink or directory. An existing file at the new path
 * is replaced; an existing directory there is an error. A directory cannot be moved
 * inside itself. Moving a directory to another parent updates its ".." entry and the
 * link counts of both parents.
 *
 * @param oldpath Absolute path of the existing entry
 * @param newpath Absolute path it should get
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Modifies both parent directories, may free a replaced file,
 *       acquires and releases global lock, flushes cache
 */
int ktfs_rename(const char * oldpath, const char * newpath) {
    char old_base[KTFS_MAX_FILENAME_LEN + 1];
    char new_base[KTFS_MAX_FILENAME_LEN + 1];
    struct ktfs_inode inode;
    struct ktfs_inode other;
    uint16_t old_parent = 0, new_parent = 0;
    uint16_t inode_num = 0, existing = 0;
    int result;

    if (!oldpath || !newpath || *oldpath == '\0' || *newpath == '\0') return -EINVAL;
    if (!ktfs_mounted || ktfs_cache == NULL) return -EIO;

    lock_acquire(&ktfs_global_lock);

    result = ktfs_lookup_parent(oldpath, &old_parent, old_base);
    if (result == 0) result = ktfs_dir_find(old_parent, old_base, &inode_num, NULL);
    if (result == 0) result = ktfs_read_inode(inode_num, &inode);
    if (result == 0) result = ktfs_lookup_parent(newpath, &new_parent, new_base);
    if (result != 0) goto done;

    int is_dir = (inode.flags & KTFS_INODE_FLAG_DIR) != 0;

    // a directory cannot move into itself or one of its subdirectories
    if (is_dir) {
        uint16_t walk = new_parent;
        while (result == 0) {
            if (walk == inode_num) {
                result = -EINVAL;
                break;
            }
            if (walk == KTFS_ROOT_INODE) break;
            result = ktfs_dir_find(walk, "..", &walk, NULL);
        }
        if (result != 0) goto done;
    }

    // deal with an entry already using the new name
    result = ktfs_dir_find(new_parent, new_base, &existing, NULL);
    if (result == 0) {
        if (existing == inode_num) {
            result = 0; // renaming onto itself (or a hard link to it) does nothing
            goto done;
        }
        result = ktfs_read_inode(existing, &other);
        if (result == 0 && (other.flags & KTFS_INODE_FLAG_DIR)) result = -EEXIST;
        if (result == 0 && is_dir) result = -ENOTDIR;
        if (result == 0) result = ktfs_dir_remove(new_parent, new_base);
        if (result == 0) result = ktfs_drop_link(existing);
        if (result != 0) goto done;
    } else if (result != -ENOENT) {
        goto done;
    }

    // add the new name first so the entry is never lost
    result = ktfs_dir_add(new_parent, new_base, inode_num);
    if (result == 0) result = ktfs_dir_remove(old_parent, old_base);
    if (result != 0) goto done;

    // a directory that changed parent points ".." at the new one
    if (is_dir && old_parent != new_parent) {
        result = ktfs_dir_set_inode(inode_num, "..", new_parent);
        if (result == 0) result = ktfs_read_inode(old_parent, &other);
        if (result == 0) {
            other.nlink--;
            result = ktfs_write_inode(old_parent, &other);
        }
        if (result == 0) result = ktfs_read_inode(new_parent, &other);
        if (result == 0) {
            other.nlink++;
            result = ktfs_write_inode(new_parent, &other);
        }
    }

done:
    if (result == 0 && cache_flush(ktfs_cache) != 0) result = -EIO;
    lock_release(&ktfs_global_lock);
    return result;
}

/**
 * Creates a hard link: a second name for an existing file
 *
 * @param oldpath Absolute path of the existing file (not followed if it is a symlink)
 * @param newpath Absolute path of the new name
 *
 * @return int: 0 on success, -EISDIR for directories, -EEXIST if the new name is taken,
 *         error code otherwise
 *
 * @note Side effects: Adds a directory entry, increments the file's link count,
 *       acquires and releases global lock, flushes cache
 */
int ktfs_link(const char * oldpath, const char * newpath) {
    char base[KTFS_MAX_FILENAME_LEN + 1];
    struct ktfs_inode inode;
    uint16_t inode_num = 0, parent_num = 0, existing = 0;
    int result;

    if (!oldpath || !newpath || *oldpath == '\0' || *newpath == '\0') return -EINVAL;
    if (!ktfs_mounted || ktfs_cache == NULL) return -EIO;

    lock_acquire(&ktfs_global_lock);

    result = ktfs_lookup(oldpath, 0, &inode_num);
    if (result == 0) result = ktfs_read_inode(inode_num, &inode);
    if (result == 0 && (inode.flags & KTFS_INODE_FLAG_DIR)) result = -EISDIR;
    if (result == 0 && inode.nlink == 0xFFFF) result = -EINVAL;
    if (result == 0) result = ktfs_lookup_parent(newpath, &parent_num, base);
    if (result == 0) {
        result = ktfs_dir_find(parent_num, base, &existing, NULL);
        if (result == 0) result = -EEXIST;
        else if (result == -ENOENT) result = 0;
    }
    if (result == 0) result = ktfs_dir_add(parent_num, base, inode_num);
    if (result == 0) {
        // read again: dir_add can block, and a write through an open handle may
        // have changed the inode (its mtime) meanwhile
        result = ktfs_read_inode(inode_num, &inode);
        if (result == 0) {
            inode.nlink++;
            result = ktfs_write_inode(inode_num, &inode);
        }
    }

    if (result == 0 && cache_flush(ktfs_cache) != 0) result = -EIO;
    lock_release(&ktfs_global_lock);
    return result;
}

/**
 * Creates a symbolic link whose contents are the target path. The target does not
 * need to exist.
 *
 * @param target Path the link points to (stored as given, may be relative)
 * @param linkpath Absolute path of the new link
 *
 * @return int: 0 on success, -EEXIST if the name is taken, error code otherwise
 *
 * @note Side effects: Allocates an inode and a data block, adds a directory entry,
 *       acquires and releases global lock, flushes cache
 */
int ktfs_symlink(const char * target, const char * linkpath) {
    char base[KTFS_MAX_FILENAME_LEN + 1];
    struct ktfs_inode link;
    uint16_t parent_num = 0, existing = 0, link_num = 0;
    int result;

    if (!target || !linkpath || *target == '\0' || *linkpath == '\0') return -EINVAL;
    size_t target_len = strlen(target);
    if (target_len >= KTFS_PATH_MAX) return -ENAMETOOLONG;
    if (!ktfs_mounted || ktfs_cache == NULL) return -EIO;

    lock_acquire(&ktfs_global_lock);

    result = ktfs_lookup_parent(linkpath, &parent_num, base);
    if (result == 0) {
        result = ktfs_dir_find(parent_num, base, &existing, NULL);
        if (result == 0) result = -EEXIST;
        else if (result == -ENOENT) result = 0;
    }
    if (result == 0) result = ktfs_alloc_inode(KTFS_INODE_FLAG_SYMLINK, &link_num, &link);
    if (result == 0) {
        result = ktfs_inode_extend(link_num, &link, target_len);
        if (result == 0 && ktfs_inode_write(&link, 0, target, target_len) != (long)target_len) result = -EIO;
        if (result == 0) result = ktfs_dir_add(parent_num, base, link_num);
        if (result != 0) ktfs_release_inode(link_num, &link);
    }

    if (result == 0 && cache_flush(ktfs_cache) != 0) result = -EIO;
    lock_release(&ktfs_global_lock);
    return result;
}

/**
 * Returns information about the index-th entry of a directory, without following
 * symbolic links (a link is reported as FSINFO_TYPE_SYMLINK)
 *
 * @param path Absolute path of the directory
 * @param index Entry index, starting at 0 ("." and ".." come first)
 * @param info Struct to fill
 *
 * @return int: 0 on success, -ENOENT past the last entry, -ENOTDIR if path is not a
 *         directory, error code otherwise
 *
 * @note Side effects: Reads directory and inode blocks, acquires and releases global lock
 */
int ktfs_readdir(const char * path, int index, struct fsinfo * info) {
    struct ktfs_inode dir;
    struct ktfs_inode child;
    struct ktfs_dir_entry dentry;
    uint16_t dir_num = 0;
    int result;

    if (!path || !info || index < 0) return -EINVAL;
    if (!ktfs_mounted) return -EIO;

    lock_acquire(&ktfs_global_lock);

    result = ktfs_lookup(path, 1, &dir_num);
    if (result == 0) result = ktfs_read_inode(dir_num, &dir);
    if (result == 0 && !(dir.flags & KTFS_INODE_FLAG_DIR)) result = -ENOTDIR;
    if (result == 0) {
        unsigned long long offset = (unsigned long long)index * sizeof(struct ktfs_dir_entry);
        if (offset >= dir.size) result = -ENOENT;
        else result = ktfs_dir_entry_io(&dir, offset, &dentry, 0);
    }
    if (result == 0) result = ktfs_read_inode(dentry.inode, &child);
    if (result == 0) ktfs_fill_info(dentry.inode, &child, dentry.name, info);

    lock_release(&ktfs_global_lock);
    return result;
}

/**
 * Returns information about a file or directory, following symbolic links
 *
 * @param path Absolute path
 * @param info Struct to fill; name is the last component of path ("/" for the root)
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Reads inode blocks, acquires and releases global lock
 */
int ktfs_stat(const char * path, struct fsinfo * info) {
    struct ktfs_inode inode;
    uint16_t inode_num = 0;
    int result;

    if (!path || !info) return -EINVAL;
    if (!ktfs_mounted) return -EIO;

    lock_acquire(&ktfs_global_lock);
    result = ktfs_lookup(path, 1, &inode_num);
    if (result == 0) result = ktfs_read_inode(inode_num, &inode);
    lock_release(&ktfs_global_lock);
    if (result != 0) return result;

    // report the last path component as the name
    const char *name = strrchr(path, '/');
    name = (name && name[1] != '\0') ? name + 1 : (name ? "/" : path);
    ktfs_fill_info(inode_num, &inode, name, info);
    return 0;
}

/**
 * Reads the target of a symbolic link
 *
 * @param path Absolute path of the link (the last component is not followed)
 * @param buf Buffer for the target; it is null-terminated
 * @param bufsz Size of buf
 *
 * @return long: Length of the target, -EINVAL if path is not a symlink, error code otherwise
 *
 * @note Side effects: Reads inode and data blocks, acquires and releases global lock
 */
long ktfs_readlink(const char * path, char * buf, long bufsz) {
    struct ktfs_inode inode;
    uint16_t inode_num = 0;
    long result;

    if (!path || !buf || bufsz <= 0) return -EINVAL;
    if (!ktfs_mounted) return -EIO;

    lock_acquire(&ktfs_global_lock);
    result = ktfs_lookup(path, 0, &inode_num);
    if (result == 0) result = ktfs_read_inode(inode_num, &inode);
    if (result == 0 && !(inode.flags & KTFS_INODE_FLAG_SYMLINK)) result = -EINVAL;
    if (result == 0) {
        result = ktfs_inode_read(&inode, 0, buf, bufsz - 1);
        if (result >= 0) buf[result] = '\0';
    }
    lock_release(&ktfs_global_lock);
    return result;
}

/**
 * Modifies a bit in a given bitmap block to the specified value.
 *
 * @param bitmap_data Ptr to raw byte data of one bitmap block
 * @param bit_index bit index
 * @param set_to_one bit value desired
 *
 * @return int: 1 if bit modified, 0 if not modified
 *
 * @note Side effects: Potentially modifies a bit in a single bitmap block
 */
static int modify_bitmap_bit(uint8_t *bitmap_data, uint32_t bit_index, int set_to_one) {
    uint32_t byte_index = bit_index/8;
    uint8_t bit_mask = 1 << (bit_index %8);
    uint8_t current_byte = bitmap_data[byte_index];
    int bit_is_set = (current_byte & bit_mask) != 0;

    if(set_to_one && !bit_is_set) {
        bitmap_data[byte_index] = current_byte | bit_mask;
        return 1;
    } else if(!set_to_one && bit_is_set) {
        bitmap_data[byte_index] = current_byte & ~bit_mask;
        return 1;
    } else {
        return 0; // bit already in desired state
    }
}

/**
 * Frees all data blocks and intermediate pointer blocks associated with an inode
 *
 * @param inode_num Inode number for error messages
 * @param inode Pointer to inode struct to have blocks freed
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Reads indirect blocks with cache, calls ktfs_set_block_status()
 *       to modify bitmap for data and pointer blocks
 */
static int ktfs_free_inode_blocks(uint16_t inode_num, const struct ktfs_inode *inode) {
    int final_result = 0;
    int result;

    // free direct blocks
    for (int i = 0; i < KTFS_NUM_DIRECT_DATA_BLOCKS; i++) {
        result = ktfs_tree_free(inode->block[i], 0, inode_num);
        if (result != 0) final_result = result;
    }

    // free indirect trees
    result = ktfs_tree_free(inode->indirect, 1, inode_num);
    if (result != 0) final_result = result;
    for (int i = 0; i < KTFS_NUM_DINDIRECT_BLOCKS; i++) {
        result = ktfs_tree_free(inode->dindirect[i], 2, inode_num);
        if (result != 0) final_result = result;
    }
    result = ktfs_tree_free(inode->tindirect, 3, inode_num);
    if (result != 0) final_result = result;

    return final_result;
}

/**
 * Updates status of specific block in bitmap by modifying correct bit.
 * Reads and modifies relevant bitmap block via cache.
 *
 * @param block_num Absolute disk block number to modify
 * @param used 1 for block mark as used, 0 for free
 *
 * @return int: 0 for success, error code otherwise
 *
 * @note Side effects: Calls cache_get_block and cache_release_block, calls modify_bitmap_bit,
 *       reads and potentially modifies a bitmap block in cache, can mark a block as dirty
 */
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

    if(bitmap_block_index >= ktfs_sb.bitmap_block_count) {
        kprintf("KTFS Error: Calculated bitmap block index %u out of range.\n", bitmap_block_index);
        return -EIO;
    }

    // calculate absolute disk block number of bitmap block
    uint32_t bitmap_disk_block_num = 1 + bitmap_block_index;

    void *bitmap_block_ptr = NULL;
    int result = cache_get_block(ktfs_cache, (unsigned long long)bitmap_disk_block_num * KTFS_BLKSZ, &bitmap_block_ptr);
    if(result != 0 || bitmap_block_ptr == NULL) {
        kprintf("KTFS Error: Failed to get bitmap block %u in ktfs_set_block_status().\n", bitmap_disk_block_num);
        return -EIO;
    }

    int changed = modify_bitmap_bit((uint8_t *)bitmap_block_ptr, bit_index_in_block, used);
    cache_release_block(ktfs_cache, bitmap_block_ptr, changed); // mark dirty if changed

    return 0;
}

/**
 * Returns the index of the first 0 in the given bitmap block.
 *
 * @param bitmap_data Bitmap block that we search through
 *
 * @return int: bit index of 0 in bitmap block, -1 if none are found in the given block
 */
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
    return -1; // no zero bit found
}

/**
 * Scans filesystem block bitmap sequentially to find first available block.
 * Marks the block as used in the bitmap and returns allocated block number
 * through *block_num_out.
 *
 * @param block_num_out Pointer to store found free block number
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Calls cache_get_block and cache_release_block, modifies value pointed to
 *       by block_num_out, modifies bit corresponding to found block in cache,
 *       marks modified bitmap block dirty in cache
 */
static int ktfs_find_free_block(uint32_t *block_num_out) {
    if (!block_num_out) return -EINVAL;

    // data block 0 is reserved, so allocation starts after it
    uint32_t first_data_block = ktfs_first_data_block();
    uint32_t bits_per_block = KTFS_BLKSZ * 8;

    for(uint32_t bitmap_block_idx = 0; bitmap_block_idx < ktfs_sb.bitmap_block_count; bitmap_block_idx++) {
        uint32_t bitmap_disk_block_num = 1 + bitmap_block_idx;

        void *bitmap_block_ptr = NULL;
        int result = cache_get_block(ktfs_cache, (unsigned long long)bitmap_disk_block_num * KTFS_BLKSZ,
                        &bitmap_block_ptr);
        if(result != 0 || bitmap_block_ptr == NULL) {
            kprintf("KTFS Error: Failed to get bitmap block %u in ktfs_find_free_block().\n", bitmap_disk_block_num);
            return -EIO;
        }

        int bit_index_in_block = find_first_zero_bit((uint8_t*)bitmap_block_ptr);

        if(bit_index_in_block != -1) {
            uint32_t potential_block_num = (bitmap_block_idx * bits_per_block) + bit_index_in_block;

            // ensure found block is in valid range
            if(potential_block_num < ktfs_sb.block_count && potential_block_num > first_data_block) {
                modify_bitmap_bit((uint8_t *)bitmap_block_ptr, bit_index_in_block, 1); // set used
                cache_release_block(ktfs_cache, bitmap_block_ptr, 1); // mark dirty
                *block_num_out = potential_block_num;
                return 0;
            } else if (potential_block_num < ktfs_sb.block_count) {
                kprintf("KTFS Warning: Found zero bit for metadata block %u.\n", potential_block_num);
            }
        }
        // no usable free bit in this bitmap block or found but invalid
        cache_release_block(ktfs_cache, bitmap_block_ptr, 0);
    }

    kprintf("KTFS Error: No free data blocks found.\n");
    return -ENODATABLKS;
}

/**
 * Allocates a block and fills it with zeros
 *
 * @param block_num_out Pointer to store the absolute block number
 *
 * @return int: 0 on success, error code otherwise
 *
 * @note Side effects: Marks the block used in the bitmap, writes zeros to it through the cache
 */
static int ktfs_alloc_zeroed_block(uint32_t *block_num_out) {
    void *block_ptr = NULL;

    int result = ktfs_find_free_block(block_num_out);
    if (result != 0) return -ENODATABLKS;

    result = cache_get_block(ktfs_cache, (unsigned long long)*block_num_out * KTFS_BLKSZ, &block_ptr);
    if (result != 0 || block_ptr == NULL) {
        kprintf("KTFS Error: Failed to get/zero new block %u.\n", *block_num_out);
        ktfs_set_block_status(*block_num_out, 0);
        return -EIO;
    }
    memset(block_ptr, 0, KTFS_BLKSZ);
    cache_release_block(ktfs_cache, block_ptr, 1);
    return 0;
}

/**
 * Writes any buffered data from dirty blocks held in the block cache to
 * storage device. This ensures data persistence up to the point of the flush.
 *
 * @return 0 on success, negative error code on failure
 *
 * @note Side effects: Calls cache_flush() on global ktfs_cache. Acquires and releases ktfs_global_lock.
 */
int ktfs_flush(void) {
    int result = 0;

    lock_acquire(&ktfs_global_lock);
    if (!ktfs_mounted) {
        lock_release(&ktfs_global_lock);
        return 0; // nothing to flush
    }

    if (ktfs_cache == NULL) {
         lock_release(&ktfs_global_lock);
         kprintf("KTFS Error: Flush called, FS mounted but cache is NULL\n");
         return -EIO;
    }

    result = cache_flush(ktfs_cache);
    lock_release(&ktfs_global_lock);

    if (result != 0) {
        kprintf("KTFS Error: Cache flush operation failed (%d).\n", result);
    }
    return result;
}

/**
 * Counts the open instances of an inode: the reference count of its shared node.
 * Each ktfs_open() takes one reference, so this is the number of opens not yet closed.
 *
 * @param inode_num Inode number to look for
 *
 * @return int: Number of open instances of the inode (0 if it is not open)
 *
 * @note Call with ktfs_global_lock held, so nodes are not taken or freed meanwhile
 */
static int ktfs_open_node_count(uint16_t inode_num) {
    struct ktfs_node *node = ktfs_node_find(inode_num);
    return (node != NULL) ? node->refcnt : 0;
}

/**
 * Finds the shared in-memory node of an open inode
 *
 * @param inode_num Inode number to look for
 *
 * @return struct ktfs_node *: The node, or NULL if the inode is not open
 *
 * @note Nodes are taken and freed only under ktfs_global_lock. This does not block,
 *       so a caller without that lock gets an answer that holds until it next blocks
 */
static struct ktfs_node *ktfs_node_find(uint16_t inode_num) {
    if (inode_num == KTFS_RESERVED_INODE) return NULL;
    for (int i = 0; i < KTFS_MAX_OPEN_FILES; i++) {
        if (ktfs_nodes[i].refcnt > 0 && ktfs_nodes[i].inode_num == inode_num)
            return &ktfs_nodes[i];
    }
    return NULL;
}

/**
 * Takes a reference on an inode's shared node for a new open handle. If the inode
 * is already open its node is shared; otherwise a free node is filled from disk.
 *
 * @param inode_num Inode to open
 * @param node_out Pointer to store the node
 *
 * @return int: 0 on success; -EISDIR for a directory, -EMFILE if no node is free,
 *         error code if the inode cannot be read
 *
 * @note Call with ktfs_global_lock held. Side effects: May read the inode table
 */
static int ktfs_node_get(uint16_t inode_num, struct ktfs_node **node_out) {
    struct ktfs_node *node = ktfs_node_find(inode_num);
    if (node != NULL) {
        node->refcnt++;
        *node_out = node;
        return 0;
    }

    for (int i = 0; i < KTFS_MAX_OPEN_FILES && node == NULL; i++) {
        if (ktfs_nodes[i].refcnt == 0) node = &ktfs_nodes[i];
    }
    if (node == NULL) return -EMFILE; // not reached: one node per open file at most

    // not open yet (ktfs_node_find returned NULL), so this reads the disk copy
    struct ktfs_inode inode;
    int result = ktfs_read_inode(inode_num, &inode);
    if (result != 0) return result;
    if (!(inode.flags & KTFS_INODE_FLAG_IN_USE)) return -ENOENT; // corrupt directory entry
    if (inode.flags & KTFS_INODE_FLAG_DIR) return -EISDIR;       // directories are read with readdir

    // the read above may block: claim the node only now, when nothing else can
    // have opened this inode meanwhile (opens hold the global lock)
    memcpy(&node->inode, &inode, sizeof(struct ktfs_inode));
    node->inode_num = inode_num;
    node->refcnt = 1;
    *node_out = node;
    return 0;
}

/**
 * Drops an open handle's reference on its node. At the last reference the node is
 * freed, and an orphan (deleted while open, nlink 0) is freed on disk.
 *
 * @param node Node the handle held
 *
 * @note Call with ktfs_global_lock held. Side effects: May free the inode and its
 *       blocks, and flush the cache
 */
static void ktfs_node_put(struct ktfs_node *node) {
    if (node->refcnt <= 0) {
        kprintf("KTFS Warning: Node of inode %u released too often.\n", node->inode_num);
        return;
    }
    if (--node->refcnt > 0) return;

    // free the node first: ktfs_release_inode refuses an inode that is still open
    struct ktfs_inode inode;
    uint16_t inode_num = node->inode_num;
    memcpy(&inode, &node->inode, sizeof(struct ktfs_inode));
    node->inode_num = KTFS_RESERVED_INODE;

    if ((inode.flags & KTFS_INODE_FLAG_IN_USE) && inode.nlink == 0) {
        ktfs_release_inode(inode_num, &inode);
        cache_flush(ktfs_cache);
    }
}
