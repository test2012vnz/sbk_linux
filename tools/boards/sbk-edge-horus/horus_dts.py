"""Compile and verify the status-only Horus OK3562-C device-tree overlay."""

import hashlib
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

from build_bsp import measure


OK3562_C_COMPATIBLE = "Forlinx,Ok3562-C rockchip,rk3562"
RESOURCE_BLOCK = 512
RESOURCE_HEADER = struct.Struct("<4sHHBBBxI")
RESOURCE_ENTRY = struct.Struct("<4s220s32sIII")
RESOURCE_HASH_OFFSET = struct.calcsize("<4s220s")
RESOURCE_HASHES = {20: hashlib.sha1, 32: hashlib.sha256}
VENDOR_RESOURCE_ROOT = "root=PARTUUID=614e0000-0000"
DISABLED = (
    "/display-subsystem",
    "/vop@ff400000",
    "/backlight",
    "/i2c@ffa00000/gt928@5d",
    "/i2c@ffa00000/ft5x06@38",
    "/i2c@ffa00000/cam2_ov5645@3c",
    "/i2c@ffa00000/cam1_tp2855@44",
    "/i2c@ffa00000/cam1_dw9763@c",
    "/i2c@ffa00000/cam1_ov13855@36",
    "/i2c@ffa30000/cam3_ov5645@3c",
    "/csi2-dphy0",
    "/csi2-dphy4",
    "/csi2-dphy5",
    "/csi2-dphy0-hw@ff3c0000",
    "/csi2-dphy1-hw@ff3d0000",
    "/mipi0-csi2",
    "/mipi2-csi2",
    "/mipi3-csi2",
    "/mipi0-csi2-hw@ff380000",
    "/mipi1-csi2-hw@ff390000",
    "/mipi2-csi2-hw@ff3a0000",
    "/mipi3-csi2-hw@ff3b0000",
    "/rkcif@ff3e0000",
    "/rkcif-mipi-lvds",
    "/rkcif-mipi-lvds2",
    "/rkcif-mipi-lvds3",
    "/rkcif-mipi-lvds-sditf",
    "/isp@ff3f0000",
    "/rkisp-vir0",
    "/rk809-sound",
    "/sai@ff800000",
)
REQUIRED = (
    "/fiq-debugger",
    "/mmc@ff870000",
    "/ethernet@ffa80000", "/ethernet@ffa80000/mdio/phy@1",
    "/ethernet@ffb30000", "/ethernet@ffb30000/mdio/phy@1",
    "/serial@ff680000", "/serial@ff6e0000", "/serial@ff6f0000",
    "/i2c@ffa00000", "/i2c@ffa00000/rx8010@32", "/i2c@ffa00000/pcal6524@22",
    "/watchdog@ffa60000",
    "/usb2-phy@ff740000", "/usbdrd", "/usbdrd/usb@fe500000",
    "/usb@fed00000", "/usb@fed40000",
)


def read_string(dtb, node, prop, default=None):
    options = [] if default is None else ["-d", default]
    return subprocess.check_output(["fdtget", "-t", "s", *options, dtb, node, prop],
                                   text=True, timeout=20).removesuffix("\n")


def verify_horus_tree(dtb):
    if read_string(dtb, "/", "compatible") != OK3562_C_COMPATIBLE:
        raise ValueError("Expected the Forlinx OK3562-C R1 device tree")
    for path in REQUIRED:
        try:
            subprocess.check_output(["fdtget", "-p", dtb, path],
                                    stderr=subprocess.DEVNULL, timeout=20)
        except subprocess.CalledProcessError as error:
            raise ValueError(f"Required Horus node missing: {path}") from error
        if read_string(dtb, path, "status", "") not in ("", "okay", "ok"):
            raise ValueError(f"Required Horus node disabled: {path}")


def compile_overlay(source, overlay, output, run):
    tools = {name: source / "kernel/scripts/dtc" / name for name in ("dtc", "fdtoverlay")}
    for tool in tools.values():
        run([tool, "--version"])
    run([tools["dtc"], "-@", "-I", "dts", "-O", "dtb", "-o", output, overlay])
    return {name: measure(tool) for name, tool in tools.items()}


def canonical_tree(source, dtb):
    dtc = source / "kernel/scripts/dtc/dtc"
    return subprocess.check_output([dtc, "-q", "-s", "-I", "dtb", "-O", "dtb", dtb],
                                   timeout=30)


def apply_overlay(source, original, overlay, candidate, run, *, disabled=DISABLED,
                  require_change=True):
    verify_horus_tree(original)
    run([source / "kernel/scripts/dtc/fdtoverlay", "-i", original, "-o", candidate, overlay])
    verify_horus_tree(candidate)
    restored = candidate.with_suffix(".restored.dtb")
    shutil.copyfile(candidate, restored)
    previous_statuses = ("", "okay", "ok") if require_change else ("", "okay", "ok", "disabled")
    for path in disabled:
        status = read_string(original, path, "status", "")
        if status not in previous_statuses or read_string(candidate, path, "status") != "disabled":
            raise ValueError(f"Unexpected Horus node status in overlay: {path}")
        if status == "disabled":
            continue
        if status:
            subprocess.run(["fdtput", "-t", "s", restored, path, "status", status],
                           check=True, timeout=20)
        else:
            subprocess.run(["fdtput", "-d", restored, path, "status"], check=True, timeout=20)
    if canonical_tree(source, original) != canonical_tree(source, restored):
        raise ValueError("Overlay changes properties outside the approved status list")


def verify_slot_trees(source, first, second, scratch):
    normalized = scratch / "slot-b-normalized.dtb"
    shutil.copyfile(second, normalized)
    subprocess.run(["fdtput", "-t", "s", normalized, "/chosen", "bootargs",
                    read_string(first, "/chosen", "bootargs")], check=True, timeout=20)
    if canonical_tree(source, first) != canonical_tree(source, normalized):
        raise ValueError("The Horus A/B trees differ outside slot bootargs")


def resource_entries(data):
    if len(data) < RESOURCE_BLOCK or len(data) % RESOURCE_BLOCK:
        raise ValueError("Invalid Rockchip resource size")
    *header, count = RESOURCE_HEADER.unpack_from(data)
    if tuple(header) != (b"RSCE", 0, 0, 1, 1, 1) or not 0 < count < len(data) // RESOURCE_BLOCK - 1:
        raise ValueError("Unexpected Rockchip resource header")

    entries, ranges = {}, []
    first_payload = (count + 1) * RESOURCE_BLOCK
    for entry in range(RESOURCE_BLOCK, first_payload, RESOURCE_BLOCK):
        tag, name, digest, hash_size, block, size = RESOURCE_ENTRY.unpack_from(data, entry)
        name = name.split(b"\0", 1)[0]
        start = block * RESOURCE_BLOCK
        end = start + size
        padded_end = (end + RESOURCE_BLOCK - 1) // RESOURCE_BLOCK * RESOURCE_BLOCK
        checksum = RESOURCE_HASHES.get(hash_size)
        if (tag != b"ENTR" or not name or name in entries or checksum is None
                or not size or start < first_payload or padded_end > len(data)):
            raise ValueError("Invalid Rockchip resource entry")
        if checksum(data[start:end]).digest() != digest[:hash_size]:
            raise ValueError(f"Rockchip resource checksum mismatch for {name!r}")
        entries[name] = (entry, start, end, padded_end, checksum)
        ranges.append((start, padded_end))
    ranges.sort()
    if any(previous[1] > following[0] for previous, following in zip(ranges, ranges[1:])):
        raise ValueError("Overlapping Rockchip resource entries")
    return entries


def patch_resource_dtb(original, candidate, patch_tree, *, allow_grow=False):
    """Replace rk-kernel.dtb and keep the bytes of every other resource entry."""
    data = bytearray(original.read_bytes())
    entries = resource_entries(data)
    kernel = entries.get(b"rk-kernel.dtb")
    if kernel is None:
        raise ValueError("Missing rk-kernel.dtb in Rockchip resource")

    entry, start, end, padded_end, checksum = kernel
    with tempfile.TemporaryDirectory(prefix="resource-dtb-", dir=candidate.parent) as temporary:
        tree = Path(temporary) / "vendor.dtb"
        patched = Path(temporary) / "patched.dtb"
        tree.write_bytes(data[start:end])
        patch_tree(tree, patched)
        replacement = patched.read_bytes()

    if len(replacement) <= end - start:
        data[start:end] = replacement.ljust(end - start, b"\0")
    else:
        if not allow_grow or any(data[end:padded_end]):
            raise ValueError("Patched vendor DTB exceeds its original resource entry")
        new_size = (len(replacement) + RESOURCE_BLOCK - 1) // RESOURCE_BLOCK * RESOURCE_BLOCK
        extra_blocks = (new_size - (padded_end - start)) // RESOURCE_BLOCK
        data[start:padded_end] = replacement.ljust(new_size, b"\0")
        for other_entry, other_start, _, _, _ in entries.values():
            if other_start >= padded_end:
                struct.pack_into("<I", data, other_entry + RESOURCE_ENTRY.size - 8,
                                 other_start // RESOURCE_BLOCK + extra_blocks)
    digest = checksum(replacement).digest()
    hash_offset = entry + RESOURCE_HASH_OFFSET
    data[hash_offset:hash_offset + len(digest)] = digest
    struct.pack_into("<I", data, entry + RESOURCE_ENTRY.size - 4, len(replacement))
    resource_entries(data)
    candidate.write_bytes(data)


def strip_resource_root(source, original, candidate, run):
    """Remove the vendor root target while keeping resource entry locations."""
    def patch_tree(tree, patched):
        restored = patched.with_suffix(".restored.dtb")
        bootargs = read_string(tree, "/chosen", "bootargs")
        args = bootargs.split()
        if [arg for arg in args if arg.startswith("root=")] != [VENDOR_RESOURCE_ROOT]:
            raise ValueError("Unexpected root target in vendor resource DTB")
        args.remove(VENDOR_RESOURCE_ROOT)
        clean_args = " ".join(args)

        shutil.copyfile(tree, patched)
        put = ["fdtput", "-t", "s"]
        run([*put, patched, "/chosen", "bootargs", clean_args])
        if read_string(patched, "/chosen", "bootargs") != clean_args:
            raise ValueError("Failed to remove vendor resource root target")
        shutil.copyfile(patched, restored)
        run([*put, restored, "/chosen", "bootargs", bootargs])
        if canonical_tree(source, tree) != canonical_tree(source, restored):
            raise ValueError("Vendor resource DTB changes extend beyond bootargs")
    patch_resource_dtb(original, candidate, patch_tree)
