/* SPDX-License-Identifier: GPL-2.0-or-later
 * Private LAB protocol for the pinned fw_env hook and its single parent.
 * Native little-endian Linux ABI only; not an IPC/API or production grant.
 */
#ifndef SBK_BOOT_EFFECT_LAB_WIRE_H
#define SBK_BOOT_EFFECT_LAB_WIRE_H
#include <stddef.h>
#include <stdint.h>

#define SBK_LAB_GUARD_MAGIC UINT32_C(0x53424731)
#define SBK_LAB_GUARD_VERSION UINT32_C(3)
#define SBK_LAB_ENV_BYTES 16384U
#define SBK_LAB_ERASE_BYTES 262144U
#define SBK_LAB_MTD_BYTES 134217728U
#define SBK_LAB_ENV_OFFSET UINT64_C(67108864)

struct sbk_lab_guard_request {
    uint32_t magic, version;
    uint64_t offset;
    uint32_t bytes, erase_bytes, major_number, minor_number;
    uint8_t before_sha256[32]; /* Entire erase sector, including preserved tail. */
    uint8_t proposed_sector_sha256[32];
    uint8_t proposed[SBK_LAB_ENV_BYTES];
};
struct sbk_lab_guard_reply {
    uint32_t magic, version;
    int64_t issued_monotonic_ms, issued_boottime_ms, deadline_ms, suspend_ms;
    uint8_t request_sha256[32], operation[16];
    char boot_id[40]; /* 36-char UUID, NUL and zero padding. */
};
#if defined(__cplusplus)
static_assert(sizeof(sbk_lab_guard_request) == 16480);
static_assert(sizeof(sbk_lab_guard_reply) == 128);
extern "C" {
#else
_Static_assert(sizeof(struct sbk_lab_guard_request) == 16480, "request ABI");
_Static_assert(sizeof(struct sbk_lab_guard_reply) == 128, "reply ABI");
#endif
int sbk_lab_guard(int fd, const void *proposed, size_t bytes, uint64_t offset, size_t erase_bytes);
/* Must run at main entry, before another open can occupy optional LAB FD7. */
int sbk_lab_guard_init(void);
int sbk_lab_guard_start(void);
/* Boundary arithmetic is also tested without device I/O. */
int sbk_lab_guard_clock_valid(const struct sbk_lab_guard_reply *, int64_t monotonic_ms, int64_t boottime_ms);
#if defined(__cplusplus)
}
#endif
#endif
