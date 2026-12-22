/* uring.c — hand-rolled io_uring: setup, SQE fill, submit, reap.
 *
 * we speak to the kernel with raw syscalls (425 setup / 426 enter on
 * aarch64) and mmap the shared rings ourselves — liburing does the
 * same thing with more error checking and a license header.
 *
 * staging: the VM gives us a pointer into its memory and we cant have
 * the kernel reading stale shit, so every submission gets its own
 * malloc'd [iovec][bytes] block. the block's address rides along as
 * user_data and gets freed the moment the completion comes home.
 */
#include "uring.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef __NR_io_uring_setup
#define __NR_io_uring_setup 425
#endif
#ifndef __NR_io_uring_enter
#define __NR_io_uring_enter 426
#endif

#define NAN_URING_ENTRIES 64
#define NAN_SQ_RING_OFF   0
#define NAN_CQ_RING_OFF   0x8000000
#define NAN_SQES_OFF      0x10000000

/* io_uring_sqe — the 64-byte submission queue entry */
struct nan_sqe {
    u8  opcode;        /* 2 = WRITEV */
    u8  flags;
    nan_u16 ioprio;
    i32 fd;
    u64 off;
    u64 addr;          /* pointer to the iovec */
    u32 len;           /* iovec count */
    u32 rw_flags;
    u64 user_data;     /* our staging block ptr */
    u8  pad[64 - 40];
};

/* io_uring_params — big enough, zeroed, kernel fills what it likes */
struct nan_uring_params {
    u32 sq_entries, cq_entries, flags, features, wq_fd, resv[3];
    struct { u32 head, tail, ring_mask, ring_entries, flags, dropped,
             array, resv1, resv2; u64 resv3; } sq_off;   /* @32  */
    struct { u32 head, tail, ring_mask, ring_entries, flags, dropped,
             cqes,   resv1, resv2; u64 resv3; } cq_off;  /* @80  */
    u8 tail_end[128];
};

static int uring_fd = -1;
static int uring_ok = 0;
static u8 *sq_ring, *sqes_ring, *cq_ring;
static u32 sq_tail, cq_head;      /* our side of the rings */
static i64 pending = 0;

static u32 rd32(u8 *base, u32 off) { u32 v; memcpy(&v, base + off, 4); return v; }
static void wr32(u8 *base, u32 off, u32 v) { memcpy(base + off, &v, 4); }

/* android's seccomp filter doesnt just say no to io_uring — it
 * SIGSYS-kills the whole process. so we probe politely first: on
 * android we stay off unless NAN_ALLOW_URING=1, and on any kernel
 * new enough to have the sysctl we respect it too */
static int uring_permitted(void)
{
#ifdef __ANDROID__
    if (!getenv("NAN_ALLOW_URING")) return 0;
#endif
    FILE *f = fopen("/proc/sys/kernel/io_uring_disabled", "r");
    if (f) {
        int v = 0;
        if (fscanf(f, "%d", &v) == 1 && v != 0) { fclose(f); return 0; }
        fclose(f);
    }
    return 1;
}

int uring_init(void)
{
    if (!uring_permitted()) { uring_ok = 0; return -1; }
    struct nan_uring_params pr;
    memset(&pr, 0, sizeof(pr));
    pr.sq_entries = NAN_URING_ENTRIES;
    pr.cq_entries = NAN_URING_ENTRIES;

    uring_fd = (int)syscall(__NR_io_uring_setup, NAN_URING_ENTRIES, &pr);
    if (uring_fd < 0) { uring_ok = 0; return -1; }   /* android seccomp, old kernel, whatever */

    size_t sq_sz = (size_t)pr.sq_off.array + (size_t)pr.sq_entries * 4;
    size_t cq_sz = (size_t)pr.cq_off.cqes  + (size_t)pr.cq_entries * 16;
    sq_ring  = mmap(NULL, sq_sz, PROT_READ | PROT_WRITE, MAP_SHARED, uring_fd, NAN_SQ_RING_OFF);
    sqes_ring = mmap(NULL, (size_t)pr.sq_entries * 64, PROT_READ | PROT_WRITE,
                     MAP_SHARED, uring_fd, NAN_SQES_OFF);
    cq_ring  = mmap(NULL, cq_sz, PROT_READ | PROT_WRITE, MAP_SHARED, uring_fd, NAN_CQ_RING_OFF);
    if (sq_ring == MAP_FAILED || sqes_ring == MAP_FAILED || cq_ring == MAP_FAILED) {
        close(uring_fd); uring_fd = -1; uring_ok = 0; return -1;
    }
    sq_tail = rd32(sq_ring, pr.sq_off.tail);   /* kernel may have its own ideas */
    cq_head = rd32(cq_ring, pr.cq_off.head);
    uring_ok = 1;
    return 0;
}

int uring_available(void) { return uring_ok; }
i64 uring_pending(void) { return uring_ok ? pending : -1; }

i64 uring_submit_write(int fd, const u64 *words, u32 count)
{
    if (!uring_ok) return -1;

    /* one block: [16B iovec][count bytes] — we own it until the cqe
     * lands, so the program can fuck with its memory all it wants */
    u8 *blk = xmalloc(16 + count);
    u64 iov[2] = { (u64)(blk + 16), (u64)count };
    memcpy(blk, iov, 16);
    for (u32 k = 0; k < count; k++)
        blk[16 + k] = (u8)(words[k] & 0xFF);       /* word -> byte */

    u32 idx = sq_tail & rd32(sq_ring, 40);        /* ring_mask */
    struct nan_sqe *sqe = (struct nan_sqe *)(sqes_ring + (size_t)idx * 64);
    memset(sqe, 0, 64);
    sqe->opcode = 2;                               /* IORING_OP_WRITEV */
    sqe->fd = fd;
    sqe->addr = (u64)blk;                          /* iovec array */
    sqe->len = 1;
    sqe->user_data = (u64)blk;

    wr32(sq_ring, 56 + idx * 4, idx);              /* sq_off.array[idx] = sqe idx */
    sq_tail++;
    wr32(sq_ring, 4, sq_tail);                     /* publish the tail */
    pending++;

    i64 r = (i64)syscall(__NR_io_uring_enter, uring_fd, 1, 0, 0, NULL, 0);
    if (r < 0) { pending--; free(blk); return -1; } /* EAGAIN etc — lost, sorry */
    return (i64)pending;
}

i64 uring_wait_all(void)
{
    if (!uring_ok) return -1;
    if (pending > 0)
        syscall(__NR_io_uring_enter, uring_fd, 0, (unsigned long)pending,
                1 /* IORING_ENTER_GETEVENTS */, NULL, 0);

    u32 cq_tail = rd32(cq_ring, 4);                /* cq_off.tail */
    u32 mask = rd32(cq_ring, 8);                   /* cq_off.ring_mask */
    i64 reaped = 0;
    while (cq_head != cq_tail) {
        u8 *cqe = cq_ring + 24 + (size_t)(cq_head & mask) * 16;  /* cq_off.cqes */
        u64 ud; i32 res;
        memcpy(&ud, cqe, 8);
        memcpy(&res, cqe + 8, 4);
        if (ud) free((void *)ud);                  /* the staging block */
        cq_head++;
        reaped++;
        cq_tail = rd32(cq_ring, 4);
    }
    wr32(cq_ring, 0, cq_head);                     /* publish cq head */
    pending -= reaped;
    if (pending < 0) pending = 0;
    return reaped;
}
