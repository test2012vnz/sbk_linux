"""Build and boot the signed Horus recovery fixture under QEMU U-Boot."""

from pathlib import Path
import re
import subprocess
import time


FIT_ADDRESS = "0x44000000"
MACHINE = "virt,gic-version=3,acpi=off"
REJECTION = re.compile(r"(?:Failed to verify required signature|Verification failed|Bad Data Hash)", re.I)


def fit_source(kernel, dtb, initramfs):
    return f'''/dts-v1/;
/ {{
    description = "Horus VMware factory A recovery";
    #address-cells = <1>;
    images {{
        kernel {{
            description = "ARM64 VMware kernel";
            data = /incbin/("{kernel}");
            type = "kernel"; arch = "arm64"; os = "linux"; compression = "none";
            load = <0x40200000>; entry = <0x40200000>;
            hash-1 {{ algo = "sha256"; }};
        }};
        fdt {{
            description = "VMware guest device tree";
            data = /incbin/("{dtb}");
            type = "flat_dt"; arch = "arm64"; compression = "none";
            hash-1 {{ algo = "sha256"; }};
        }};
        ramdisk {{
            description = "Recovery bootstrap and authority";
            data = /incbin/("{initramfs}");
            type = "ramdisk"; arch = "arm64"; os = "linux"; compression = "none";
            hash-1 {{ algo = "sha256"; }};
        }};
    }};
    configurations {{
        default = "conf";
        conf {{
            description = "Horus factory A recovery";
            kernel = "kernel"; fdt = "fdt"; ramdisk = "ramdisk";
            signature-1 {{
                algo = "sha256,rsa2048"; key-name-hint = "recovery";
                sign-images = "kernel", "fdt", "ramdisk";
            }};
        }};
    }};
}};
'''


def invoke(arguments):
    command = list(map(str, arguments))
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=45)
    if result.returncode:
        raise RuntimeError(f"{Path(command[0]).name} exited {result.returncode}:\n{result.stdout.decode(errors='replace')}")
    return result.stdout


def prepare(args, base, devices, initramfs, bootargs, work):
    work.mkdir()
    dtb = work / "guest.dtb"
    control = work / "control.dtb"
    invoke([*base, "-machine", f"{MACHINE},dumpdtb={dtb}", "-bios", args.recovery_uboot, *devices])
    control.write_bytes(dtb.read_bytes())
    invoke(["fdtput", "-t", "s", dtb, "/chosen", "bootargs", bootargs])
    source = work / "recovery.its"
    source.write_text(fit_source(Path(args.kernel).resolve(), dtb.resolve(), initramfs.resolve()))
    fit = work / "recovery.itb"
    (work / "mkimage.log").write_bytes(invoke([args.recovery_mkimage, "-f", source, "-k", args.recovery_keys,
        "-K", control, "-r", fit]))
    if invoke(["fdtget", "-t", "s", control, "/signature/key-recovery", "required"]).strip() != b"conf":
        raise RuntimeError("Recovery key is not required by the U-Boot control device tree")
    return fit, control, source


def firmware_command(args, base, fit, control):
    return [*base, "-machine", MACHINE, "-bios", args.recovery_uboot, "-dtb", control,
            "-device", f"loader,file={fit},addr={FIT_ADDRESS},force-raw=on"]


def boot(command, log, reject=False):
    with log.open("xb") as output, subprocess.Popen(command, stdin=subprocess.PIPE, stdout=output,
                                                    stderr=subprocess.STDOUT) as qemu:
        try:
            deadline = time.monotonic() + 20
            while qemu.poll() is None and time.monotonic() < deadline:
                text = log.read_text(errors="replace")
                if "=>" in text:
                    qemu.stdin.write(f"bootm {FIT_ADDRESS}#conf\n".encode())
                    qemu.stdin.flush()
                    break
                if "Hit any key" in text:
                    qemu.stdin.write(b" ")
                    qemu.stdin.flush()
                time.sleep(0.15)
            else:
                raise RuntimeError(f"Recovery U-Boot prompt unavailable, see {log}")
            if reject:
                deadline = time.monotonic() + 15
                while time.monotonic() < deadline:
                    text = log.read_text(errors="replace")
                    if "Starting kernel" in text:
                        raise RuntimeError(f"Untrusted FIT started a kernel, see {log}")
                    if REJECTION.search(text) and text.rstrip().endswith("=>"):
                        return
                    if qemu.poll() is not None:
                        break
                    time.sleep(0.2)
                raise RuntimeError(f"No U-Boot signature rejection, see {log}")
            if qemu.wait(timeout=460):
                raise RuntimeError(f"Recovery guest failed, see {log}")
        finally:
            if qemu.poll() is None:
                qemu.terminate()
                try:
                    qemu.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    qemu.kill()
