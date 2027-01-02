/**
 * @file cache.c
 * @brief Block cache in front of the block device (64 blocks of 512 bytes)
 */

#include "cache.h"
#include "io.h"
#include "error.h"
#include "heap.h"
#include "console.h"
#include <stddef.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>

#include "cache.h"

/** @brief Write-back block cache in front of a block device, with LRU replacement */
struct cache {
    struct io* bkgio; ///< the backend io pointer that points to the blkio device
    int blk_locked[CACHE_BLOCKS]; ///< keep track of which blocks within the cache is being used by the driver
    int blk_dirty[CACHE_BLOCKS]; ///< keep track of which blocks have been written to and has not been updated to the disk
    void* cache_blk[CACHE_BLOCKS]; ///< stores the 512UL data that will be loaded in if there is a read miss
    unsigned long long blk_pos[CACHE_BLOCKS]; ///< stores the position of data stored in each cache block within the disk, used to check for misses and hits when called again
    int last_used_order[CACHE_BLOCKS]; ///< use order of each block: the highest value is replaced first

};

/**
 * @brief Create a cache object
 * 
 * @param bkgio: pointer to the vioblk device
 * @param cptr: the pointer to the pointer where the create cache is fed back to the user
 * @return int 0: if successful
 */
extern int create_cache(struct io * bkgio, struct cache ** cptr) {
    struct cache* new_cache = kmalloc(sizeof(struct cache)); // create the cache object

    if (bkgio == NULL) { // make sure the io pointer given is valid
        return -EINVAL;
    }
    new_cache->bkgio = bkgio; // attaches the io pinter given to the cache object

    for (int i = 0; i < CACHE_BLOCKS; i++) { // will loop through all 64 blocks of storage within the cache object
        new_cache->cache_blk[i] = (void*)kmalloc(CACHE_BLKSZ); // initialize the memory for the data storage
        memset(new_cache->cache_blk[i], 0, CACHE_BLKSZ); // sets all of the initial cache blocks to 0
        new_cache->blk_pos[i] = ULLONG_MAX; // sets the position of the block to an invalid position to keep track of unused blocks
        new_cache->blk_locked[i] = BLOCK_RELEASED; // sets all blocks to be currently not being used by user
        new_cache->blk_dirty[i] = CACHE_CLEAN; // sets all blocks to clean
        new_cache->last_used_order[i] = CACHE_LAST_BLOCK_POS - i; // sets the priority so that the first block will be loaded in first and the rest in order
    }

    *cptr = new_cache; // provides the pointer back to the user
    return 0; // return 0 if every thing went right
}   

/**
 * @brief: Reads a CACHE_BLKSZ sized block from the backing interface into the cache. pos is the position in the backing device. 
 *         pos must be aligned to a multiple of the block size of the backing interface. Makes a pointer to this block available 
 *         through pptr. Assume that CACHE_BLKSZ will always be equal to the block size of the backing interface. Any 
 *         replacement policy is permitted, as long as your design meets the above specifications. Return 0 if successful. 
 * 
 * @param cache: the cache object to interact with 
 * @param pos: position of the data driver is asking for within the io device
 * @param pptr: provides the pointer to the cache data block back to the user
 * @return int 0: if sucessful
 */
extern int cache_get_block(struct cache * cache, unsigned long long pos, void ** pptr) {
    if (cache == NULL) { // check if the cache object provided is invalid
        return -EINVAL;
    }

    int cache_blk_pos = -1; // used to track if the block already exists within the cache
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
        *pptr = cache->cache_blk[cache_blk_pos]; // will just return the block withint the cache
        cache->blk_locked[cache_blk_pos] = BLOCK_LOCKED; // will lock the specific block
    } else {
        int replace_pos; // used to find the position of block within the cache array to replace
        int found_replace_pos = 0; // boolean to keep track if the position has been found
        for (int block_priority_to_replace = CACHE_BLOCKS - 1; block_priority_to_replace >= 0; block_priority_to_replace--) {
            for (replace_pos = 0; replace_pos < CACHE_BLOCKS; replace_pos++) { // iterate to find the last used blk
                if(cache->last_used_order[replace_pos] == block_priority_to_replace && cache->blk_locked[replace_pos] == BLOCK_RELEASED) {  // will only replace if the block is not locked and has the highest possible priority to replace
                    if(cache->blk_dirty[replace_pos] == CACHE_DIRTY) {
                        cache_flush(cache); // flush the cache if the block to replace is dirty
                    }
                    found_replace_pos = 1;
                    break;
                }
            }
            if (found_replace_pos) {
                break;
            }
        }
        cache_blk_pos = replace_pos; // update the current block location
        int error = ioreadat(cache->bkgio, pos, cache->cache_blk[cache_blk_pos], (long)CACHE_BLKSZ); // read data into the block
        if (error < 0) {
            return -EINVAL; // throws error if error with read
        } else {
            cache->blk_pos[replace_pos] = pos; // stores the position of the data within the disk
            cache->blk_locked[replace_pos] = BLOCK_LOCKED; // lock the durrent block
            *pptr = cache->cache_blk[replace_pos]; // provides the pointer to the blk within cache to the user
        }
    }
    

    // move the last used order of all of the rest of the blks by one back, update the blk to not dirty
    for (int i = 0; i < CACHE_BLOCKS; i++) {
        if (cache->last_used_order[i] < 63 && cache->last_used_order[cache_blk_pos] > cache->last_used_order[i]) { // increment priority if previously had a lower priority than the blk being replaced
            cache->last_used_order[i] += 1;
        } 
    }
    cache->last_used_order[cache_blk_pos] = 0; // sets the replaced block to lowest priority
    return 0;
}

/**
 * @brief releases the cache block
 * 
 * @param cache cache object to interact with
 * @param pblk the position of the block to release
 * @param dirty if the block has been modified by the driver
 */
extern void cache_release_block(struct cache * cache, void * pblk, int dirty) {
    for (int i = 0; i < CACHE_BLOCKS; i++) {
        if (pblk == (void *)(cache->cache_blk[i])) { // finds the block based on the position given by the user
            cache->blk_locked[i] = BLOCK_RELEASED; // release the block
            cache->blk_dirty[i] = dirty; // sets the dirty status to the given status
            if (cache->blk_dirty[i] == CACHE_DIRTY) {  
                int error = iowriteat(cache->bkgio, cache->blk_pos[i], pblk, CACHE_BLKSZ); // will write to the disk if the block is dirty
                if (error < 0) {
                    return;
                }
                cache->blk_dirty[i] = CACHE_CLEAN;
            }
            return;
        }
    }
}

/**
 * @brief save all dirty blocks info into the disk
 * 
 * @param cache: the cache object to interact with
 * @return int 0: if successful
 */
extern int cache_flush(struct cache * cache) {
    for (int i = 0; i < CACHE_BLOCKS; i++) {
        if (cache->blk_dirty[i] == CACHE_DIRTY && cache->blk_locked[i] == BLOCK_RELEASED) { //  finds any dirty blocks
            int error  = iowriteat(cache->bkgio, cache->blk_pos[i], cache->cache_blk[i], CACHE_BLKSZ); // save them to the driver
            if (error < 0) {
                return error;
            }
        }
    }
    return 0;
}