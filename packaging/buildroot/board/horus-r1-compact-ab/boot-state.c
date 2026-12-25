#define _GNU_SOURCE
#include <err.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/fs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

enum { SECTOR = 512, RECORD_SPACING = 64 * 1024, GENERATION_MAX = INT32_MAX };

struct state {
    char slot;
    uint32_t generation;
};

static uint32_t crc32(const unsigned char *data, size_t length)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            const uint32_t mask = 0u - (crc & 1u);
            crc = (crc >> 1) ^ (UINT32_C(0xedb88320) & mask);
        }
    }
    return ~crc;
}

static void encode(unsigned char sector[SECTOR], const char *kind, struct state value)
{
    memset(sector, 0, SECTOR);
    int written = snprintf((char *)sector + 4, SECTOR - 4,
                           "sbk_kind=%s%csbk_slot=%c%csbk_seq=%" PRIu32,
                           kind, 0, value.slot, 0, value.generation);
    if (written < 0 || written >= SECTOR - 5)
        errx(1, "Boot record does not fit a sector");
    const uint32_t digest = crc32(sector + 4, SECTOR - 4);
    for (unsigned int i = 0; i < 4; ++i)
        sector[i] = (unsigned char)(digest >> (8 * i));
}

static void read_sector(int fd, size_t index, unsigned char sector[SECTOR])
{
    if (pread(fd, sector, SECTOR, (off_t)(index + 1) * RECORD_SPACING) != SECTOR)
        errx(1, "Could not read boot record %zu", index);
}

static struct state read_record(int fd, size_t index, const char *kind)
{
    unsigned char sector[SECTOR], expected[SECTOR];
    read_sector(fd, index, sector);
    struct state value = {0};
    const char *text = (const char *)sector + 4;
    const size_t kind_len = strlen(kind);
    if (memcmp(text, "sbk_kind=", 9) || memcmp(text + 9, kind, kind_len)
            || text[9 + kind_len] != 0)
        return value;
    text += 10 + kind_len;
    if (memcmp(text, "sbk_slot=", 9) || (text[9] != 'A' && text[9] != 'B')
            || text[10] != 0 || memcmp(text + 11, "sbk_seq=", 8))
        return value;
    value.slot = text[9];
    const char *number = text + 19;
    const size_t digits = strnlen(number, 11);
    if (digits == 0 || digits > 10 || strspn(number, "0123456789") != digits)
        return (struct state){0};
    const unsigned long sequence = strtoul(number, NULL, 10);
    if (sequence == 0 || sequence > GENERATION_MAX)
        return (struct state){0};
    value.generation = (uint32_t)sequence;
    encode(expected, kind, value);
    return memcmp(expected, sector, SECTOR) == 0 ? value : (struct state){0};
}

static void store(int fd, size_t index, const char *kind, struct state value)
{
    unsigned char sector[SECTOR] = {0}, actual[SECTOR];
    if (kind != NULL)
        encode(sector, kind, value);
    if (pwrite(fd, sector, SECTOR, (off_t)(index + 1) * RECORD_SPACING) != SECTOR)
        errx(1, "Could not write boot record %zu", index);
    if (fsync(fd))
        err(1, "Could not flush boot record");
    read_sector(fd, index, actual);
    if (memcmp(actual, sector, SECTOR))
        errx(1, "Boot record %zu readback differs", index);
}

int main(int argc, char **argv)
{
    if (argc < 5 || argc > 6 || strlen(argv[2]) != 1 || !strchr("AB", argv[2][0])
            || (strcmp(argv[3], "0") && strcmp(argv[3], "1")))
        errx(2, "usage: horus-boot-state DEVICE SLOT TRIAL status|confirm|arm [SLOT]");
    const char running = argv[2][0];
    const int trial = argv[3][0] == '1';
    const char *command = argv[4];
    const int status = argc == 5 && !strcmp(command, "status");
    const int confirm = argc == 5 && !strcmp(command, "confirm");
    const int arm = argc == 6 && !strcmp(command, "arm")
        && strlen(argv[5]) == 1 && strchr("AB", argv[5][0]);
    if (!status && !confirm && !arm)
        errx(2, "Unknown command or invalid slot");
    const int fd = open(argv[1], (status ? O_RDONLY : O_RDWR) | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        err(1, "Open misc");
    struct stat info;
    uint64_t size;
    if (fstat(fd, &info) || !S_ISBLK(info.st_mode) || ioctl(fd, BLKGETSIZE64, &size)
            || size != 4 * 1024 * 1024)
        errx(1, "Expected a 4 MiB misc block device");
    if (flock(fd, status ? LOCK_SH | LOCK_NB : LOCK_EX | LOCK_NB))
        err(1, "Lock misc");
    const struct state first = read_record(fd, 0, "stable");
    const struct state second = read_record(fd, 1, "stable");
    const size_t newest = second.generation > first.generation;
    struct state stable = newest ? second : first;
    if (!stable.generation)
        errx(1, "No valid stable record");
    if (status) {
        unsigned available = 0;
        for (size_t i = 2; i < 4; ++i) {
            const struct state ticket = read_record(fd, i, "trial");
            available += ticket.generation == stable.generation && ticket.slot != stable.slot;
        }
        printf("running=%c trial=%d stable=%c generation=%" PRIu32 " attempts_left=%u\n",
               running, trial, stable.slot, stable.generation, available);
    } else if (confirm) {
        if (trial && running != stable.slot) {
            if (stable.generation == GENERATION_MAX)
                errx(1, "Boot generation exhausted");
            store(fd, 1 - newest, "stable", (struct state){running, stable.generation + 1});
        }
    } else {
        const char target = argv[5][0];
        if (trial || running != stable.slot || target == stable.slot)
            errx(1, "Arm a different seed slot only from the stable boot");
        for (size_t i = 2; i < 4; ++i)
            store(fd, i, NULL, (struct state){0});
        for (size_t i = 2; i < 4; ++i)
            store(fd, i, "trial", (struct state){target, stable.generation});
    }
    if (close(fd))
        err(1, "Close misc");
    return 0;
}
