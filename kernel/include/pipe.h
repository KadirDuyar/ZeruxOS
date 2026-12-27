/* =============================================================================
 * ZeruX OS — IPC Pipe (Boru Hattı) Header
 * File: kernel/include/pipe.h
 * =============================================================================
 */

#ifndef PIPE_H
#define PIPE_H

#include <stdint.h>
#include "vfs.h"
#include "wait.h"

#define PIPE_BUF_SIZE 4096

typedef struct {
    uint8_t buffer[PIPE_BUF_SIZE];
    uint32_t head;
    uint32_t tail;
    uint32_t size;
    vfs_node_t *read_node;
    vfs_node_t *write_node;
    wait_queue_head_t readers;      /* veri bekleyenler */
    wait_queue_head_t writers;      /* yer bekleyenler */
    volatile uint8_t read_closed;   /* Okuma ucu kapandı (broken pipe) */
    volatile uint8_t write_closed;  /* Yazma ucu kapandı (EOF) */
} pipe_t;

int32_t pipe_create(int32_t *fd_read, int32_t *fd_write);

#endif /* PIPE_H */
