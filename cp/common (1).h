#ifndef COMMON_H
#define COMMON_H

#include <semaphore.h>
#include <stdatomic.h>
#include <stdint.h>

#include "util.h"

#define SHM_PATH     "/dev/shm/seabattle_shm"
#define SHM_MAGIC    0x5EAB0006u
#define MAX_CLIENTS  16
#define RING_SIZE    32
#define MSG_TEXT_LEN 1024
#define LOGIN_MAX    15

enum msg_type { MSG_TEXT = 0, MSG_OK, MSG_ERR, MSG_BYE };

typedef struct {
    uint32_t type;
    char     text[MSG_TEXT_LEN];
} msg_t;

typedef struct {
    _Atomic uint32_t head;
    _Atomic uint32_t tail;
    msg_t            msgs[RING_SIZE];
} ring_t;

typedef struct {
    atomic_int state;
    atomic_int pid;
    ring_t     c2s;
    ring_t     s2c;
} slot_t;

typedef struct {
    uint32_t   magic;
    atomic_int server_alive;
    atomic_int server_pid;
    sem_t      server_sem;
    slot_t     slots[MAX_CLIENTS];
} shm_t;

static inline int ring_push(ring_t *r, const msg_t *m)
{
    uint32_t h = atomic_load_explicit(&r->head, memory_order_relaxed);
    uint32_t t = atomic_load_explicit(&r->tail, memory_order_acquire);
    if (h - t >= RING_SIZE)
        return -1;
    mem_copy(&r->msgs[h % RING_SIZE], m, sizeof *m);
    atomic_store_explicit(&r->head, h + 1, memory_order_release);
    return 0;
}

static inline int ring_pop(ring_t *r, msg_t *m)
{
    uint32_t t = atomic_load_explicit(&r->tail, memory_order_relaxed);
    uint32_t h = atomic_load_explicit(&r->head, memory_order_acquire);
    if (h == t)
        return -1;
    mem_copy(m, &r->msgs[t % RING_SIZE], sizeof *m);
    atomic_store_explicit(&r->tail, t + 1, memory_order_release);
    return 0;
}

static inline void server_wake(shm_t *s)
{
    sem_post(&s->server_sem);
}

#endif
