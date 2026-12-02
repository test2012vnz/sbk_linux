/* SPDX-License-Identifier: GPL-2.0-or-later
 * QEMU LAB only. No authority is accepted from environment variables or files.
 * FD3 is a private parent channel, FD5 the requester's cancellation pidfd,
 * FD6 its inherited operation lease. Optional FD7 is a Root QEMU test gate,
 * not an authority channel. It is reserved before fw_env opens other files.
 */
#define _GNU_SOURCE
#include "boot-effect-lab-wire.h"
#include "boot-commit-lab-wire.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/magic.h>
#include <mtd/mtd-user.h>
#include <openssl/evp.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

static struct sbk_lab_guard_reply permit;
static pid_t owner;
static int prepared, started;
static int target_fd;
static unsigned char sector_before[32];
static int gate_state; /* 0 uninitialized, 1 absent, 2 private test gate. */
static struct ucred gate_peer;
static int64_t validated_mono, validated_boot;

static int sector_hash(int fd, unsigned char result[32]);
static int deny(void);

int sbk_lab_guard_init(void)
{
    int type, yes = 1; socklen_t size = sizeof(type), peer_size = sizeof(gate_peer);
    struct sockaddr_storage address; socklen_t address_size = sizeof(address);
    if (gate_state) return deny();
    if (fcntl(7, F_GETFD) < 0 && errno == EBADF) { gate_state = 1; return 0; }
    if (getsockopt(7, SOL_SOCKET, SO_TYPE, &type, &size) || size != sizeof(type) || type != SOCK_SEQPACKET ||
        getsockname(7, (struct sockaddr *)&address, &address_size) || address.ss_family != AF_UNIX ||
        getsockopt(7, SOL_SOCKET, SO_PEERCRED, &gate_peer, &peer_size) || peer_size != sizeof(gate_peer) ||
        gate_peer.uid || gate_peer.gid || gate_peer.pid <= 0 ||
        setsockopt(7, SOL_SOCKET, SO_PASSCRED, &yes, sizeof(yes))) return deny();
    gate_state = 2; return 0;
}

static int64_t monotonic_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return -1;
    return now.tv_sec * INT64_C(1000) + now.tv_nsec / 1000000;
}
static int test_gate(uint32_t stage)
{
    struct sbk_lab_commit_event event = {0}; struct sbk_lab_commit_ack ack = {0};
    struct pollfd wait = { .fd = 7, .events = POLLIN };
    if (gate_state == 1) return 1;
    if (gate_state != 2) return 0;
    event.binding.magic = SBK_LAB_COMMIT_MAGIC; event.binding.version = SBK_LAB_COMMIT_VERSION;
    event.binding.stage = stage;
    memcpy(event.binding.operation, permit.operation, sizeof(permit.operation));
    memcpy(event.binding.request_sha256, permit.request_sha256, sizeof(permit.request_sha256));
    event.validated_monotonic_ms = validated_mono; event.validated_boottime_ms = validated_boot;
    if (send(7, &event, sizeof(event), MSG_NOSIGNAL | MSG_DONTWAIT) != sizeof(event)) return 0;
    int64_t begin = monotonic_ms(), now = begin;
    if (begin < 0) return 0;
    /* A bounded test pause may outlive the original grant. It never renews it. */
    while (now >= begin && now - begin < 8000) {
        int ready = poll(&wait, 1, (int)(8000 - (now - begin)));
        if (ready < 0 && errno == EINTR) { now = monotonic_ms(); continue; }
        if (ready <= 0 || !(wait.revents & POLLIN)) return 0;
        union { struct cmsghdr alignment; unsigned char bytes[CMSG_SPACE(sizeof(struct ucred))]; } control;
        memset(&control, 0, sizeof(control));
        struct iovec data = { .iov_base = &ack, .iov_len = sizeof(ack) };
        struct msghdr message = { .msg_iov = &data, .msg_iovlen = 1,
            .msg_control = control.bytes, .msg_controllen = sizeof(control.bytes) };
        ssize_t count = recvmsg(7, &message, MSG_TRUNC | MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (count < 0) return 0;
        struct cmsghdr *header = CMSG_FIRSTHDR(&message); struct ucred peer;
        /* Even a malformed test packet must not leak SCM_RIGHTS into writer. */
        for (struct cmsghdr *item = header; item; item = CMSG_NXTHDR(&message, item)) {
            if (item->cmsg_level == SOL_SOCKET && item->cmsg_type == SCM_RIGHTS && item->cmsg_len >= CMSG_LEN(0)) {
                size_t bytes = item->cmsg_len - CMSG_LEN(0);
                for (size_t at = 0; at + sizeof(int) <= bytes; at += sizeof(int)) {
                    int received; memcpy(&received, (unsigned char *)CMSG_DATA(item) + at, sizeof(received)); close(received);
                }
            }
        }
        if (count != sizeof(ack) || message.msg_flags & (MSG_TRUNC | MSG_CTRUNC) || !header ||
            header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_CREDENTIALS ||
            header->cmsg_len != CMSG_LEN(sizeof(peer)) || CMSG_NXTHDR(&message, header)) return 0;
        memcpy(&peer, CMSG_DATA(header), sizeof(peer));
        return peer.pid == gate_peer.pid && peer.uid == 0 && peer.gid == 0 && sbk_lab_commit_ack_valid(&event, &ack);
    }
    return 0;
}

static int lab_image(void)
{
    char text[128] = {0}; struct stat stamp; struct statfs fs;
    int fd = open("/etc/sbk-nor-guard-lab", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0;
    int good = !fstat(fd, &stamp) && S_ISREG(stamp.st_mode) && stamp.st_uid == 0 && !(stamp.st_mode & 0022) &&
        read(fd, text, sizeof(text)) == 13 && !memcmp(text, "nor-guard-v1\n", 13);
    close(fd);
    if (!good) return 0;
    fd = open("/proc/device-tree/compatible", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0;
    ssize_t count = read(fd, text, sizeof(text));
    good = !fstatfs(fd, &fs) && fs.f_type == SYSFS_MAGIC && count > 0 && count < (ssize_t)sizeof(text) &&
        memmem(text, (size_t)count, "linux,dummy-virt\0", 17) != NULL;
    close(fd); return good;
}

int sbk_lab_guard_clock_valid(const struct sbk_lab_guard_reply *p, int64_t mono, int64_t boot)
{
    const int64_t limit = INT64_MAX / 4;
    int64_t delta;
    if (!p || p->issued_monotonic_ms < 0 || p->issued_boottime_ms < 0 ||
        p->issued_monotonic_ms > limit || p->issued_boottime_ms > limit ||
        p->deadline_ms <= p->issued_monotonic_ms || p->deadline_ms > limit ||
        p->deadline_ms - p->issued_monotonic_ms > 5000 || p->suspend_ms < 1 || p->suspend_ms > 5 ||
        mono < p->issued_monotonic_ms || mono >= p->deadline_ms || mono > limit ||
        boot < p->issued_boottime_ms || boot > limit)
        return 0;
    delta = (boot - mono) - (p->issued_boottime_ms - p->issued_monotonic_ms);
    return delta >= -p->suspend_ms && delta <= p->suspend_ms;
}
static int deny(void)
{
    errno = EPERM;
    fprintf(stderr, "SBK guarded NOR: denied before first erase\n");
    return -1;
}
static int hash(const void *data, size_t bytes, unsigned char *result)
{
    unsigned length = 0;
    return EVP_Digest(data, bytes, result, &length, EVP_sha256(), NULL) == 1 && length == 32;
}
static int kernel_boot(char *result)
{
    int fd = open("/proc/sys/kernel/random/boot_id", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    char text[38] = {0}; ssize_t size;
    struct statfs fs;
    if (fd < 0) return 0;
    if (fstatfs(fd, &fs) || fs.f_type != PROC_SUPER_MAGIC) { close(fd); return 0; }
    size = read(fd, text, sizeof(text)); close(fd);
    if (size != 37 || text[36] != '\n') return 0;
    memcpy(result, text, 36); memset(result + 36, 0, 4); return 1;
}
static int live(void)
{
    struct timespec before, boot, after;
    struct pollfd channel = { .fd = 3, .events = POLLIN };
    struct pollfd requester = { .fd = 5, .events = POLLIN };
    char boot_id[40];
    if (!prepared || started || getppid() != owner || poll(&channel, 1, 0) != 0 || poll(&requester, 1, 0) != 0 ||
        clock_gettime(CLOCK_MONOTONIC, &before) || clock_gettime(CLOCK_BOOTTIME, &boot) ||
        clock_gettime(CLOCK_MONOTONIC, &after) || !kernel_boot(boot_id) || memcmp(boot_id, permit.boot_id, 40))
        return 0;
    int64_t a = before.tv_sec * INT64_C(1000) + before.tv_nsec / 1000000;
    int64_t z = after.tv_sec * INT64_C(1000) + after.tv_nsec / 1000000;
    int64_t b = boot.tv_sec * INT64_C(1000) + boot.tv_nsec / 1000000;
    if (z < a || z - a > 5 || !sbk_lab_guard_clock_valid(&permit, a, b) || !sbk_lab_guard_clock_valid(&permit, z, b)) return 0;
    validated_mono = z; validated_boot = b; return 1;
}
int sbk_lab_guard_start(void)
{
    unsigned char current[32];
    if (!live() || !sector_hash(target_fd, current) || memcmp(current, sector_before, 32) || !live()) return deny();
    /* The caller invokes MEMERASE next. After this point, finishing/readback is
     * required even if the original window expires or the parent disappears. */
    started = 1;
    /* A broken test gate after commit cannot cancel an active erase/restore. */
    (void)test_gate(SBK_LAB_AFTER_COMMIT); return 0;
}
static int sector_hash(int fd, unsigned char result[32])
{
    unsigned char bytes[SBK_LAB_ERASE_BYTES]; size_t used = 0;
    while (used < sizeof(bytes)) {
        ssize_t count = pread(fd, bytes + used, sizeof(bytes) - used, (off_t)(SBK_LAB_ENV_OFFSET + used));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return 0;
        used += (size_t)count;
    }
    return hash(bytes, sizeof(bytes), result);
}
int sbk_lab_guard(int fd, const void *proposed, size_t bytes, uint64_t offset, size_t erase_bytes)
{
    struct sbk_lab_guard_request request = {0};
    struct ucred peer; socklen_t length = sizeof(peer); int type; socklen_t type_length = sizeof(type);
    struct stat device, lease; struct mtd_info_user info;
    unsigned char expected[32];
    char cancellation[64] = {0};
    if (!gate_state || prepared || started || !lab_image() || bytes != SBK_LAB_ENV_BYTES || offset != SBK_LAB_ENV_OFFSET || erase_bytes != SBK_LAB_ERASE_BYTES ||
        getsockopt(3, SOL_SOCKET, SO_TYPE, &type, &type_length) || type != SOCK_SEQPACKET ||
        getsockopt(3, SOL_SOCKET, SO_PEERCRED, &peer, &length) || length != sizeof(peer) || peer.uid != 0 || peer.pid != getppid() ||
        readlink("/proc/self/fd/5", cancellation, sizeof(cancellation)) != 18 || memcmp(cancellation, "anon_inode:[pidfd]", 18) ||
        fstat(6, &lease) || !S_ISREG(lease.st_mode) || lease.st_uid != 0 || lease.st_nlink != 1 || (lease.st_mode & 077) || flock(6, LOCK_EX | LOCK_NB) ||
        fstat(fd, &device) || !S_ISCHR(device.st_mode) || device.st_uid != 0 || (device.st_mode & 0022) ||
        ioctl(fd, MEMGETINFO, &info) || info.type != MTD_NORFLASH || info.size != SBK_LAB_MTD_BYTES ||
        info.erasesize != SBK_LAB_ERASE_BYTES || info.writesize != 1)
        return deny();
    request.magic = SBK_LAB_GUARD_MAGIC; request.version = SBK_LAB_GUARD_VERSION; request.offset = offset;
    request.bytes = (uint32_t)bytes; request.erase_bytes = (uint32_t)erase_bytes;
    request.major_number = major(device.st_rdev); request.minor_number = minor(device.st_rdev);
    memcpy(request.proposed, proposed, bytes);
    if (!sector_hash(fd, request.before_sha256) || !hash(proposed, erase_bytes, request.proposed_sector_sha256) || !hash(&request, sizeof(request), expected) ||
        send(3, &request, sizeof(request), MSG_NOSIGNAL | MSG_DONTWAIT) != sizeof(request)) return deny();
    struct pollfd channel = { .fd = 3, .events = POLLIN };
    if (poll(&channel, 1, 5000) <= 0 || !(channel.revents & POLLIN) ||
        recv(3, &permit, sizeof(permit), MSG_TRUNC | MSG_DONTWAIT) != sizeof(permit) ||
        permit.magic != SBK_LAB_GUARD_MAGIC || permit.version != SBK_LAB_GUARD_VERSION ||
        memcmp(expected, permit.request_sha256, 32)) return deny();
    unsigned char nonzero = 0;
    for (size_t i = 0; i < sizeof(permit.operation); ++i) nonzero |= permit.operation[i];
    if (!nonzero) return deny();
    owner = peer.pid; target_fd = fd; memcpy(sector_before, request.before_sha256, 32); prepared = 1;
    if (!live() || !test_gate(SBK_LAB_BEFORE_COMMIT)) return deny();
    return 0;
}
