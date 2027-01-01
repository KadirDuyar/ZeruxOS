/* =============================================================================
 * ZeruX OS — IPC Pipe (Boru Hattı) Implementation
 * File: kernel/fs/pipe.c
 * =============================================================================
 */

#include "pipe.h"
#include "kheap.h"
#include "task.h"
#include "scheduler.h"
#include "cpu.h"

static inline void pipe_copy(void *dst, const void *src, uintptr_t n) {
    __asm__ volatile ("rep movsb" : "+D"(dst), "+S"(src), "+c"(n) : : "memory");
}

/* Dairesel tampondan okuma işlemi */
static int32_t pipe_vfs_read_nl(struct vfs_node *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    (void)offset;
    if (!node || !node->device_data || !buffer || size == 0) return 0;
    
    pipe_t *pipe = (pipe_t*)node->device_data;
    
    /* Veri ya da EOF gelene kadar uyu; sonra eldekini parça parça kopyala */
    while (pipe->size == 0) {
        if (pipe->write_closed) return 0;                  /* EOF */
        if (node->nonblock) return -ZX_EAGAIN;
        if (wait_event_signal(&pipe->readers, WAIT_FOREVER) < 0) return -ZX_EINTR;
    }

    uint32_t n = size < pipe->size ? size : pipe->size;
    for (uint32_t done = 0; done < n; ) {
        uint32_t chunk = PIPE_BUF_SIZE - pipe->tail;
        if (chunk > n - done) chunk = n - done;
        pipe_copy(buffer + done, pipe->buffer + pipe->tail, chunk);
        pipe->tail = (pipe->tail + chunk) % PIPE_BUF_SIZE;
        done += chunk;
    }
    pipe->size -= n;
    wake_up_all(&pipe->writers);
    return (int32_t)n;
}

static int32_t pipe_vfs_read(struct vfs_node *node, uint32_t offset, uint32_t size, uint8_t *buffer) {
    uint32_t fl = irq_save();
    int32_t r = pipe_vfs_read_nl(node, offset, size, buffer);
    irq_restore(fl);
    return r;
}

/* Dairesel tampona yazma işlemi */
static int32_t pipe_vfs_write_nl(struct vfs_node *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    (void)offset;
    if (!node || !node->device_data || !buffer || size == 0) return 0;
    
    pipe_t *pipe = (pipe_t*)node->device_data;
    
    uint32_t bytes_written = 0;
    while (bytes_written < size) {
        /* Okuyucu uç kapandı: broken pipe (EPIPE) */
        if (pipe->read_closed) {
            return bytes_written > 0 ? (int32_t)bytes_written : -1;
        }
        uint32_t room = PIPE_BUF_SIZE - pipe->size;
        if (room == 0 && node->nonblock) return bytes_written > 0 ? (int32_t)bytes_written : -ZX_EAGAIN;
        if (room == 0) {
            if (wait_event_signal(&pipe->writers, WAIT_FOREVER) < 0) return bytes_written > 0 ? (int32_t)bytes_written : -ZX_EINTR;
            continue;
        }

        uint32_t chunk = PIPE_BUF_SIZE - pipe->head;
        if (chunk > room) chunk = room;
        if (chunk > size - bytes_written) chunk = size - bytes_written;
        pipe_copy(pipe->buffer + pipe->head, buffer + bytes_written, chunk);
        pipe->head = (pipe->head + chunk) % PIPE_BUF_SIZE;
        pipe->size += chunk;
        bytes_written += chunk;
        wake_up_all(&pipe->readers);
    }
    return bytes_written;
}

static int32_t pipe_vfs_write(struct vfs_node *node, uint32_t offset, uint32_t size, const uint8_t *buffer) {
    uint32_t fl = irq_save();
    int32_t r = pipe_vfs_write_nl(node, offset, size, buffer);
    irq_restore(fl);
    return r;
}

static void pipe_vfs_close(struct vfs_node *node) {
    if (!node || !node->device_data) return;

    pipe_t *pipe = (pipe_t*)node->device_data;

    if (node == pipe->read_node) {
        pipe->read_closed = 1;
    } else if (node == pipe->write_node) {
        pipe->write_closed = 1;
    }
    node->device_data = NULL;
    wake_up_all(&pipe->readers);      /* karşı uç EOF / EPIPE görsün */
    wake_up_all(&pipe->writers);

    /* Her iki uç da kapandığında pipe ve node'ları serbest bırak.
     * Not: vfs_close() bu callback'ten sonra node'a dokunmuyor. */
    if (pipe->read_closed && pipe->write_closed) {
        vfs_node_t *r = pipe->read_node;
        vfs_node_t *w = pipe->write_node;
        pipe->read_node = NULL;
        pipe->write_node = NULL;
        if (r) kfree(r);
        if (w) kfree(w);
        kfree(pipe);
    }
}

/* poll(): okuma ucu veri varsa veya yazar kapandıysa (EOF) hazır;
 * yazma ucu tamponda yer varsa hazır, okuyucu kapandıysa HUP. */
#include "poll.h"
#define PIPE_ATOMIC 256   /* POLLOUT: bu kadar bayt beklemeden yazılabilir (POSIX PIPE_BUF) */
static int pipe_vfs_poll(struct vfs_node *node, short events) {
    if (!node || !node->device_data) return POLLNVAL;
    pipe_t *pipe = (pipe_t*)node->device_data;
    int re = 0;
    if (node == pipe->read_node) {
        if (pipe->size > 0) re |= POLLIN;
        if (pipe->write_closed) re |= POLLHUP | POLLIN;
    } else {
        if (pipe->read_closed) re |= POLLHUP | POLLERR;
        else if (PIPE_BUF_SIZE - pipe->size >= PIPE_ATOMIC) re |= POLLOUT;
    }
    return re & (events | POLLHUP | POLLERR);
}

static uint32_t pipe_vfs_pulse(struct vfs_node *node, short events) {
    const pipe_t *pipe = (const pipe_t *)node->device_data;
    return !pipe ? 0 : events & POLLIN ? pipe->readers.seq : pipe->writers.seq;
}

static vfs_node_ops_t pipe_ops = {
    .pulse = pipe_vfs_pulse,
    .read = pipe_vfs_read,
    .write = pipe_vfs_write,
    .open = NULL,
    .close = pipe_vfs_close,
    .readdir = NULL,
    .finddir = NULL,
    .poll = pipe_vfs_poll
};

/* public API: Pipe yaratır ve iki Kernel FD döndürür */
int32_t pipe_create(int32_t *fd_read, int32_t *fd_write) {
    pipe_t *pipe = (pipe_t*)kzalloc(sizeof(pipe_t));
    if (!pipe) return -1;
    
    vfs_node_t *r_node = (vfs_node_t*)kzalloc(sizeof(vfs_node_t));
    vfs_node_t *w_node = (vfs_node_t*)kzalloc(sizeof(vfs_node_t));
    
    if (!r_node || !w_node) {
        if (pipe) kfree(pipe);
        if (r_node) kfree(r_node);
        if (w_node) kfree(w_node);
        return -1;
    }
    
    /* Read Node */
    r_node->flags = VFS_PIPE;
    r_node->ops = &pipe_ops;
    r_node->device_data = pipe;
    pipe->read_node = r_node;
    
    /* Write Node */
    w_node->flags = VFS_PIPE;
    static uint32_t count;
    r_node->inode = w_node->inode = __atomic_add_fetch(&count, 1, __ATOMIC_RELAXED);      /* iki ayrı boru "aynı dosya" sanılmasın */
    w_node->ops = &pipe_ops;
    w_node->device_data = pipe;
    pipe->write_node = w_node;
    
    /* Kernel FD Tahsisi */
    int r_fd = vfs_alloc_fd(r_node, ZX_O_RDONLY);
    int w_fd = vfs_alloc_fd(w_node, ZX_O_WRONLY);
    
    if (r_fd < 0 || w_fd < 0) {
        /* Cleanup on failure: close callback'i atlamak için ops'u temizle */
        r_node->ops = NULL;
        w_node->ops = NULL;
        if (r_fd >= 0) vfs_close(r_fd);
        if (w_fd >= 0) vfs_close(w_fd);
        kfree(r_node);
        kfree(w_node);
        kfree(pipe);
        return -1;
    }
    
    *fd_read = r_fd;
    *fd_write = w_fd;
    return 0;
}
