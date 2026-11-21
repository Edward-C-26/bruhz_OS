/**
 * @file io.c
 * @brief Unified I/O object
 */
//
// Copyright (c) 2024-2025 University of Illinois
// SPDX-License-identifier: NCSA
//

#include "io.h"
#include "ioimpl.h"
#include "assert.h"
#include "string.h"
#include "heap.h"
#include "error.h"
#include "thread.h"
#include "memory.h"

#include <stddef.h>
#include <limits.h>
// INTERNAL TYPE DEFINITIONS
//

struct memio {
    struct io io; // I/O struct of memory I/O
    void * buf; // Block of memory
    size_t size; // Size of memory block
};

// #define PIPE_BUFSZ PAGE_SIZE

struct seekio {
    struct io io; // I/O struct of seek I/O
    struct io * bkgio; // Backing I/O supporting _readat_ and _writeat_
    unsigned long long pos; // Current position within backing endpoint
    unsigned long long end; // End position in backing endpoint
    int blksz; // Block size of backing endpoint
};

//MP 3.3: Define struct for a pipe
struct ringbuf {
    unsigned int hpos; // head of queue (from where elements are removed)
    unsigned int tpos; // tail of queue (where elements are inserted)
    char * data;   //Ring buffer used for pipe has pointer to allocated page
};

struct pipe{
    struct io wio;
    struct io rio;
    struct ringbuf pipe_buf;
    struct condition buf_full;
    struct condition buf_empty; 
    int reader_open;
    int writer_open;
};


// INTERNAL FUNCTION DEFINITIONS
//

static int memio_cntl(struct io * io, int cmd, void * arg);

static long memio_readat (
    struct io * io, unsigned long long pos, void * buf, long bufsz);

static long memio_writeat (
    struct io * io, unsigned long long pos, const void * buf, long len);

static void seekio_close(struct io * io);

static int seekio_cntl(struct io * io, int cmd, void * arg);

static long seekio_read(struct io * io, void * buf, long bufsz);

static long seekio_write(struct io * io, const void * buf, long len);

static long seekio_readat (
    struct io * io, unsigned long long pos, void * buf, long bufsz);

static long seekio_writeat (
    struct io * io, unsigned long long pos, const void * buf, long len);

static void rbuf_init(struct ringbuf * rbuf);
static int rbuf_empty(const struct ringbuf * rbuf);
static int rbuf_full(const struct ringbuf * rbuf);
static void rbuf_putc(struct ringbuf * rbuf, char c);
static char rbuf_getc(struct ringbuf * rbuf);

static long wio_write(struct io * io, const void * buf, long len);
static void wio_close(struct io * io);
static long rio_read(struct io * io, void * buf, long bufsz);
static void rio_close(struct io * io);
static void pipe_close(struct pipe * pipe_ptr);
 


// INTERNAL GLOBAL CONSTANTS
static const struct iointf seekio_iointf = {
    .close = &seekio_close,
    .cntl = &seekio_cntl,
    .read = &seekio_read,
    .write = &seekio_write,
    .readat = &seekio_readat,
    .writeat = &seekio_writeat
};
static const struct iointf memio_iointf = {
    .close = NULL,
    .cntl = &memio_cntl,
    .read = NULL,
    .write = NULL,
    .readat = &memio_readat,
    .writeat = &memio_writeat
};

// EXPORTED FUNCTION DEFINITIONS
//

struct io * ioinit0(struct io * io, const struct iointf * intf) {
    assert (io != NULL);
    assert (intf != NULL);
    io->intf = intf;
    io->refcnt = 0;
    return io;
}

struct io * ioinit1(struct io * io, const struct iointf * intf) {
    assert (io != NULL);
    io->intf = intf;
    io->refcnt = 1;
    return io;
}

unsigned long iorefcnt(const struct io * io) {
    assert (io != NULL);
    return io->refcnt;
}

struct io * ioaddref(struct io * io) {
    assert (io != NULL);
    io->refcnt += 1;
    return io;
}

void ioclose(struct io * io) {
    assert (io != NULL);
    assert (io->intf != NULL);
    
    assert (io->refcnt != 0);
    io->refcnt -= 1;

    if (io->refcnt == 0 && io->intf->close != NULL)
        io->intf->close(io);
}

long ioread(struct io * io, void * buf, long bufsz) {
    assert (io != NULL);
    assert (io->intf != NULL);

    if (io->intf->read == NULL)
        return -ENOTSUP;
    
    if (bufsz < 0)
        return -EINVAL;
    
    return io->intf->read(io, buf, bufsz);
}

long iofill(struct io * io, void * buf, long bufsz) {
	long bufpos = 0; // position in buffer for next read
    long nread; // result of last read

    assert (io != NULL);
    assert (io->intf != NULL);

    if (io->intf->read == NULL)
        return -ENOTSUP;

    if (bufsz < 0)
        return -EINVAL;

    while (bufpos < bufsz) {
        nread = io->intf->read(io, buf+bufpos, bufsz-bufpos);
        
        if (nread <= 0)
            return (nread < 0) ? nread : bufpos;
        
        bufpos += nread;
    }

    return bufpos;
}

long iowrite(struct io * io, const void * buf, long len) {
	long bufpos = 0; // position in buffer for next write
    long n; // result of last write

    assert (io != NULL);
    assert (io->intf != NULL);
    
    if (io->intf->write == NULL)
        return -ENOTSUP;

    if (len < 0)
        return -EINVAL;
    
    do {
        n = io->intf->write(io, buf+bufpos, len-bufpos);

        if (n <= 0)
            return (n < 0) ? n : bufpos;

        bufpos += n;
    } while (bufpos < len);

    return bufpos;
}

long ioreadat (
    struct io * io, unsigned long long pos, void * buf, long bufsz)
{
    assert (io != NULL);
    assert (io->intf != NULL);
    
    if (io->intf->readat == NULL)
        return -ENOTSUP;
    
    if (bufsz < 0)
        return -EINVAL;
    
    return io->intf->readat(io, pos, buf, bufsz);
}

long iowriteat (
    struct io * io, unsigned long long pos, const void * buf, long len)
{
    assert (io != NULL);
    assert (io->intf != NULL);
    
    if (io->intf->writeat == NULL)
        return -ENOTSUP;
    
    if (len < 0)
        return -EINVAL;
    
    return io->intf->writeat(io, pos, buf, len);
}

int ioctl(struct io * io, int cmd, void * arg) {
    assert (io != NULL);
    assert (io->intf != NULL);

	if (io->intf->cntl != NULL)
        return io->intf->cntl(io, cmd, arg);
    else if (cmd == IOCTL_GETBLKSZ)
        return 1; // default block size
    else
        return -ENOTSUP;
}

int ioblksz(struct io * io) {
    return ioctl(io, IOCTL_GETBLKSZ, NULL);
}

int ioseek(struct io * io, unsigned long long pos) {
    return ioctl(io, IOCTL_SETPOS, &pos);
}

struct io * create_memory_io(void * buf, size_t size) {
    // FIX ME
    struct memio * mio;
    // io
    mio = kmalloc(sizeof(struct memio));
    // buf*
    mio->buf = buf;
    // size
    mio->size = size;
    return ioinit1(&mio->io, &memio_iointf);
}

struct io * create_seekable_io(struct io * io) {
    struct seekio * sio;
    unsigned long end;
    int result;
    int blksz;
    
    blksz = ioblksz(io);
    assert (0 < blksz);
    
    // block size must be power of two
    assert ((blksz & (blksz - 1)) == 0);

    result = ioctl(io, IOCTL_GETEND, &end);
    assert (result == 0);
    
    sio = kcalloc(1, sizeof(struct seekio));

    sio->pos = 0;
    sio->end = end;
    sio->blksz = blksz;
    sio->bkgio = ioaddref(io);

    return ioinit1(&sio->io, &seekio_iointf);

};

void create_pipe(struct io ** wioptr, struct io ** rioptr);

// INTERNAL FUNCTION DEFINITIONS
//

long memio_readat (
    struct io * io,
    unsigned long long pos,
    void * buf, long bufsz)
{
    // FIX ME
    struct memio * const mio = (void*)io - offsetof(struct memio, io);

    // don't read beyond end of memory
    if (pos >= mio->size) {
        return 0;
    }

    // adjust buffer size if it exceeds the memory
    if (pos + bufsz > mio->size) {
        bufsz = mio->size - pos;
    }
    
    memcpy(buf, (char *)mio->buf + pos, bufsz);

    return bufsz;
}

long memio_writeat (
    struct io * io,
    unsigned long long pos,
    const void * buf, long len)
{
    // FIX ME
    struct memio * const mio = (void*)io - offsetof(struct memio, io);

    // don't write if beyond memory size
    if (pos >= mio->size) {
        return 0;
    }

    // adjust length if it exceeds the memory size
    if (pos + len > mio->size) {
        len = mio->size - pos;
    }

    memcpy((char *)mio->buf + pos, buf, len);
    return len;
}

int memio_cntl(struct io * io, int cmd, void * arg) {
    // FIX ME
    struct memio * const mio = (void*)io - offsetof(struct memio, io);
    unsigned long long * ullarg = arg;

    switch(cmd) {
        case IOCTL_GETEND:
            if(ullarg) {        // check if arg is NULL so there is somewhere to put the size
                *ullarg = mio->size;
                return 0;       
            }
            return -EINVAL;
        case IOCTL_SETEND:
            if(ullarg && *ullarg <= mio->size){ //Check if ularg pointer exists and new end is less than mem size
                mio->size = *ullarg;
                return 0;
            }
            return -EINVAL;
        case IOCTL_GETBLKSZ:
            return 1;           // block size is 1 byte
        default:
            return -ENOTSUP;    // inproper command
    }
}

void seekio_close(struct io * io) {
    struct seekio * const sio = (void*)io - offsetof(struct seekio, io);
    ioclose(sio->bkgio);
    kfree(sio);
}

int seekio_cntl(struct io * io, int cmd, void * arg) {
    struct seekio * const sio = (void*)io - offsetof(struct seekio, io);
    unsigned long long * ullarg = arg;
    int result;

    switch (cmd) {
    case IOCTL_GETBLKSZ:
        return sio->blksz;
    case IOCTL_GETPOS:
        *ullarg = sio->pos;
        return 0;
    case IOCTL_SETPOS:
        // New position must be multiple of block size
        if ((*ullarg & (sio->blksz - 1)) != 0)
            return -EINVAL;
        
        // New position must not be past end
        if (*ullarg > sio->end)
            return -EINVAL;
        
        sio->pos = *ullarg;
        return 0;
    case IOCTL_GETEND:
        *ullarg = sio->end;
        return 0;
    case IOCTL_SETEND:
        // Call backing endpoint ioctl and save result
        result = ioctl(sio->bkgio, IOCTL_SETEND, ullarg);
        if (result == 0)
            sio->end = *ullarg;
        return result;
    default:
        return ioctl(sio->bkgio, cmd, arg);
    }
}

long seekio_read(struct io * io, void * buf, long bufsz) {
    struct seekio * const sio = (void*)io - offsetof(struct seekio, io);
    unsigned long long const pos = sio->pos;
    unsigned long long const end = sio->end;
    long rcnt;

    // Cannot read past end
    if (end - pos < bufsz)
        bufsz = end - pos;

    if (bufsz == 0)
        return 0;
        
    // Request must be for at least blksz bytes if not zero
    if (bufsz < sio->blksz)
        return -EINVAL;

    // Truncate buffer size to multiple of blksz
    bufsz &= ~(sio->blksz - 1);

    rcnt = ioreadat(sio->bkgio, pos, buf, bufsz);
    sio->pos = pos + ((rcnt < 0) ? 0 : rcnt);
    return rcnt;
}


long seekio_write(struct io * io, const void * buf, long len) {
    struct seekio * const sio = (void*)io - offsetof(struct seekio, io);
    unsigned long long const pos = sio->pos;
    unsigned long long end = sio->end;
    int result;
    long wcnt;

    if (len == 0)
        return 0;
    
    // Request must be for at least blksz bytes
    if (len < sio->blksz)
        return -EINVAL;
    
    // Truncate length to multiple of blksz
    len &= ~(sio->blksz - 1);

    // Check if write is past end. If it is, we need to change end position.

    if (end - pos < len) {
        if (ULLONG_MAX - pos < len)
            return -EINVAL;
        
        end = pos + len;

        result = ioctl(sio->bkgio, IOCTL_SETEND, &end);
        
        if (result != 0)
            return result;
        
        sio->end = end;
    }

    wcnt = iowriteat(sio->bkgio, sio->pos, buf, len);
    sio->pos = pos + ((wcnt < 0) ? 0 : wcnt);
    return wcnt;
}

long seekio_readat (
    struct io * io, unsigned long long pos, void * buf, long bufsz)
{
    struct seekio * const sio = (void*)io - offsetof(struct seekio, io);
    return ioreadat(sio->bkgio, pos, buf, bufsz);
}

long seekio_writeat (
    struct io * io, unsigned long long pos, const void * buf, long len)
{
    struct seekio * const sio = (void*)io - offsetof(struct seekio, io);
    return iowriteat(sio->bkgio, pos, buf, len);
}

//MP 3.3 create_pipe()

void create_pipe(struct io ** wioptr, struct io ** rioptr){
    //Check for NULL ptr
    if(wioptr == NULL || rioptr == NULL){
        kprintf("create_pipe(): Error NULL pointer input");
        return;
    }
    //Allocate memory for the pipe struct
    struct pipe *pipe_ptr = kmalloc(sizeof(struct pipe));

    //Set up ring buffer for the pipe
    void * pipe_page = alloc_phys_page();
    pipe_ptr->pipe_buf.data = (char *) pipe_page;
    rbuf_init(&pipe_ptr->pipe_buf);

    //Set up condition variables for the pipe
    condition_init(&pipe_ptr->buf_empty, "pipe_buf_empty");
    condition_init(&pipe_ptr->buf_full, "pipe_buf_full");

    //Open write io ptr and read io ptr and store them in the function args
    static struct iointf wio_iointf = {
        .close = &wio_close,
        .cntl = NULL,
        .read = NULL,
        .write = &wio_write,
        .readat = NULL,
        .writeat = NULL
    };
    ioinit0(&pipe_ptr->wio, &wio_iointf);
    *wioptr = ioaddref(&(pipe_ptr->wio));

    static struct iointf rio_iointf = {
        .close = &rio_close,
        .cntl = NULL,
        .read = &rio_read,
        .write = NULL,
        .readat = NULL,
        .writeat = NULL
    };
    ioinit0(&pipe_ptr->rio, &rio_iointf);
    *rioptr = ioaddref(&(pipe_ptr->rio));
    
    //Indicate that pipe_ptr has reader io ptr and writer io ptr open
    pipe_ptr->reader_open = 1;
    pipe_ptr->writer_open = 1;
    
    //Pipe struct has been allocated and initialized, return NULL
    return;
}


//Called by wio io ptr to write to the pipe ring buffer
long wio_write(struct io * io, const void * buf, long len){
    //If the buffer has nothing to write, return
    if(len < 1){
        return 0;
    }

    //If buffer or io is NULL return error
    if(buf == NULL || io == NULL){
        kprintf("wio_write(): Error NULL pointer input");
        return -EINVAL;
    }

    //Get the pipe pointer from the io pointer using the io pointer
    struct pipe * const pipe_ptr = (void*)io - offsetof(struct pipe, wio);

  //Write len characters to pipe_buf, if pipe_buf is full then condition wait
  for(long i = 0; i < len; i++){
    //Check if the reader still exists, if not return -EPIPE
    if(!pipe_ptr->reader_open){
        return -EPIPE;
    }
    //Contion wait for pipe_buf to not be full
    while(rbuf_full(&pipe_ptr->pipe_buf)){
      condition_wait(&pipe_ptr->buf_full);
    }

    //Put a character from buf pointer into pipe_buf, broadcast that pipe_buf no longer empty
    rbuf_putc(&pipe_ptr->pipe_buf, ((char *)buf)[i]);
    condition_broadcast(&pipe_ptr->buf_empty);

  }
  
  //Return number of bytes written
  return len; 
}

//Called to close the writeable io endpoint
void wio_close(struct io * io){
    //Check for NULL ptr
    if(io == NULL){
        kprintf("wio_close(): Error NULL pointer input");
        return;
    }
    //If there are multiple instances of io enpoint, decrement refcnt and return
    if(io->refcnt > 0){
        io->refcnt -= 1;
        return;
    }

    //Assert that there are no more io endpoints open
    assert(io->refcnt == 0);
    
    //Get the pipe pointer from the io pointer using the io pointer
    struct pipe * const pipe_ptr = (void*)io - offsetof(struct pipe, wio);

    //Indicate that writable io endpoint was closed, free the pipe struct if reader freed
    pipe_ptr->writer_open = 0;
    if(!pipe_ptr->reader_open){
        pipe_close(pipe_ptr);
    }
    return;

}

long rio_read(struct io * io, void * buf, long bufsz){
    //If the buffer has nothing to write, return
    if(bufsz < 1){
        return 0;
    }

    //If buffer or io is NULL return error
    if(buf == NULL || io == NULL){
        kprintf("rio_read(): Error NULL pointer input");
        return -EINVAL;
    }

    //Get the pipe pointer from the io pointer using the io pointer
    struct pipe * const pipe_ptr = (void*)io - offsetof(struct pipe, wio);

  //Read bufsz characters from write buf, if write_buf is empty then condition wait
  for(long i = 0; i < bufsz; i++){
    //Check if the writer still exists, if not return EOF
    if(!pipe_ptr->writer_open){
        return -1;  //-1 is equivalent to EOF
    }
    //Contion wait for pipe_buf to not be empty
    while(rbuf_empty(&pipe_ptr->pipe_buf)){
      condition_wait(&pipe_ptr->buf_empty);
    }

    //Read a character from pipe_buf, broadcast that pipe_buf no longer full
    ((char *)buf)[i] = rbuf_getc(&pipe_ptr->pipe_buf);
    condition_broadcast(&pipe_ptr->buf_full);

  }
  
  //Return number of bytes written
  return bufsz; 
}

void rio_close(struct io * io){
    //Check for NULL ptr
    if(io == NULL){
        kprintf("rio_close(): Error NULL pointer input");
        return;
    }
    //If there are multiple instances of io enpoint, decrement refcnt and return
    if(io->refcnt > 0){
        io->refcnt -= 1;
        return;
    }

    //Assert that there are no more io endpoints open
    assert(io->refcnt == 0);
    
    //Get the pipe pointer from the io pointer using the io pointer
    struct pipe * const pipe_ptr = (void*)io - offsetof(struct pipe, rio);

    //Indicate that readable io endpoint was closed, free the pipe struct if writer freed
    pipe_ptr->reader_open = 0;
    if(!pipe_ptr->writer_open){
        pipe_close(pipe_ptr);
    }
    return;
}

void pipe_close(struct pipe * pipe_ptr){
    //Ensure that pipe_ptr is not NULL
    if(pipe_ptr == NULL){
        kprintf("pipe_close(): Error NULL pointer input");
        return;
    }

    //Free the ring buffer page and then the pipe struct
    free_phys_page((void*)pipe_ptr->pipe_buf.data);
    kfree(pipe_ptr);

    return;
}


//Copied and modified ring buffer functions from uart.c
void rbuf_init(struct ringbuf * rbuf) {
    rbuf->hpos = 0;
    rbuf->tpos = 0;
}

int rbuf_empty(const struct ringbuf * rbuf) {
    return (rbuf->hpos == rbuf->tpos);
}

int rbuf_full(const struct ringbuf * rbuf) {
    return ((uint16_t)(rbuf->tpos - rbuf->hpos) == PAGE_SIZE);
}

void rbuf_putc(struct ringbuf * rbuf, char c) {
    uint_fast16_t tpos;

    tpos = rbuf->tpos;
    rbuf->data[tpos % PAGE_SIZE] = c;
    asm volatile ("" ::: "memory");
    rbuf->tpos = tpos + 1;
}

char rbuf_getc(struct ringbuf * rbuf) {
    uint_fast16_t hpos;
    char c;

    hpos = rbuf->hpos;
    c = rbuf->data[hpos % PAGE_SIZE];
    asm volatile ("" ::: "memory");
    rbuf->hpos = hpos + 1;
    return c;
}
