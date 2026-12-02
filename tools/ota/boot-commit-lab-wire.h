/* SPDX-License-Identifier: GPL-2.0-or-later
 * QEMU LAB synchronization only. These packets cannot authorize an effect.
 */
#ifndef SBK_BOOT_COMMIT_LAB_WIRE_H
#define SBK_BOOT_COMMIT_LAB_WIRE_H
#include <stdint.h>
#include <string.h>
#define SBK_LAB_COMMIT_MAGIC UINT32_C(0x53424331)
#define SBK_LAB_COMMIT_VERSION UINT32_C(1)
#define SBK_LAB_BEFORE_COMMIT UINT32_C(1)
#define SBK_LAB_AFTER_COMMIT UINT32_C(2)
struct sbk_lab_commit_ack {
    uint32_t magic, version, stage, reserved;
    uint8_t operation[16], request_sha256[32];
};
struct sbk_lab_commit_event {
    struct sbk_lab_commit_ack binding;
    int64_t validated_monotonic_ms, validated_boottime_ms;
};
static inline int sbk_lab_commit_ack_valid(const struct sbk_lab_commit_event *event,
                                         const struct sbk_lab_commit_ack *ack)
{
    if (!event || !ack || event->binding.magic != SBK_LAB_COMMIT_MAGIC ||
        event->binding.version != SBK_LAB_COMMIT_VERSION || event->binding.reserved ||
        (event->binding.stage != SBK_LAB_BEFORE_COMMIT && event->binding.stage != SBK_LAB_AFTER_COMMIT) ||
        event->validated_monotonic_ms < 0 || event->validated_boottime_ms < 0)
        return 0;
    return !memcmp(&event->binding, ack, sizeof(*ack));
}
#if defined(__cplusplus)
static_assert(sizeof(sbk_lab_commit_ack) == 64);
static_assert(sizeof(sbk_lab_commit_event) == 80);
#else
_Static_assert(sizeof(struct sbk_lab_commit_ack) == 64, "commit ACK ABI");
_Static_assert(sizeof(struct sbk_lab_commit_event) == 80, "commit event ABI");
#endif
#endif
