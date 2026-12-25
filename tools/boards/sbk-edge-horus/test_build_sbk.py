#!/usr/bin/env python3
"""Failure-path contracts for profile staging, not physical-board tests."""
import json
from pathlib import Path
import tempfile
import unittest
import shutil
import subprocess
import os
import sys
from unittest.mock import patch
import build_sbk
import build_bsp


class ProfileTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.repo = self.root / "repo"
        self.external = self.repo / "packaging/buildroot"
        self.work = self.root / "work"
        self.source = self.work / "OK3562-linux-source"
        self.output = self.root / "evidence"
        self.cache = self.root / "cache"
        for p in (self.external, self.source, self.output, self.cache):
            p.mkdir(parents=True)
        def write(base, name, data):
            p = base / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(data)
            return p
        self.write = write
        files = {}
        for name in ("libopenssl", "strongswan", "sqlite", "cmake", "ca-certificates"):
            for ext in ("mk", "hash"):
                path = f"buildroot/package/{name}/{name}.{ext}"
                p = write(self.source, path, "vendor\n")
                files[path] = build_sbk.measure(p)["sha256"]
                write(self.external, f"vendor-patches/sbk-edge-horus-r2/{name}.{ext}", "sbk\n")
        for name in ("buildroot/configs/OK3562_Linux_defconfig",
                     "kernel/arch/arm64/configs/OK3562_Linux_defconfig"):
            files[name] = build_sbk.measure(write(self.source, name, "CONFIG_OLD=y\n"))["sha256"]
        write(self.source, "kernel/arch/arm64/boot/dts/rockchip/OK3562-C-Linux.dts",
              'bootargs = "root=PARTUUID=614e0000-0000 rw rootwait";\n')
        vendor_patch = write(self.source, "buildroot/package/libopenssl/old.patch", "old patch")
        write(self.external, "configs/dev_defconfig", "BR2_INIT_SYSTEMD=y\n")
        write(self.external, "board/sbk-edge-horus/kernel.fragment", "CONFIG_ESP=y\n")
        write(self.external, "board/sbk-edge-horus/sdk.fragment", 'RK_EXTRA_PARTITION_1_SRC="empty"\n')
        write(self.source, "device/forlinx/.chips/ok3562/forlinx_ok3562_linux_defconfig", 'RK_KERNEL_CFG="OK3562_Linux_defconfig"\n')
        archive = write(self.cache, "sqlite.zip", "archive")
        digest = build_sbk.measure(archive)
        write(self.repo, "dependencies.lock.json", json.dumps(
            {"dependencies": {"sqlite": {"sha256": digest["sha256"]}}}))
        self.lock = self.root / "lock.json"
        self.lock.write_text(json.dumps({
            "schema_version": 1, "external_tree": "packaging/buildroot",
            "defconfig": "configs/dev_defconfig", "vendor_baseline": files,
            "disabled_openssl_1_1_patches": {"old.patch": build_sbk.measure(vendor_patch)["sha256"]},
            "sources": [{"package": "sqlite", "name": "sqlite.zip", **digest}],
        }))
        override = patch.object(build_sbk, "LOCK", self.lock)
        override.start()
        self.addCleanup(override.stop)

    def prepare(self):
        return build_sbk.prepare(self.source, self.work, self.repo, self.cache, self.output)

    def test_wrong_vendor_is_rejected_before_source_changes(self):
        p = self.source / "buildroot/package/strongswan/strongswan.mk"
        p.write_text("unexpected")
        with self.assertRaisesRegex(ValueError, "vendor baseline"):
            self.prepare()
        self.assertFalse((self.work / "sbk-recipe").exists())
        self.assertEqual((self.source / "buildroot/package/libopenssl/libopenssl.mk").read_text(), "vendor\n")

    def test_bad_archive_is_rejected_before_source_changes(self):
        (self.cache / "sqlite.zip").write_text("tampered")
        with self.assertRaisesRegex(ValueError, "cache mismatch"):
            self.prepare()
        self.assertFalse((self.work / "sbk-recipe").exists())

    def test_b1_build_cannot_be_reconfigured_as_sbk(self):
        self.write(self.source, "buildroot/output/OK3562_Linux/.config", "B1")
        with self.assertRaisesRegex(ValueError, "not the B1"):
            self.prepare()

    def test_staging_is_frozen_and_retry_rejects_changed_inputs(self):
        p = self.prepare()
        staged = p["recipe"] / "configs/dev_defconfig"
        original = staged.read_text()
        (self.external / "configs/dev_defconfig").write_text("changed")
        self.assertEqual(staged.read_text(), original)
        with self.assertRaisesRegex(ValueError, "different inputs"):
            self.prepare()

    def test_retry_uses_same_profile_and_disabled_legacy_patch(self):
        first = self.prepare()
        second = self.prepare()
        self.assertEqual(first["inputs"], second["inputs"])
        legacy = self.source / "buildroot/package/libopenssl/old.patch"
        self.assertFalse(legacy.exists())
        self.assertTrue(legacy.with_name("old.patch.sbk-disabled").is_file())

    def test_dependency_lock_mismatch_is_rejected(self):
        (self.repo / "dependencies.lock.json").write_text(json.dumps(
            {"dependencies": {"sqlite": {"sha256": "0" * 64}}}))
        with self.assertRaisesRegex(ValueError, "SQLite locks differ"):
            self.prepare()

    def test_explicit_refresh_allows_only_hooks_and_preserves_old_inputs(self):
        self.prepare()
        self.write(self.external, "board/sbk-edge-horus/post-build.sh", "#!/bin/sh\nexit 0\n")
        result = build_sbk.prepare(self.source, self.work, self.repo, self.cache, self.output, refresh=True)
        self.assertTrue((result["recipe"] / "board/sbk-edge-horus/post-build.sh").is_file())
        self.assertEqual(len(list((self.work / "profile-history").glob("*.json"))), 1)

    def test_refresh_cannot_change_toolchain_or_package_configuration(self):
        self.prepare()
        self.write(self.external, "configs/dev_defconfig", "BR2_TOOLCHAIN_CHANGED=y\n")
        with self.assertRaisesRegex(ValueError, "requires fresh work"):
            build_sbk.prepare(self.source, self.work, self.repo, self.cache, self.output, refresh=True)

    def timezone_fixture(self, installed=False):
        config = 'BR2_INIT_SYSTEMD=y\nBR2_TARGET_TZ_ZONELIST="Etc/UTC"\n'
        self.write(self.external, "configs/dev_defconfig", config)
        self.prepare()
        self.write(self.source, "buildroot/output/OK3562_Linux/build/host-tzdata-2021a/.stamp_configured", "")
        if installed:
            self.write(self.source, "buildroot/output/OK3562_Linux/build/host-tzdata-2021a/.stamp_host_installed", "")
        self.write(self.external, "configs/dev_defconfig", config.replace('"Etc/UTC"', '"asia etcetera"'))

    def test_failed_timezone_refresh_preserves_abi_and_cleans_only_tzdata(self):
        self.timezone_fixture()
        result = build_sbk.prepare(self.source, self.work, self.repo, self.cache, self.output, refresh=True)
        self.assertEqual(result["clean_targets"], ["host-tzdata"])
        self.assertIn('"asia etcetera"', (self.source / "buildroot/configs/OK3562_Linux_defconfig").read_text())

    def test_timezone_refresh_rejects_an_installed_package(self):
        self.timezone_fixture(installed=True)
        with self.assertRaisesRegex(ValueError, "requires fresh work"):
            build_sbk.prepare(self.source, self.work, self.repo, self.cache, self.output, refresh=True)

    def test_timezone_refresh_cannot_hide_an_abi_change(self):
        self.timezone_fixture()
        config = self.external / "configs/dev_defconfig"
        config.write_text(config.read_text() + "BR2_TOOLCHAIN_CHANGED=y\n")
        with self.assertRaisesRegex(ValueError, "requires fresh work"):
            build_sbk.prepare(self.source, self.work, self.repo, self.cache, self.output, refresh=True)

    def test_recipe_repair_before_install_replaces_only_owned_source(self):
        self.prepare()
        self.write(self.external, "vendor-patches/sbk-edge-horus-r2/sqlite.mk", "repaired\n")
        result = build_sbk.prepare(self.source, self.work, self.repo, self.cache, self.output, refresh=True)
        self.assertEqual((self.source / "buildroot/package/sqlite/sqlite.mk").read_text(), "repaired\n")
        self.assertEqual(result["clean_targets"], [])

    def test_recipe_repair_cannot_replace_an_installed_dependency(self):
        self.prepare()
        self.write(self.source, "buildroot/output/OK3562_Linux/build/sqlite-1/.stamp_target_installed", "")
        self.write(self.external, "vendor-patches/sbk-edge-horus-r2/sqlite.mk", "repaired\n")
        with self.assertRaisesRegex(ValueError, "Installed dependency"):
            build_sbk.prepare(self.source, self.work, self.repo, self.cache, self.output, refresh=True)

    def test_profile_path_escape_is_rejected(self):
        data = json.loads(self.lock.read_text())
        data["external_tree"] = "../cache"
        self.lock.write_text(json.dumps(data))
        with self.assertRaises(ValueError):
            self.prepare()

    def test_merge_replaces_disabled_and_enabled_options_once(self):
        base = self.write(self.root, "base.config", "CONFIG_A=y\n# CONFIG_B is not set\nCONFIG_KEEP=m\n")
        fragment = self.write(self.root, "fragment.config", "# CONFIG_A is not set\nCONFIG_B=y\n")
        build_sbk.merge_config(base, fragment)
        self.assertEqual(build_sbk.config_values(base), {"CONFIG_A": "n", "CONFIG_B": "y", "CONFIG_KEEP": "m"})
        self.assertEqual(base.read_text().count("CONFIG_A"), 1)

    def test_config_gate_blocks_legacy_and_forbidden_package(self):
        profile = {"lock": {"required_rootfs": ["BR2_INIT_SYSTEMD"], "forbidden_rootfs": ["BR2_PACKAGE_QT5"]}}
        cfg = self.write(self.root, "final.config", "BR2_INIT_SYSTEMD=y\nBR2_LEGACY=y\n")
        with self.assertRaisesRegex(ValueError, "Legacy"):
            build_sbk.check_root_config(profile, cfg)
        cfg.write_text("BR2_INIT_SYSTEMD=y\nBR2_PACKAGE_QT5=y\n")
        with self.assertRaisesRegex(ValueError, "Forbidden"):
            build_sbk.check_root_config(profile, cfg)

    def test_post_build_is_repeatable_in_a_file_fixture(self):
        board = Path(__file__).resolve().parents[3] / "packaging/buildroot/board/sbk-edge-horus"
        target = self.root / "target"
        shutil.copytree(board / "overlay", target)
        for name in ("usr/lib/systemd", "usr/sbin", "var/lib/NetworkManager", "var/lib/dbus", "var/lib/systemd"):
            (target / name).mkdir(parents=True, exist_ok=True)
        (target / "etc/passwd").write_text("root:x:0:0:root:/root:/bin/sh\nsbk-maint:x:1104:1104:lab:/home/sbk-maint:/bin/sh\n")
        (target / "etc/shadow").write_text("root:*:0:0:99999:7:::\nsbk-maint:*:0:0:99999:7:::\n")
        for _ in range(2):
            subprocess.run(["sh", str(board / "post-build.sh"), str(target)], check=True,
                           capture_output=True, env=dict(os.environ, SBK_IMAGE_RELEASE='{"build_id":"fixture"}'))
        self.assertEqual(json.loads((target / "etc/sbk-edge/image-release.json").read_text()),
                         {"build_id": "fixture"})
        self.assertEqual((target / "etc/machine-id").readlink(), Path("/data/os/machine-id"))
        self.assertTrue((target / "usr/share/sbk-edge/var-template/lib/NetworkManager").is_symlink())
        self.assertEqual((target / "etc/systemd/system/sbk-console-enroll.service").stat().st_mode & 0o777, 0o644)
        self.assertEqual((target / "usr/libexec/sbk-edge/pre-init.sh").stat().st_mode & 0o777, 0o755)
        self.assertTrue((target / "usr/share/sbk-edge/var-template/empty").is_dir())
        self.assertEqual((target / "usr/share/sbk-edge/var-template/empty").stat().st_mode & 0o777, 0o755)
        self.assertEqual(list((target / "usr/share/sbk-edge/var-template/empty").iterdir()), [])
        subprocess.run(["sh", str(board / "post-fakeroot.sh"), str(target)], check=True, capture_output=True)
        self.assertEqual((target / "etc/shadow").readlink(), Path("/data/os/console-auth/shadow"))
        self.assertEqual((target / "usr/share/sbk-edge/shadow-template").stat().st_mode & 0o777, 0o600)

    def test_work_lock_rejects_a_second_builder(self):
        with build_bsp.build_lock(self.work):
            with self.assertRaisesRegex(ValueError, "Another build"):
                with build_bsp.build_lock(self.work):
                    self.fail("second lock acquired")

    def test_rootfs_only_requires_prepared_sbk_base(self):
        for profile, prepared, base in (("stock", self.work, self.output),
                                        ("sbk-dev", None, self.output),
                                        ("sbk-dev", self.work, None)):
            with self.subTest(profile=profile, prepared=prepared, base=base):
                with self.assertRaisesRegex(ValueError, "rootfs-only requires"):
                    build_bsp.build_image(self.root, {}, self.root, self.output, "fixture",
                                          prepared, profile, rootfs_only=True, base_artifacts=base)

    def rootfs_base_fixture(self):
        base = self.root / "base"
        base.mkdir()
        manifest = {"source_directory": self.source.name}
        image = {"name": "update.img", "bytes": 1, "sha256": "fixture"}
        self.write(self.source, "kernel/.config", "kernel\n")
        self.write(base, "kernel.config", "kernel\n")
        parameter = self.write(self.source, "rockdev/parameter.txt", "partition-layout\n")
        self.write(base, "build-manifest.json", json.dumps({
            "role": "sbk-os-integration", "bsp": manifest, "image": image,
            "rockdev_components": {"parameter.txt": build_bsp.measure(parameter)}}))
        self.write(base, "sbk-verification.json", json.dumps({
            "result": "passed", "build_id": base.name, "image": image}))
        return manifest, base

    def rootfs_attempt(self, manifest, base):
        return build_bsp.build_prepared(self.work, manifest, self.root / "new-artifacts",
                                        "fixture", "sbk-dev", self.repo, self.cache,
                                        False, None, rootfs_only=True, base_artifacts=base)

    def test_rootfs_only_rejects_receipt_for_another_image(self):
        manifest, base = self.rootfs_base_fixture()
        receipt = base / "sbk-verification.json"
        value = json.loads(receipt.read_text())
        value["image"]["sha256"] = "another-image"
        receipt.write_text(json.dumps(value))
        with self.assertRaisesRegex(ValueError, "verified full SBK base"):
            self.rootfs_attempt(manifest, base)
        self.assertFalse((self.root / "new-artifacts").exists())

    def test_rootfs_only_rejects_kernel_change_before_staging(self):
        manifest, base = self.rootfs_base_fixture()
        (self.source / "kernel/.config").write_text("changed\n")
        with self.assertRaisesRegex(ValueError, "kernel/BSP differs"):
            self.rootfs_attempt(manifest, base)
        self.assertFalse((self.root / "new-artifacts").exists())

    def test_rootfs_only_rejects_partition_change_before_staging(self):
        manifest, base = self.rootfs_base_fixture()
        (self.source / "rockdev/parameter.txt").write_text("changed\n")
        with self.assertRaisesRegex(ValueError, "Non-rootfs component differs"):
            self.rootfs_attempt(manifest, base)
        self.assertFalse((self.root / "new-artifacts").exists())

    def test_rootfs_only_rejects_changed_base_firmware_before_unpacking(self):
        manifest, base = self.rootfs_base_fixture()
        image = self.write(base, "update.img", "changed")
        with self.assertRaisesRegex(ValueError, "Base firmware checksum mismatch"):
            build_bsp.base_payload_components(self.work, self.source, base,
                                              {"image": {"bytes": image.stat().st_size, "sha256": "other"}},
                                              lambda *args, **kwargs: self.fail("Unpack must not run"))

    def test_inherited_lock_survives_parent_descriptor_close(self):
        with build_bsp.build_lock(self.work) as fd:
            child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"],
                                     pass_fds=(fd,), start_new_session=True)
        try:
            with self.assertRaisesRegex(ValueError, "Another build"):
                with build_bsp.build_lock(self.work):
                    self.fail("inherited lock lost")
        finally:
            build_bsp.stop_group(child)
        with build_bsp.build_lock(self.work):
            pass

    def test_timeout_stops_descendant_that_ignores_term(self):
        pid_file = self.root / "descendant.pid"
        code = ("import os,signal,time,sys; from pathlib import Path\n"
                "child=os.fork()\n"
                "if child==0:\n"
                " signal.signal(signal.SIGTERM,signal.SIG_IGN);time.sleep(30);os._exit(0)\n"
                "Path(sys.argv[1]).write_text(str(child))\n"
                "time.sleep(30)\n")
        with self.assertRaises(subprocess.TimeoutExpired):
            build_bsp.run_checked([sys.executable, "-c", code, str(pid_file)], timeout=.5)
        pid = int(pid_file.read_text())
        status = Path(f"/proc/{pid}/status")
        if status.exists():
            self.assertRegex(status.read_text(), r"State:\s+Z")

    def test_log_follow_excludes_previous_attempt_and_drains_final_bytes(self):
        self.write(self.source, "output/sessions/old/br-old.log", "old attempt\n")
        stop, thread = build_sbk.start_log_follow(self.source, self.output)
        self.write(self.source, "output/sessions/new/br-new.log", "new attempt\n")
        stop.set()
        thread.join(timeout=3)
        self.assertFalse(thread.is_alive())
        self.assertEqual((self.output / "buildroot-live.log").read_text(), "new attempt\n")


if __name__ == "__main__":
    unittest.main(verbosity=2)
