/* uring.h — minimal linux io_uring engine for the NaN VM ("liburing
 * without the lib"). raw syscalls, no external library. if the kernel
 * or android's seccomp says no, everything degrades gracefully to -1
 * and the VM keeps running.
 *
 * exposed to NaN as MMIO device registers at mmio_base+3..+7 (see
 * docs/LANGUAGE.md): latch handle/addr/len, poke the CMD register,
 * read the result. files are byte streams, the VM hands us words and
 * we stage the low bytes until the kernel is done with them.
 */
#ifndef NAN_URING_H
#define NAN_URING_H

#include "common.h"

typedef uint16_t nan_u16;

int uring_init(void);                                    /* 0 ok, -1 no  */
int uring_available(void);                               /* 1 yes, 0 no  */
/* submit an async write of `count` bytes staged from `words` (the
 * engine owns its copy until completion). returns pending count or -1 */
i64 uring_submit_write(int fd, const u64 *words, u32 count);
/* wait for every outstanding completion; returns how many reaped */
i64 uring_wait_all(void);
i64 uring_pending(void);

#endif /* NAN_URING_H */
