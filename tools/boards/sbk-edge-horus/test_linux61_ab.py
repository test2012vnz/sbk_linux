"""Check Horus A/B record compatibility and selection without a block device."""

from pathlib import Path
import shlex
import shutil
import struct
import subprocess
import tempfile
import unittest
import zlib

from build_linux61_ab import BOARD, ROM_FILES, crc_record, render_env
from build_linux61_compact import read_layout
from horus_ota_bench_layout import DISK_MODEL_BYTES, FILES, PARAMETER, STORAGE, boot_policy, load_layout, provision, storage_overlay


PARTS, ROOTS = read_layout(BOARD / "parameter.txt", set(ROM_FILES), {"rootfs", "rootfs_b"})
FITS = {slot: {"bootargs": [f"sbk.slot={slot}", "sbk.trial=0"]} for slot in ("A", "B")}


class AbBudgetTest(unittest.TestCase):
    def test_ota_bench_preserves_boot_offsets_and_rejects_compact_capacity(self):
        bench, ids = load_layout()
        self.assertEqual(list(bench)[-2:], list(STORAGE))
        self.assertEqual({name: ids[name] for name in ROOTS}, ROOTS)
        self.assertEqual(bench["userdata"], PARTS["userdata"])
        self.assertEqual(render_env(bench, FITS), render_env(PARTS, FITS))
        self.assertEqual(boot_policy(bench), boot_policy(PARTS))
        self.assertEqual((33 + sum(bench["ota_archive"].values())) * 512, 608_190_976)
        with self.assertRaises(ValueError):
            read_layout(PARAMETER, set(FILES), {*ROOTS, *STORAGE})
        self.assertLess(max(sum(part.values()) * 512 for part in bench.values()), DISK_MODEL_BYTES)

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("mke2fs", "e2fsck", "dumpe2fs", "debugfs")), "e2fsprogs required")
    def test_ota_bench_ext4_capacity_at_retention_quota(self):
        parts, ids = load_layout()
        with tempfile.TemporaryDirectory() as work:
            result = provision(Path(work), parts, ids)
            mounts = storage_overlay(Path(work), parts, ids)
            self.assertEqual(result["ota_stage"]["bytes"], 144 * 1024**2)
            self.assertEqual(result["ota_archive"]["bytes"], 256 * 1024**2)
            self.assertEqual(mounts["ota_stage"]["partition"]["number"], 9)
            self.assertEqual(mounts["ota_archive"]["partition"]["number"], 10)
            for volume in STORAGE:
                location = mounts[volume]["mount"]
                unit = (Path(work) / "overlay/etc/systemd/system" / (location[1:].replace("/", "-") + ".mount")).read_text()
                self.assertIn(f"Where={location}\n", unit)
                self.assertIn(f"What=/dev/disk/by-partuuid/{ids[volume]}\n", unit)
                self.assertIn("Options=nosuid,nodev,noexec\n", unit)
            for slot, partition in (("a", "rootfs"), ("b", "rootfs_b")):
                unit = (Path(work) / "overlay/etc/systemd/system" / fr"run-horus-ota-slot\x2d{slot}.mount").read_text()
                self.assertIn(f"What=/dev/disk/by-partuuid/{ids[partition]}\n", unit)
                self.assertIn(f"Where=/run/horus/ota/slot-{slot}\nType=squashfs\nOptions=ro,nosuid,nodev,noexec\n", unit)
            for value in result.values():
                self.assertGreaterEqual(value["free_bytes"], value["bundle_bytes_reserved"] +
                                        value["minimum_free_after_bundles"])

    def test_layout_and_seed(self):
        self.assertNotIn("recovery", PARTS)
        self.assertEqual(PARTS["ota_stage"]["sectors"] * 512, 56 * 1024 ** 2)
        self.assertEqual((33 + sum(PARTS["ota_stage"].values())) * 512, 247_480_832)
        self.assertNotEqual(ROOTS["rootfs"], ROOTS["rootfs_b"])
        env = render_env(PARTS, FITS)
        self.assertIn("0x26000", env["sbk_boot_b"])
        self.assertIn("0x8200", env["sbk_select"])
        record = crc_record({"sbk_kind": "stable", "sbk_slot": "A", "sbk_seq": 1}, 512)
        self.assertEqual(struct.unpack("<I", record[:4])[0], zlib.crc32(record[4:]))
        self.assertIn(b"sbk_slot=A\0", record)

    def test_runtime_watchdog_dropin_is_read_last(self):
        # systemd applies system.conf.d drop-ins in file-name order, last value wins.
        base = BOARD.parent / "sbk-edge-horus/overlay/etc/systemd/system.conf.d/sbk.conf"
        self.assertIn("RuntimeWatchdogSec=0", base.read_text())
        dropin = BOARD / "zz-horus-watchdog.conf"
        self.assertTrue(dropin.is_file())
        self.assertGreater(dropin.name, base.name)
        self.assertIn("RuntimeWatchdogSec=45s", dropin.read_text())

    @unittest.skipUnless(shutil.which("cc"), "native C compiler required")
    def test_native_record_codec_and_corruption(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            source = directory / "check.c"
            software = directory / "check"
            record = directory / "record"
            payload = crc_record({"sbk_kind": "stable", "sbk_slot": "B", "sbk_seq": 42}, 512)
            with record.open("wb") as fd:
                fd.seek(64 * 1024)
                fd.write(payload)
                fd.seek(2 * 64 * 1024)
                fd.write(bytes(512))
            source.write_text(
                '#define main horus_cli\n#include "boot-state.c"\n#undef main\n'
                'int main(int argc, char **argv) {\n'
                '    if (argc != 2) return 1;\n'
                '    int fd = open(argv[1], O_RDWR);\n'
                '    if (fd < 0) return 2;\n'
                '    struct state old = read_record(fd, 0, "stable");\n'
                '    if (old.slot != \'B\' || old.generation != 42) return 3;\n'
                '    store(fd, 1, "stable", (struct state){\'A\', 43});\n'
                '    struct state next = read_record(fd, 1, "stable");\n'
                '    if (next.slot != \'A\' || next.generation != 43) return 4;\n'
                '    if (pwrite(fd, "\\x00", 1, RECORD_SPACING * 2 + 4) != 1) return 5;\n'
                '    if (read_record(fd, 1, "stable").generation) return 6;\n'
                '    return close(fd);\n}\n'
            )
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", BOARD,
                            source, "-o", software], check=True)
            subprocess.run([software, record], check=True)

    @unittest.skipUnless(shutil.which("bash"), "bash required for shell model")
    def test_two_failed_trials_return_to_stable(self):
        config = render_env(PARTS, FITS)
        assignments = "\n".join(f"{key}={shlex.quote(value)}" for key, value in config.items())
        mock = """
devtype=mmc
devnum=0
declare -A disk=([0x8080]=stableA [0x8100]=stableA [0x8180]=trialB [0x8200]=trialB)
setenv() { if [ "$#" = 1 ]; then unset "$1"; else local n=$1; shift; printf -v "$n" '%s' "$*"; fi; }
run() { eval "${!1}"; }
mmc() {
    case "$1" in
        dev) return 0 ;;
        read) if [ "$2" = "$sbk_fit" ]; then loaded=$3; else loaded=${disk[$3]}; fi ;;
        write) [ "$blocked" != 1 ] || return 1; disk[$3]= ;;
    esac
}
env() {
    case "$loaded" in
        stableA) sbk_kind=stable; sbk_slot=A; sbk_seq=1 ;;
        trialB) sbk_kind=trial; sbk_slot=B; sbk_seq=1 ;;
        *) return 1 ;;
    esac
}
function mw.b { return 0; }
function cmp.b { [ -z "$loaded" ]; }
part() { sbk_root="$3"; }
boot_fit() { echo "FIT=$loaded"; return 1; }
blocked=1
run bootcmd
blocked=0
run bootcmd
run bootcmd
run bootcmd
"""
        result = subprocess.check_output(["bash", "-c", assignments + "\n" + mock], text=True)
        hits = [line for line in result.splitlines() if line.startswith("FIT=")]
        self.assertEqual(hits, ["FIT=0xa000", "FIT=0x26000", "FIT=0xa000",
                                "FIT=0x26000", "FIT=0xa000", "FIT=0xa000"])


if __name__ == "__main__":
    unittest.main()
