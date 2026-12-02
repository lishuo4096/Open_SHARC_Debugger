"""Build the independent IAP and relocated dual-core APP with MounRiver GCC12.

Uses the exact same per-core entry points as the MounRiver Studio 2 dual-core
solution (Open_SHARC_Debugger.wvsln):
  - IAP/User/main.c  -> sharc_iap     (V3F Bootloader @ 0x08000000)
  - V3F/User/main.c  -> sharc_app_v3f (V3F APP        @ 0x08010000)
  - V5F/User/main.c  -> sharc_app_v5f (V5F APP        @ 0x08020000)

Intermediate outputs go to build/<board>/ (git-ignored). Pass --release vX.Y.Z
to copy clean release binaries and checksums into firmware/<version>/.
"""
import argparse
import hashlib
import json
import shutil
import struct
import subprocess
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL = Path(
    r"C:\MounRiver\MounRiver_Studio2\resources\app\resources\win32\components"
    r"\WCH\Toolchain\RISC-V Embedded GCC12\bin"
)
ARCH = ["-march=rv32imacxw", "-mabi=ilp32"]
COMMON_SHARED = [
    "Common/Core/core_riscv.c",
    "Common/Debug/debug.c",
    "Common/Recovery/recovery.c",
    "Common/Recovery/descriptors.c",
    "Common/Recovery/composite_usb.c",
    "Common/Recovery/boot_controls.c",
]
PERIPH = ["rcc", "gpio", "flash", "pwr", "hsem", "spi", "usart", "exti"]

OUTPUT = Path("build/devkit")
DEVKIT = True
SCOPE_TOGGLE = False
ENABLE_UHSIF = False


def run(args):
    subprocess.run([str(x) for x in args], check=True, cwd=ROOT)


def ihex_segments(segments):
    """Generate a single Intel HEX file from [(base_addr, data_bytes), ...]."""
    lines = []
    old = None

    def record(addr, kind, payload):
        b = bytes([len(payload)]) + struct.pack(">H", addr) + bytes([kind]) + payload
        return ":" + (b + bytes([-sum(b) & 255])).hex().upper()

    for base, data in segments:
        for off in range(0, len(data), 16):
            a = base + off
            high = a >> 16
            if high != old:
                lines.append(record(0, 4, struct.pack(">H", high)))
                old = high
            lines.append(record(a & 65535, 0, data[off : off + 16]))
    return "\n".join(lines + [":00000001FF"]) + "\n"


def ihex(data, base):
    return ihex_segments([(base, data)])


def build(name, core, ld, entry_src, iap=False):
    out = ROOT / OUTPUT / name
    out.mkdir(parents=True, exist_ok=True)

    src = [entry_src] + COMMON_SHARED + [f"Common/Peripheral/src/ch32h417_{n}.c" for n in PERIPH]
    src += [f"{core}/User/system_ch32h417.c", f"{core}/User/ch32h417_it.c"]
    if not iap:
        src += [
            "Common/Recovery/mode_cfg.c",
            "Common/Recovery/cdc_debug.c",
            "Common/Recovery/ws2812_led.c",
            "Common/Common/jtag_spi.c",
            "Common/Common/ice2000_proto.c",
            "Common/Common/usbi_proto.c",
            "Common/Common/usb_glue.c",
        ]
        if ENABLE_UHSIF:
            src += ["Common/Recovery/usbss_trace.c", "Common/Recovery/uhsif_capture.c"]

    inc = [
        ROOT / p
        for p in [
            "Common/Core",
            "Common/Debug",
            "Common/Peripheral/inc",
            "Common/Common",
            "Common/Recovery",
            f"{core}/User",
        ]
    ]
    flags = (
        ARCH
        + [
            "-Os",
            "-g",
            "-std=gnu99",
            "-ffunction-sections",
            "-fdata-sections",
            "-fno-common",
            "-Wall",
            "-Wextra",
            "-Wno-unused-parameter",
            "-Wno-comment",
            "-msmall-data-limit=8",
            "-msave-restore",
            f"-DCore_{core}",
        ]
        + ["-I" + str(p) for p in inc]
    )
    if DEVKIT:
        flags += ["-DICE_DEVKIT_KEYS=1"]
    if ENABLE_UHSIF:
        flags += ["-DICE_ENABLE_USBSS_UHSIF=1"]
    if SCOPE_TOGGLE and not iap:
        flags += ["-DICE_SCOPE_TOGGLE=1"]
    flags += ["-DICE_IAP=1"] if iap else ["-DICE_APP=1"]

    objects = []
    for i, s in enumerate([f"Common/Startup/startup_ch32h417_{core.lower()}.S"] + src):
        obj = out / f"{i:02}_{Path(s).stem}.o"
        run([TOOL / "riscv-wch-elf-gcc.exe", *flags, "-c", ROOT / s, "-o", obj])
        objects.append(obj)
    if not iap and core == "V5F" and ENABLE_UHSIF:
        objects.append(ROOT / "Common/Vendor/UHSIF/ch32h417_uhsif_it.o")

    elf = out / (name + ".elf")
    run(
        [
            TOOL / "riscv-wch-elf-gcc.exe",
            *ARCH,
            "-T",
            ROOT / ld,
            "-nostartfiles",
            "-Wl,--gc-sections",
            f"-Wl,-Map={out / name}.map",
            "-Wl,--print-memory-usage",
            *objects,
            "--specs=nano.specs",
            "--specs=nosys.specs",
            "-lc",
            "-lm",
            "-o",
            elf,
        ]
    )
    for fmt, suffix in [("binary", "bin"), ("ihex", "hex")]:
        run([TOOL / "riscv-wch-elf-objcopy.exe", "-O", fmt, elf, out / (name + "." + suffix)])
    run([TOOL / "riscv-wch-elf-size.exe", elf])
    return (out / (name + ".bin")).read_bytes()


def export_release(out_dir: Path, version: str):
    rel_dir = ROOT / "firmware" / version
    rel_dir.mkdir(parents=True, exist_ok=True)
    app_bin = rel_dir / f"sharc_app_{version}.bin"
    app_hex = rel_dir / f"sharc_app_{version}.hex"
    shutil.copy2(out_dir / "sharc_app.bin", app_bin)
    shutil.copy2(out_dir / "sharc_app.hex", app_hex)

    files = [app_bin, app_hex]
    iap_src = out_dir / "sharc_iap" / "sharc_iap.hex"
    if iap_src.exists():
        iap_dst = rel_dir / "sharc_iap_devkit.hex"
        shutil.copy2(iap_src, iap_dst)
        files.append(iap_dst)

    fi_hex_src = out_dir / "sharc_first_install.hex"
    fi_bin_src = out_dir / "sharc_first_install.bin"
    if fi_hex_src.exists():
        fi_hex_dst = rel_dir / f"sharc_first_install_{version}.hex"
        shutil.copy2(fi_hex_src, fi_hex_dst)
        files.append(fi_hex_dst)
    if fi_bin_src.exists():
        fi_bin_dst = rel_dir / f"sharc_first_install_{version}.bin"
        shutil.copy2(fi_bin_src, fi_bin_dst)
        files.append(fi_bin_dst)

    lines = []
    for f in files:
        data = f.read_bytes()
        sha = hashlib.sha256(data).hexdigest()
        crc = f"{zlib.crc32(data) & 0xFFFFFFFF:08x}"
        lines.append(f"{sha}  {f.name}  (size={len(data)} bytes, crc32={crc})")
    (rel_dir / "checksums.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Release artifacts exported to: {rel_dir.relative_to(ROOT)}")


def main():
    global OUTPUT, DEVKIT, SCOPE_TOGGLE, ENABLE_UHSIF
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", choices=["iap", "app", "all"], default="all")
    ap.add_argument("--board", choices=["devkit", "analyzer"], default="devkit")
    ap.add_argument(
        "--enable-uhsif",
        action="store_true",
        help="Enable USB3.0 trace and UHSIF 100MS/s capture (disabled by default)",
    )
    ap.add_argument(
        "--scope-toggle",
        action="store_true",
        help="All six disconnected JTAG pads become 1kHz GPIO outputs",
    )
    ap.add_argument(
        "--release",
        default="",
        help="Optional release version (e.g. v1.0.1) to export into firmware/<version>/",
    )
    a = ap.parse_args()
    if a.scope_toggle and (a.board != "devkit" or a.only != "app"):
        ap.error("--scope-toggle requires --board devkit --only app")

    SCOPE_TOGGLE = a.scope_toggle
    ENABLE_UHSIF = a.enable_uhsif
    DEVKIT = a.board == "devkit"
    if SCOPE_TOGGLE:
        OUTPUT = Path("build/scope_toggle")
    elif ENABLE_UHSIF:
        OUTPUT = Path(f"build/{a.board}_uhsif")
    else:
        OUTPUT = Path(f"build/{a.board}")

    iap_bin = None
    if a.only in ["iap", "all"]:
        iap_bin = build("sharc_iap", "V3F", "IAP/Ld/Link_iap.ld", "IAP/User/main.c", iap=True)
    if a.only in ["app", "all"]:
        v3 = build("sharc_app_v3f", "V3F", "V3F/Ld/Link_app_v3f.ld", "V3F/User/main.c")
        v5 = build("sharc_app_v5f", "V5F", "V5F/Ld/Link_app_v5f.ld", "V5F/User/main.c")
        assert len(v3) <= 0x10000 and len(v5) <= 0x20000
        image = bytearray(b"\xff" * (0x10000 + len(v5)))
        image[: len(v3)] = v3
        image[0x10000:] = v5
        image += b"\xff" * ((-len(image)) % 4)
        out = ROOT / OUTPUT
        (out / "sharc_app.bin").write_bytes(image)
        (out / "sharc_app.hex").write_text(ihex(image, 0x10000), encoding="ascii")
        header = struct.pack("<6I", 0x50414853, 1, len(image), zlib.crc32(image), 0x10000, 0x20000)
        manifest = header + struct.pack("<2I", zlib.crc32(header), 0x314B4F56)
        (out / "manifest.bin").write_bytes(manifest)
        (out / "manifest.hex").write_text(ihex(manifest, 0x76000), encoding="ascii")
        if iap_bin is not None:
            assert len(iap_bin) <= 0x10000
            fi_hex = ihex_segments([(0x00000, iap_bin), (0x10000, bytes(image)), (0x76000, manifest)])
            (out / "sharc_first_install.hex").write_text(fi_hex, encoding="ascii")
            fi_bin = bytearray(b"\xff" * (0x76000 + len(manifest)))
            fi_bin[: len(iap_bin)] = iap_bin
            fi_bin[0x10000 : 0x10000 + len(image)] = image
            fi_bin[0x76000 : 0x76000 + len(manifest)] = manifest
            (out / "sharc_first_install.bin").write_bytes(fi_bin)
            print(
                "First-Install merged image:",
                len(fi_bin),
                "bytes BIN /",
                len(fi_hex),
                "bytes HEX (IAP + APP + Manifest)",
            )
        (out / "image.json").write_text(
            json.dumps(
                {
                    "length": len(image),
                    "crc32": f"{zlib.crc32(image):08x}",
                    "v3f": 0x10000,
                    "v5f": 0x20000,
                },
                indent=2,
            ),
            encoding="utf-8",
        )
        print("APP package:", len(image), "bytes CRC32", f"{zlib.crc32(image):08x}")
        if a.release:
            export_release(out, a.release)


if __name__ == "__main__":
    main()
