"""Exercise the Horus overlay and verify changes fail closed outside its scope."""

import hashlib
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

from build_linux61_ab import DTS_OVERLAY, dts_parent
from horus_dts import (DISABLED, REQUIRED, apply_overlay, compile_overlay, read_string,
                       strip_resource_root, verify_horus_tree, verify_slot_trees)


def run(command):
    subprocess.run(command, stdout=subprocess.DEVNULL, check=True, timeout=30)


class DtsParentTest(unittest.TestCase):
    def test_rejects_unpinned_parent_manifest(self):
        with tempfile.TemporaryDirectory() as directory:
            parent = Path(directory)
            (parent / "build-manifest.json").write_text("{}")
            with self.assertRaisesRegex(ValueError, "pinned compact-ab-02 manifest"):
                dts_parent(parent, "irrelevant")


@unittest.skipUnless(all(shutil.which(name) for name in ("dtc", "fdtget", "fdtput", "fdtoverlay")),
                     "native device-tree tools required")
class DtsTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.work = Path(temporary.name)
        tools = self.work / "kernel/scripts/dtc"
        tools.mkdir(parents=True)
        for tool in ("dtc", "fdtoverlay"):
            (tools / tool).symlink_to(shutil.which(tool))
        source = self.work / "fixture.dts"
        source.write_text('/dts-v1/;\n/ { compatible = "Forlinx,Ok3562-C", "rockchip,rk3562"; '
                          'chosen { bootargs = "console=ttyFIQ0 sbk.slot=A"; }; };\n')
        self.base = self.work / "base.dtb"
        self.candidate = self.work / "candidate.dtb"
        self.dtbo = self.work / "horus.dtbo"
        run(["dtc", "-I", "dts", "-O", "dtb", "-o", self.base, source])
        for path in (*REQUIRED, *DISABLED):
            run(["fdtput", "-cp", self.base, path])
        self.put(self.base, DISABLED[0], "status", "okay")

    def put(self, path, node, prop, value):
        run(["fdtput", "-t", "s", path, node, prop, value])

    def make_vendor_resource(self, bootargs):
        self.put(self.base, "/chosen", "bootargs", bootargs)
        dtb = self.base.read_bytes()
        logo = b"unchanged vendor logo"
        logo_block = 3 + (len(dtb) + 511) // 512
        image = bytearray((logo_block + 1) * 512)
        struct.pack_into("<4sHHBBBxI", image, 0, b"RSCE", 0, 0, 1, 1, 1, 2)
        for offset, name, block, payload in ((512, b"rk-kernel.dtb", 3, dtb),
                                             (1024, b"logo.bmp", logo_block, logo)):
            struct.pack_into("<4s220s32sIII", image, offset, b"ENTR", name,
                             hashlib.sha1(payload).digest(), 20, block, len(payload))
            start = block * 512
            image[start:start + len(payload)] = payload
        resource = self.work / "vendor-resource.img"
        resource.write_bytes(image)
        return resource, logo_block

    def test_resource_removes_only_vendor_root(self):
        resource, logo_block = self.make_vendor_resource(
            "console=ttyFIQ0 root=PARTUUID=614e0000-0000 rw rootwait")
        candidate = self.work / "fixed-resource.img"
        strip_resource_root(self.work, resource, candidate, run)
        before, after = resource.read_bytes(), candidate.read_bytes()
        self.assertEqual(len(after), len(before))
        self.assertEqual(after[:512], before[:512])
        self.assertEqual(after[1024:1536], before[1024:1536])
        self.assertEqual(after[logo_block * 512:], before[logo_block * 512:])
        checksum, hash_size, block, size = struct.unpack_from("<32sIII", after, 512 + 224)
        self.assertEqual((hash_size, block), (20, 3))
        dtb = after[block * 512:block * 512 + size]
        self.assertEqual(len(dtb), struct.unpack_from(">I", dtb, 4)[0])
        self.assertEqual(checksum[:20], hashlib.sha1(dtb).digest())
        self.candidate.write_bytes(dtb)
        self.assertEqual(read_string(self.candidate, "/chosen", "bootargs"), "console=ttyFIQ0 rw rootwait")

    def test_resource_rejects_corrupt_payload(self):
        resource, _ = self.make_vendor_resource("root=PARTUUID=614e0000-0000")
        image = bytearray(resource.read_bytes())
        image[1536] ^= 1
        resource.write_bytes(image)
        with self.assertRaisesRegex(ValueError, "resource checksum mismatch"):
            strip_resource_root(self.work, resource, self.work / "invalid.img", run)

    def test_resource_rejects_unexpected_root(self):
        resource, _ = self.make_vendor_resource("root=/dev/mmcblk0p7")
        with self.assertRaisesRegex(ValueError, "Unexpected root target"):
            strip_resource_root(self.work, resource, self.work / "invalid.img", run)

    def test_expected_status_only_and_bootargs(self):
        compile_overlay(self.work, DTS_OVERLAY, self.dtbo, run)
        apply_overlay(self.work, self.base, self.dtbo, self.candidate, run)
        self.assertEqual(read_string(self.candidate, "/chosen", "bootargs"),
                         "console=ttyFIQ0 sbk.slot=A")
        for path in DISABLED:
            self.assertEqual(read_string(self.candidate, path, "status"), "disabled")
        other_slot = self.work / "other.dtb"
        shutil.copyfile(self.candidate, other_slot)
        self.put(other_slot, "/chosen", "bootargs", "console=ttyFIQ0 sbk.slot=B")
        verify_slot_trees(self.work, self.candidate, other_slot, self.work)
        self.put(other_slot, REQUIRED[0], "other-prop", "unexpected")
        with self.assertRaisesRegex(ValueError, "differ outside slot bootargs"):
            verify_slot_trees(self.work, self.candidate, other_slot, self.work)

    def test_rejects_wrong_compatible(self):
        self.put(self.base, "/", "compatible", "other-board")
        with self.assertRaisesRegex(ValueError, "Expected the Forlinx"):
            verify_horus_tree(self.base)

    def test_rejects_missing_required_node(self):
        run(["fdtput", "-r", self.base, "/watchdog@ffa60000"])
        with self.assertRaisesRegex(ValueError, "Required Horus node missing"):
            verify_horus_tree(self.base)

    def test_rejects_disabled_required_node(self):
        self.put(self.base, "/watchdog@ffa60000", "status", "disabled")
        with self.assertRaisesRegex(ValueError, "Required Horus node disabled"):
            verify_horus_tree(self.base)

    def test_rejects_unexpected_overlay_property(self):
        source = self.work / "wrong-overlay.dts"
        source.write_text(DTS_OVERLAY.read_text() + '\n&{/chosen} { bootargs = "other"; };\n')
        compile_overlay(self.work, source, self.dtbo, run)
        with self.assertRaisesRegex(ValueError, "properties outside the approved status list"):
            apply_overlay(self.work, self.base, self.dtbo, self.candidate, run)
