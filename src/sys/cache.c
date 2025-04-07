#include "cache.h"
#include "io.h"
#include "error.h"
#include "heap.h"
#include "console.h"
#include "vioblk.c"
#include <stddef.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>

#include "cache.h"

struct cache {
    struct io* bkgio;
    int blk_locked[CACHE_BLOCKS];
    int blk_dirty[CACHE_BLOCKS];
    void* cache_blk[CACHE_BLOCKS]; //
    unsigned long long blk_pos[CACHE_BLOCKS];
    int last_used_order[CACHE_BLOCKS];

};

// Creates / initializes a cache with the passed backing interface (bkgio) and makes it available through cptr. Return 0 if successful.
// Parameters
//  bkgio   The backing I/O endpoint.
//  cptr        Pointer to created cache (output parameter).
// Returns: 0 on success, or a negative error code. Creates / initializes a cache with the passed backing interface (bkgio) and makes it available through cptr.z
extern int create_cache(struct io * bkgio, struct cache ** cptr) {
    struct cache* new_cache = kmalloc(sizeof(struct cache));

    if (bkgio == NULL) {
        return -EINVAL;
    }
    new_cache->bkgio = bkgio;

    for (int i = 0; i < CACHE_BLOCKS; i++) {
        new_cache->cache_blk[i] = (void*)kmalloc(CACHE_BLKSZ);
        memset(new_cache->cache_blk[i], 0, CACHE_BLKSZ);
        new_cache->blk_pos[i] = ULLONG_MAX;
        new_cache->blk_locked[i] = BLOCK_RELEASED;
        new_cache->blk_dirty[i] = CACHE_CLEAN;
        new_cache->last_used_order[i] = CACHE_BLOCKS - 1;
    }

    *cptr = new_cache;
    return 0;
}   

//currently we are flushing when releasing the cache blk
extern int cache_get_block(struct cache * cache, unsigned long long pos, void ** pptr) {
    if (cache == NULL) {
        return -EINVAL;
    }

    int cache_blk_pos = -1;
    for (int i = 0; i < CACHE_BLOCKS; i++) {
        if (pos == cache->blk_pos[i]) {
            cache_blk_pos = i;
            if (cache->blk_locked[i] == BLOCK_LOCKED) {
                return -EINVAL;
            }
            break;
        }
    }

    if (cache_blk_pos != -1) { // if the blk already exists withint the cache
        *pptr = cache->cache_blk[cache_blk_pos];
        cache->blk_locked[cache_blk_pos] = BLOCK_LOCKED;
    } else {
        int i;
        int found_replace_pos = 0;
        for (int block_priority_to_replace = CACHE_BLOCKS - 1; block_priority_to_replace >= 0; block_priority_to_replace--) {
            for (i = 0; i < CACHE_BLOCKS; i++) { // iterate to find the last used blk
                if(cache->last_used_order[i] == block_priority_to_replace && cache->blk_locked[i] == BLOCK_RELEASED) { 
                    found_replace_pos = 1;
                    break;
                }
            }
            if (found_replace_pos) {
                break;
            }
        }
        cache_blk_pos = i;
        int error = ioreadat(cache->bkgio, pos, cache->cache_blk[cache_blk_pos], (long)CACHE_BLKSZ);
        // void* test_buffer = (void*)kmalloc(CACHE_BLKSZ);
        // ioreadat(cache->bkgio, pos, test_buffer, (long)CACHE_BLKSZ);
        if (error < 0) {
            return -EINVAL;
        } else {
            cache->blk_pos[i] = pos;
            cache->blk_locked[i] = BLOCK_LOCKED;
            // cache->last_used_order[i] = 0;
            cache->blk_dirty[i] = CACHE_CLEAN;
            *pptr = cache->cache_blk[i];
        }
    }
    

    // move the last used order of all of the rest of the blks by one back, update the blk to not dirty
    for (int i = 0; i < CACHE_BLOCKS; i++) {
        if (cache->last_used_order[i] < 63 && cache_blk_pos > i) {
            cache->last_used_order[i] += 1;
        } else if (cache->last_used_order[i] < 63 && cache_blk_pos < i) {
            cache->last_used_order[i] -= 1;
        }
    }
    cache->last_used_order[cache_blk_pos] = 0;
    return 0;
}

extern void cache_release_block(struct cache * cache, void * pblk, int dirty) {
    for (int i = 0; i < CACHE_BLOCKS; i++) {
        if (pblk == (void *)(cache->cache_blk[i])) {
            cache->blk_locked[i] = BLOCK_RELEASED;
            cache->blk_dirty[i] = dirty;
            if (cache->blk_dirty[i] == CACHE_DIRTY) { 
                int error = iowriteat(cache->bkgio, cache->blk_pos[i], pblk, CACHE_BLKSZ);
                if (error < 0) {
                    return;
                }
                cache->blk_dirty[i] = CACHE_CLEAN;
            }
            return;
        }
    }
}

extern int cache_flush(struct cache * cache) {
    for (int i = 0; i < CACHE_BLOCKS; i++) {
        if (cache->blk_dirty[i] == CACHE_DIRTY) {
            int error  = iowriteat(cache->bkgio, cache->blk_pos[i], cache->cache_blk[i], CACHE_BLKSZ);
            if (error < 0) {
                return error;
            }
        }
    }
    return 0;
}