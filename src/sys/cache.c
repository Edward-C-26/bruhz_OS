#include "cache.h"
#include "io.h"
#include "error.h"
#include "heap.h"
#include "console.h"

struct cache {
    struct io* backing_io; // store backing device
};


// dummy cache functions

int create_cache(struct io * bkgio, struct cache ** cptr) {
    if (!bkgio || !cptr) {
        return -EINVAL;
    }

    struct cache *dummy_cache = kmalloc(sizeof(struct cache));
    if (!dummy_cache) {
        return -ENOMEM;
    }
    dummy_cache->backing_io = ioaddref(bkgio);
    *cptr = dummy_cache;
    return 0;
}

int cache_get_block(struct cache * cache, unsigned long long pos, void ** pptr) {
    if (!cache || !pptr) {
        return -EINVAL;
    }

    void *temp_block = kmalloc(CACHE_BLKSZ);
    if (!temp_block) {
        return -ENOMEM;
    }

    long bytes_read = ioreadat(cache->backing_io, pos, temp_block, CACHE_BLKSZ);

    if (bytes_read < 0) {
        kfree(temp_block);
        kprintf("Cache: DUMMY backing read failed (%ld).\n", bytes_read);
        return (int)bytes_read;
    }
    if (bytes_read != CACHE_BLKSZ) {
        kprintf("Cache: DUMMY warning: partial read (%ld bytes) from backing device.\n", bytes_read);
    }

    *pptr = temp_block;
    return 0;
}

void cache_release_block(struct cache * cache, void * pblk, int dirty) {
     if (!cache || !pblk) {
        return;
    }
    kprintf("Cache: DUMMY cache_release_block (dirty=%d).\n", dirty);

    if (dirty) {
        kprintf("Cache: DUMMY WARNING - dirty block release ignored!\n");
    }

    kfree(pblk);
}

int cache_flush(struct cache * cache) {
    if (!cache) {
         return -EINVAL;
    }
    kprintf("Cache: DUMMY cache_flush called.\n");
    return 0;
}