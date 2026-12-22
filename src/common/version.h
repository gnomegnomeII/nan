/* version.h — one source of truth for the toolchain version. every
 * binary prints it with --version, the VM exposes it to NaN programs
 * through the MMIO device block (+8), and `make update` uses the repo
 * constant to tell you what you just pulled.
 */
#ifndef NAN_VERSION_H
#define NAN_VERSION_H

#define NAN_VERSION_MAJOR 1
#define NAN_VERSION_MINOR 3
#define NAN_VERSION_PATCH 0
#define NAN_VERSION       "1.3.0"
#define NAN_REPO          "github.com/gnomegnomeII/nan"

/* packed for the MMIO version device: major<<16 | minor<<8 | patch */
#define NAN_VERSION_WORD \
    ((NAN_VERSION_MAJOR << 16) | (NAN_VERSION_MINOR << 8) | NAN_VERSION_PATCH)

#endif /* NAN_VERSION_H */
