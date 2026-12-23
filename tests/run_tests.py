#!/usr/bin/env python3
"""Zero-dependency automated test suite for SwanOS.

Verifies version macros, disk image and hybrid ISO layout, PE32+ headers and
base relocations, headless QEMU boots (disk image, ISO, and 512 MiB RAM
scaling), kernel self-test invariants over COM1, and live GOP framebuffer
rendering + animation via QEMU monitor screendumps.
"""

from __future__ import annotations

import argparse
import array
from dataclasses import dataclass
import math
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
from typing import Callable, Optional
import uuid
import wave
import zlib


ROOT_DIR = Path(__file__).resolve().parent.parent
VERSION_INC = ROOT_DIR / "src" / "version.inc"
IMAGE_PATH = ROOT_DIR / "build" / "swanos.img"
ISO_PATH = ROOT_DIR / "build" / "swanos.iso"
DATA_IMAGE_PATH = ROOT_DIR / "build" / "data.img"

EXPECTED_IMAGE_SIZE = 16 * 1024 * 1024
EXPECTED_DATA_IMAGE_SIZE = 64 * 1024 * 1024
SWANFS_PART_GUID_LE = uuid.UUID("5357414E-4653-4F53-0001-5357414E4F53").bytes_le
EXPECTED_ENTRY_POINT = 0x1000
EXPECTED_MACHINE_AMD64 = 0x8664
EXPECTED_PE32_PLUS_MAGIC = 0x020B
EXPECTED_SUBSYSTEM_EFI_APP = 10
EXPECTED_HEAP_BASE = 0x0000002000000000
EXPECTED_HEAP_INITIAL_SIZE = 64 * 4096  # 0x40000 (256 KiB)
EXPECTED_BG_RGB = b"\x10\x14\x1c"  # #10141C
GPT_ESP_GUID = "28732ac11ff8d211ba4b00a0c93ec93b"

DEFAULT_OVMF_CODE = "/usr/share/OVMF/OVMF_CODE_4M.fd"
DEFAULT_OVMF_VARS = "/usr/share/OVMF/OVMF_VARS_4M.fd"
FALLBACK_OVMF_CODE = "/usr/share/OVMF/OVMF_CODE.fd"
FALLBACK_OVMF_VARS = "/usr/share/OVMF/OVMF_VARS.fd"

IMAGE_REL_BASED_ABSOLUTE = 0
IMAGE_REL_BASED_DIR64 = 10

FAILURE_PATTERNS = (
    "CPU EXCEPTION",
    "System halted.",
    "FAILED",
    "init failed",
)


class TestFailure(Exception):
    """Raised when a test assertion fails."""


@dataclass
class TestResult:
    name: str
    status: str  # "PASS", "FAIL", "SKIP"
    duration: float
    detail: str = ""


@dataclass
class VersionInfo:
    version: str
    major: int
    minor: int
    patch: int


@dataclass
class BootMetrics:
    fb_front: int
    fb_back: int
    mmap_base: int
    mmap_size: int
    mmap_desc: int
    mmap_ver: int
    pmm_bitmap: int
    pmm_total: int
    pmm_free: int
    pmm_used: int
    vmm_pml4: int
    vmm_pt: int
    vmm_mapped: int
    cxx_free: int
    cxx_mapped: int
    heap_base: int
    heap_mapped: int
    heap_free: int
    rtc_iso: str
    rtc_century_reg: int
    irq_ticks: int
    serial_log: str


def run_cmd(args: list[str], check: bool = True) -> subprocess.CompletedProcess[str]:
    try:
        proc = subprocess.run(
            args,
            capture_output=True,
            text=True,
            check=False,
        )
    except FileNotFoundError as exc:
        raise TestFailure(f"required tool not found: {args[0]}") from exc
    if check and proc.returncode != 0:
        output = (proc.stdout + "\n" + proc.stderr).strip()
        raise TestFailure(f"command failed ({proc.returncode}): {' '.join(args)}\n{output}")
    return proc


def resolve_ovmf_paths(code_arg: Optional[str], vars_arg: Optional[str]) -> tuple[Path, Path]:
    if code_arg:
        code_path = Path(code_arg)
    elif Path(DEFAULT_OVMF_CODE).exists():
        code_path = Path(DEFAULT_OVMF_CODE)
    else:
        code_path = Path(FALLBACK_OVMF_CODE)

    if vars_arg:
        vars_path = Path(vars_arg)
    elif Path(DEFAULT_OVMF_VARS).exists():
        vars_path = Path(DEFAULT_OVMF_VARS)
    else:
        vars_path = Path(FALLBACK_OVMF_VARS)

    if not code_path.is_file():
        raise TestFailure(f"OVMF code firmware not found: {code_path}")
    if not vars_path.is_file():
        raise TestFailure(f"OVMF vars firmware not found: {vars_path}")
    return code_path, vars_path


# ---------------------------------------------------------------------------
# Static artifact tests
# ---------------------------------------------------------------------------

def test_version_macros() -> tuple[VersionInfo, str]:
    if not VERSION_INC.is_file():
        raise TestFailure(f"missing {VERSION_INC}")

    text = VERSION_INC.read_text(encoding="utf-8")
    ver_match = re.search(
        r'^\s*%define\s+SWANOS_VERSION\s+"(\d+\.\d+\.\d+)"\s*$',
        text,
        re.MULTILINE,
    )
    if not ver_match:
        raise TestFailure("could not parse SWANOS_VERSION from src/version.inc")
    version_str = ver_match.group(1)

    parts: dict[str, int] = {}
    for key in ("MAJOR", "MINOR", "PATCH"):
        m = re.search(
            rf"^\s*%define\s+SWANOS_VERSION_{key}\s+(\d+)\s*$",
            text,
            re.MULTILINE,
        )
        if not m:
            raise TestFailure(f"could not parse SWANOS_VERSION_{key} from src/version.inc")
        parts[key] = int(m.group(1))

    composed = f"{parts['MAJOR']}.{parts['MINOR']}.{parts['PATCH']}"
    if composed != version_str:
        raise TestFailure(
            f"MAJOR/MINOR/PATCH ({composed}) != SWANOS_VERSION ({version_str})"
        )

    info = VersionInfo(
        version=version_str,
        major=parts["MAJOR"],
        minor=parts["MINOR"],
        patch=parts["PATCH"],
    )
    return info, f"v{info.version}"


def test_disk_image() -> str:
    if not IMAGE_PATH.is_file():
        raise TestFailure(f"missing {IMAGE_PATH}")

    size = IMAGE_PATH.stat().st_size
    if size != EXPECTED_IMAGE_SIZE:
        raise TestFailure(
            f"unexpected image size: {size} bytes (expected {EXPECTED_IMAGE_SIZE})"
        )

    proc = run_cmd(["mdir", "-i", str(IMAGE_PATH), "::/EFI/BOOT"])
    if "BOOTX64" not in proc.stdout.upper():
        raise TestFailure(f"BOOTX64.EFI not found in ::/EFI/BOOT:\n{proc.stdout}")

    return f"{size:,} bytes, BOOTX64.EFI present"


def test_hybrid_iso() -> str:
    if not ISO_PATH.is_file():
        raise TestFailure(f"missing {ISO_PATH}")
    if not IMAGE_PATH.is_file():
        raise TestFailure(f"missing {IMAGE_PATH} for size comparison")

    img_size = IMAGE_PATH.stat().st_size
    iso_size = ISO_PATH.stat().st_size
    if iso_size <= img_size:
        raise TestFailure(
            f"unexpected ISO size: {iso_size} bytes (expected > {img_size})"
        )

    report = run_cmd(
        [
            "xorriso",
            "-indev",
            str(ISO_PATH),
            "-report_el_torito",
            "plain",
            "-report_system_area",
            "plain",
        ]
    )
    combined = report.stdout + "\n" + report.stderr
    if not re.search(r"El Torito boot img.*UEFI", combined):
        raise TestFailure("missing El Torito UEFI boot image entry in ISO")
    if not re.search(
        rf"GPT type GUID.*{GPT_ESP_GUID}",
        combined,
        re.IGNORECASE,
    ):
        raise TestFailure(f"missing GPT EFI System Partition GUID ({GPT_ESP_GUID})")

    listing = run_cmd(["xorriso", "-indev", str(ISO_PATH), "-ls", "/EFI/BOOT"])
    if "BOOTX64.EFI" not in (listing.stdout + "\n" + listing.stderr):
        raise TestFailure("missing /EFI/BOOT/BOOTX64.EFI in ISO")

    return f"{iso_size:,} bytes, El Torito UEFI + GPT ESP"


def _crc32c(data: bytes) -> int:
    poly = 0x82F63B78
    c = 0xFFFFFFFF
    for b in data:
        c ^= b
        for _ in range(8):
            c = (poly ^ (c >> 1)) if (c & 1) else (c >> 1)
    return (c ^ 0xFFFFFFFF) & 0xFFFFFFFF


def test_data_image() -> str:
    if not DATA_IMAGE_PATH.is_file():
        raise TestFailure(f"missing {DATA_IMAGE_PATH}")
    size = DATA_IMAGE_PATH.stat().st_size
    if size != EXPECTED_DATA_IMAGE_SIZE:
        raise TestFailure(
            f"unexpected data image size: {size} bytes (expected {EXPECTED_DATA_IMAGE_SIZE})"
        )
    data = DATA_IMAGE_PATH.read_bytes()

    # Protective MBR
    if struct.unpack_from("<H", data, 510)[0] != 0xAA55:
        raise TestFailure("data.img missing MBR 0xAA55 signature")
    if data[446 + 4] != 0xEE:
        raise TestFailure("data.img missing GPT protective partition type 0xEE")

    # Primary & backup GPT header checks
    def _verify_gpt(hdr_lba: int) -> tuple[int, int, int, int]:
        off = hdr_lba * 512
        hdr = bytearray(data[off : off + 92])
        if hdr[:8] != b"EFI PART":
            raise TestFailure(f"invalid GPT signature at LBA {hdr_lba}")
        saved_crc = struct.unpack_from("<I", hdr, 16)[0]
        struct.pack_into("<I", hdr, 16, 0)
        if (zlib.crc32(bytes(hdr)) & 0xFFFFFFFF) != saved_crc:
            raise TestFailure(f"GPT header CRC32 mismatch at LBA {hdr_lba}")
        part_lba, nent, esz, pcrc = struct.unpack_from("<QIII", hdr, 72)
        arr = data[part_lba * 512 : part_lba * 512 + nent * esz]
        if (zlib.crc32(arr) & 0xFFFFFFFF) != pcrc:
            raise TestFailure(f"GPT partition array CRC32 mismatch at LBA {hdr_lba}")
        tguid = arr[:16]
        if tguid != SWANFS_PART_GUID_LE:
            raise TestFailure("GPT partition 1 does not have SwanFS type GUID")
        first_lba, last_lba = struct.unpack_from("<QQ", arr, 32)
        return first_lba, last_lba, part_lba, nent

    total_secs = size // 512
    p_first, p_last, _, _ = _verify_gpt(1)
    b_first, b_last, _, _ = _verify_gpt(total_secs - 1)
    if (p_first, p_last) != (b_first, b_last):
        raise TestFailure("primary and backup GPT partition bounds disagree")

    # SwanFS primary + backup superblock checks
    part_off = p_first * 512
    part_len = (p_last - p_first + 1) * 512
    total_blks = part_len // 4096

    def _verify_sb(blk_idx: int) -> tuple[int, int, int]:
        sb = bytearray(data[part_off + blk_idx * 4096 : part_off + (blk_idx + 1) * 4096])
        if sb[:8] != b"SWANFS01":
            raise TestFailure(f"bad SwanFS magic at block {blk_idx}")
        ver, bsz = struct.unpack_from("<II", sb, 8)
        if ver != 1 or bsz != 4096:
            raise TestFailure(f"unexpected SwanFS version/block_size: {ver}/{bsz}")
        saved_crc = struct.unpack_from("<I", sb, 0x7C)[0]
        struct.pack_into("<I", sb, 0x7C, 0)
        if _crc32c(bytes(sb)) != saved_crc:
            raise TestFailure(f"SwanFS superblock CRC32C mismatch at block {blk_idx}")
        inode_start, inode_blocks, data_start = struct.unpack_from("<QQQ", sb, 0x38)
        return inode_start, inode_blocks, data_start

    istart, _, _ = _verify_sb(0)
    _verify_sb(total_blks - 1)

    # Check seeded root directory entries
    root_ino_off = part_off + istart * 4096 + 128  # inode 1
    root_blk = struct.unpack_from("<Q", data, root_ino_off + 0x40)[0]
    root_off = part_off + root_blk * 4096
    names: set[str] = set()
    for i in range(32):
        ent = data[root_off + i * 128 : root_off + (i + 1) * 128]
        ino, _, _, nlen = struct.unpack_from("<IIIB", ent, 0)
        if ino != 0:
            names.add(ent[13 : 13 + nlen].decode("ascii", errors="replace"))
    for req in ("WELCOME.TXT", "DOCS", "NOTES.TXT"):
        if req not in names:
            raise TestFailure(f"seeded entry {req!r} missing from SwanFS root: {sorted(names)}")

    return f"{size:,} bytes, GPT+SwanFS CRC OK, seeded={sorted(names)}"


def rva_to_file_offset(
    rva: int,
    size: int,
    sections: list[tuple[str, int, int, int, int]],
) -> int:
    for name, virt_addr, virt_size, raw_ptr, raw_size in sections:
        span = max(virt_size, raw_size)
        if virt_addr <= rva and rva + size <= virt_addr + span:
            offset = raw_ptr + (rva - virt_addr)
            if rva - virt_addr + size <= raw_size:
                return offset
            raise TestFailure(
                f"RVA 0x{rva:X}..0x{rva + size:X} extends past raw data of section {name}"
            )
    raise TestFailure(f"RVA 0x{rva:X} (size 0x{size:X}) does not map to any PE section")


def parse_pe_relocations(
    data: bytes,
    reloc_rva: int,
    reloc_size: int,
    size_of_image: int,
    sections: list[tuple[str, int, int, int, int]],
) -> tuple[int, int]:
    if reloc_rva == 0 or reloc_size < 8:
        raise TestFailure(
            f"base relocation directory missing or empty (RVA=0x{reloc_rva:X}, size={reloc_size})"
        )

    base_off = rva_to_file_offset(reloc_rva, reloc_size, sections)
    if base_off + reloc_size > len(data):
        raise TestFailure("base relocation table extends past end of file")

    pos = base_off
    end = base_off + reloc_size
    dir64_count = 0
    block_count = 0

    while pos < end:
        if pos + 8 > end:
            raise TestFailure("truncated IMAGE_BASE_RELOCATION block header")
        page_rva, block_size = struct.unpack_from("<II", data, pos)
        if block_size < 8 or (block_size % 2) != 0:
            raise TestFailure(
                f"invalid relocation block size {block_size} at offset 0x{pos:X}"
            )
        if pos + block_size > end:
            raise TestFailure(
                f"relocation block at 0x{pos:X} overruns directory size {reloc_size}"
            )

        entry_count = (block_size - 8) // 2
        for i in range(entry_count):
            entry = struct.unpack_from("<H", data, pos + 8 + i * 2)[0]
            rel_type = entry >> 12
            rel_off = entry & 0x0FFF
            if rel_type == IMAGE_REL_BASED_ABSOLUTE:
                continue
            if rel_type == IMAGE_REL_BASED_DIR64:
                target_rva = page_rva + rel_off
                if target_rva + 8 > size_of_image:
                    raise TestFailure(
                        f"DIR64 relocation target RVA 0x{target_rva:X} outside SizeOfImage 0x{size_of_image:X}"
                    )
                dir64_count += 1
            else:
                raise TestFailure(
                    f"unexpected relocation type {rel_type} in block for page 0x{page_rva:X}"
                )

        pos += block_size
        block_count += 1

    if dir64_count == 0:
        raise TestFailure("base relocation table contains zero DIR64 entries")

    return block_count, dir64_count


def test_pe32_headers(version: VersionInfo) -> str:
    with tempfile.TemporaryDirectory(prefix="swanos-pe-") as tmp:
        efi_path = Path(tmp) / "BOOTX64.EFI"
        run_cmd(["mcopy", "-o", "-i", str(IMAGE_PATH), "::/EFI/BOOT/BOOTX64.EFI", str(efi_path)])
        data = efi_path.read_bytes()

    if len(data) < 0x40 or data[:2] != b"MZ":
        raise TestFailure("invalid DOS MZ signature")

    pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_offset + 24 > len(data) or data[pe_offset : pe_offset + 4] != b"PE\x00\x00":
        raise TestFailure("invalid PE signature")

    machine, num_sections = struct.unpack_from("<HH", data, pe_offset + 4)
    opt_header_size = struct.unpack_from("<H", data, pe_offset + 20)[0]
    if machine != EXPECTED_MACHINE_AMD64:
        raise TestFailure(f"unexpected Machine: 0x{machine:04X} (expected 0x8664)")

    opt = pe_offset + 24
    if opt + opt_header_size > len(data) or opt_header_size < 112:
        raise TestFailure("truncated PE32+ optional header")

    magic = struct.unpack_from("<H", data, opt)[0]
    if magic != EXPECTED_PE32_PLUS_MAGIC:
        raise TestFailure(f"unexpected optional header Magic: 0x{magic:04X} (expected 0x020B)")

    entry_point = struct.unpack_from("<I", data, opt + 16)[0]
    if entry_point != EXPECTED_ENTRY_POINT:
        raise TestFailure(
            f"unexpected AddressOfEntryPoint: 0x{entry_point:X} (expected 0x{EXPECTED_ENTRY_POINT:X})"
        )

    img_major, img_minor = struct.unpack_from("<HH", data, opt + 44)
    if (img_major, img_minor) != (version.major, version.minor):
        raise TestFailure(
            f"ImageVersion {img_major}.{img_minor} != expected {version.major}.{version.minor}"
        )

    size_of_image = struct.unpack_from("<I", data, opt + 56)[0]
    subsystem = struct.unpack_from("<H", data, opt + 68)[0]
    if subsystem != EXPECTED_SUBSYSTEM_EFI_APP:
        raise TestFailure(
            f"unexpected Subsystem: {subsystem} (expected {EXPECTED_SUBSYSTEM_EFI_APP})"
        )

    num_rva_and_sizes = struct.unpack_from("<I", data, opt + 108)[0]
    if num_rva_and_sizes <= 5 or opt + 112 + 6 * 8 > opt + opt_header_size:
        raise TestFailure("PE32+ optional header missing Base Relocation data directory (index 5)")

    reloc_rva, reloc_size = struct.unpack_from("<II", data, opt + 112 + 5 * 8)

    sec_table = opt + opt_header_size
    if sec_table + num_sections * 40 > len(data):
        raise TestFailure("truncated PE section header table")

    sections: list[tuple[str, int, int, int, int]] = []
    for i in range(num_sections):
        off = sec_table + i * 40
        raw_name = data[off : off + 8].split(b"\x00", 1)[0].decode("ascii", errors="replace")
        virt_size, virt_addr, raw_size, raw_ptr = struct.unpack_from("<IIII", data, off + 8)
        sections.append((raw_name, virt_addr, virt_size, raw_ptr, raw_size))

    blocks, dir64_count = parse_pe_relocations(
        data, reloc_rva, reloc_size, size_of_image, sections
    )
    return (
        f"{len(data):,} bytes, EP=0x{entry_point:X}, v{img_major}.{img_minor}, "
        f".reloc={dir64_count} DIR64 in {blocks} block(s)"
    )


# ---------------------------------------------------------------------------
# Serial log parsing & QEMU management
# ---------------------------------------------------------------------------

def check_serial_failures(log: str) -> None:
    for pattern in FAILURE_PATTERNS:
        if pattern in log:
            raise TestFailure(f"failure marker {pattern!r} detected in COM1 log")


def parse_and_verify_boot_log(log: str, expected_version: str) -> BootMetrics:
    check_serial_failures(log)

    patterns: list[tuple[str, str]] = [
        ("banner", rf"SwanOS v{re.escape(expected_version)}\b"),
        ("serial", r"serial: COM1 ready \(115200 8N1\)"),
        ("fb", r"fb: front=(0x[0-9A-Fa-f]+) back=(0x[0-9A-Fa-f]+)"),
        (
            "mmap",
            r"mmap: base=(0x[0-9A-Fa-f]+) size=(0x[0-9A-Fa-f]+) "
            r"desc=(0x[0-9A-Fa-f]+) ver=(0x[0-9A-Fa-f]+)",
        ),
        ("gdt", r"gdt: loaded \(TSS/IST1 ready\)"),
        ("idt", r"idt: loaded \(256 vectors\)"),
        (
            "pmm",
            r"pmm: bitmap=(0x[0-9A-Fa-f]+) total=(0x[0-9A-Fa-f]+) "
            r"free=(0x[0-9A-Fa-f]+) used=(0x[0-9A-Fa-f]+)",
        ),
        ("pmm_ok", r"pmm: self-test OK"),
        (
            "vmm",
            r"vmm: pml4=(0x[0-9A-Fa-f]+) pt=(0x[0-9A-Fa-f]+) mapped=(0x[0-9A-Fa-f]+)",
        ),
        ("vmm_ok", r"vmm: self-test OK"),
        ("cxx", r"cxx: C/C\+\+ runtime online"),
        ("cxx_stats", r"cxx: free=(0x[0-9A-Fa-f]+) mapped=(0x[0-9A-Fa-f]+)"),
        (
            "heap",
            r"heap: base=(0x[0-9A-Fa-f]+) mapped=(0x[0-9A-Fa-f]+) free=(0x[0-9A-Fa-f]+)",
        ),
        ("heap_ok", r"heap: self-test OK"),
        ("ps2", r"ps2: keyboard OK, mouse OK"),
        (
            "rtc",
            r"rtc: (\d{4})-(\d{2})-(\d{2}) (\d{2}):(\d{2}):(\d{2}) "
            r"UTC \(century=(0x[0-9A-Fa-f]+), irq8=UIE\)",
        ),
        ("irq_init", r"irq: PIC remapped \(0x20-0x2F\), PIT Ch0 100 Hz, sti OK"),
        ("irq_ok", r"irq: ticks=(0x[0-9A-Fa-f]+) self-test OK"),
        ("audio", r"audio: AC97 (ready \(48000 Hz 16-bit stereo\)|not found)"),
        ("storage", r"storage: blk=(\d+) ahci=(\d+) nvme=(\d+) ide=(\d+) usb=(\d+)"),
        ("vfs", r"vfs: C=(\S+) B=(\S+) R=ramfs V=devfs"),
        ("fs_ok", r"fs: self-test OK"),
        ("gui", r"gui: desktop ready"),
    ]

    cursor = 0
    captured: dict[str, re.Match[str]] = {}
    for name, regex in patterns:
        match = re.search(regex, log[cursor:])
        if not match:
            raise TestFailure(f"missing or out-of-order serial marker '{name}' ({regex})")
        captured[name] = match
        cursor += match.end()

    fb_front = int(captured["fb"].group(1), 16)
    fb_back = int(captured["fb"].group(2), 16)
    if fb_front == 0 or fb_back == 0:
        raise TestFailure(f"invalid framebuffer addresses: front=0x{fb_front:X}, back=0x{fb_back:X}")

    mmap_base = int(captured["mmap"].group(1), 16)
    mmap_size = int(captured["mmap"].group(2), 16)
    mmap_desc = int(captured["mmap"].group(3), 16)
    mmap_ver = int(captured["mmap"].group(4), 16)
    if mmap_size == 0 or mmap_desc < 40:
        raise TestFailure(f"invalid memory map: size=0x{mmap_size:X}, desc={mmap_desc}")

    pmm_bitmap = int(captured["pmm"].group(1), 16)
    pmm_total = int(captured["pmm"].group(2), 16)
    pmm_free = int(captured["pmm"].group(3), 16)
    pmm_used = int(captured["pmm"].group(4), 16)
    if pmm_bitmap == 0 or pmm_total == 0 or pmm_free == 0:
        raise TestFailure(
            f"invalid PMM stats: bitmap=0x{pmm_bitmap:X}, total=0x{pmm_total:X}, free=0x{pmm_free:X}"
        )
    if pmm_free + pmm_used != pmm_total:
        raise TestFailure(
            f"PMM accounting mismatch: free (0x{pmm_free:X}) + used (0x{pmm_used:X}) != total (0x{pmm_total:X})"
        )

    vmm_pml4 = int(captured["vmm"].group(1), 16)
    vmm_pt = int(captured["vmm"].group(2), 16)
    vmm_mapped = int(captured["vmm"].group(3), 16)
    if vmm_pml4 == 0 or vmm_pt == 0 or vmm_mapped == 0:
        raise TestFailure(
            f"invalid VMM stats: pml4=0x{vmm_pml4:X}, pt=0x{vmm_pt:X}, mapped=0x{vmm_mapped:X}"
        )

    cxx_free = int(captured["cxx_stats"].group(1), 16)
    cxx_mapped = int(captured["cxx_stats"].group(2), 16)
    if cxx_mapped != vmm_mapped:
        raise TestFailure(
            f"cxx.mapped (0x{cxx_mapped:X}) != vmm.mapped (0x{vmm_mapped:X})"
        )
    if not (0 < cxx_free < pmm_free):
        raise TestFailure(
            f"expected 0 < cxx.free (0x{cxx_free:X}) < pmm.free (0x{pmm_free:X})"
        )

    heap_base = int(captured["heap"].group(1), 16)
    heap_mapped = int(captured["heap"].group(2), 16)
    heap_free = int(captured["heap"].group(3), 16)
    if heap_base != EXPECTED_HEAP_BASE:
        raise TestFailure(
            f"unexpected heap base: 0x{heap_base:X} (expected 0x{EXPECTED_HEAP_BASE:X})"
        )
    if heap_mapped != EXPECTED_HEAP_INITIAL_SIZE:
        raise TestFailure(
            f"unexpected initial heap size: 0x{heap_mapped:X} (expected 0x{EXPECTED_HEAP_INITIAL_SIZE:X})"
        )
    if not (0 < heap_free < heap_mapped):
        raise TestFailure(
            f"expected 0 < heap.free (0x{heap_free:X}) < heap.mapped (0x{heap_mapped:X})"
        )

    rtc_year = int(captured["rtc"].group(1))
    rtc_month = int(captured["rtc"].group(2))
    rtc_day = int(captured["rtc"].group(3))
    rtc_hour = int(captured["rtc"].group(4))
    rtc_min = int(captured["rtc"].group(5))
    rtc_sec = int(captured["rtc"].group(6))
    rtc_century_reg = int(captured["rtc"].group(7), 16)
    if not (1970 <= rtc_year <= 2099):
        raise TestFailure(f"RTC year out of range: {rtc_year}")
    if not (1 <= rtc_month <= 12):
        raise TestFailure(f"RTC month out of range: {rtc_month}")
    if not (1 <= rtc_day <= 31):
        raise TestFailure(f"RTC day out of range: {rtc_day}")
    if not (0 <= rtc_hour <= 23):
        raise TestFailure(f"RTC hour out of range: {rtc_hour}")
    if not (0 <= rtc_min <= 59):
        raise TestFailure(f"RTC minute out of range: {rtc_min}")
    if not (0 <= rtc_sec <= 59):
        raise TestFailure(f"RTC second out of range: {rtc_sec}")
    if not (0x00 <= rtc_century_reg <= 0x7F):
        raise TestFailure(f"RTC century register out of range: 0x{rtc_century_reg:X}")
    rtc_iso = (
        f"{rtc_year:04d}-{rtc_month:02d}-{rtc_day:02d} "
        f"{rtc_hour:02d}:{rtc_min:02d}:{rtc_sec:02d}"
    )

    irq_ticks = int(captured["irq_ok"].group(1), 16)
    if irq_ticks < 3:
        raise TestFailure(f"expected irq_ticks >= 3, got {irq_ticks}")

    return BootMetrics(
        fb_front=fb_front,
        fb_back=fb_back,
        mmap_base=mmap_base,
        mmap_size=mmap_size,
        mmap_desc=mmap_desc,
        mmap_ver=mmap_ver,
        pmm_bitmap=pmm_bitmap,
        pmm_total=pmm_total,
        pmm_free=pmm_free,
        pmm_used=pmm_used,
        vmm_pml4=vmm_pml4,
        vmm_pt=vmm_pt,
        vmm_mapped=vmm_mapped,
        cxx_free=cxx_free,
        cxx_mapped=cxx_mapped,
        heap_base=heap_base,
        heap_mapped=heap_mapped,
        heap_free=heap_free,
        rtc_iso=rtc_iso,
        rtc_century_reg=rtc_century_reg,
        irq_ticks=irq_ticks,
        serial_log=log,
    )


class QemuSession:
    """Manages a single headless QEMU process and its temp files."""

    def __init__(
        self,
        *,
        drive_path: Path,
        is_iso: bool,
        memory_mb: int,
        ovmf_code: Path,
        ovmf_vars: Path,
        enable_monitor: bool = False,
        enable_audio_wav: bool = False,
        extra_args: Optional[list[str]] = None,
        machine: str = "q35",
    ) -> None:
        self.drive_path = drive_path
        self.is_iso = is_iso
        self.memory_mb = memory_mb
        self.ovmf_code = ovmf_code
        self.ovmf_vars = ovmf_vars
        self.enable_monitor = enable_monitor
        self.enable_audio_wav = enable_audio_wav
        self.extra_args = extra_args or []
        self.machine = machine

        self.tmp_dir: Optional[Path] = None
        self.serial_path: Optional[Path] = None
        self.monitor_sock: Optional[Path] = None
        self.wav_path: Optional[Path] = None
        self.stderr_path: Optional[Path] = None
        self.proc: Optional[subprocess.Popen[bytes]] = None
        self._stderr_file = None

    def __enter__(self) -> "QemuSession":
        self.tmp_dir = Path(tempfile.mkdtemp(prefix="swanos-test-"))
        self.serial_path = self.tmp_dir / "serial.log"
        self.stderr_path = self.tmp_dir / "qemu.err"
        vars_copy = self.tmp_dir / "OVMF_VARS.fd"
        shutil.copy2(self.ovmf_vars, vars_copy)

        if self.is_iso:
            drive_arg = f"format=raw,media=cdrom,readonly=on,file={self.drive_path}"
        else:
            drive_arg = f"format=raw,file={self.drive_path}"

        cmd = [
            "qemu-system-x86_64",
            "-machine", self.machine,
            "-m", f"{self.memory_mb}M",
            "-net", "none",
            "-display", "none",
            "-drive", f"if=pflash,format=raw,readonly=on,file={self.ovmf_code}",
            "-drive", f"if=pflash,format=raw,file={vars_copy}",
            "-drive", drive_arg,
            "-serial", f"file:{self.serial_path}",
        ]

        if self.enable_monitor:
            self.monitor_sock = self.tmp_dir / "m.sock"
            cmd.extend(["-monitor", f"unix:{self.monitor_sock},server,nowait"])

        if self.enable_audio_wav:
            self.wav_path = self.tmp_dir / "out.wav"
            cmd.extend([
                "-device", "AC97,audiodev=snd0",
                "-audiodev", f"wav,id=snd0,path={self.wav_path}",
            ])

        if self.extra_args:
            cmd.extend(self.extra_args)

        self._stderr_file = open(self.stderr_path, "wb")
        try:
            self.proc = subprocess.Popen(
                cmd,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=self._stderr_file,
            )
        except Exception:
            self.close()
            raise
        return self

    def read_serial(self) -> str:
        if not self.serial_path or not self.serial_path.exists():
            return ""
        return self.serial_path.read_text(encoding="utf-8", errors="replace")

    def read_stderr(self) -> str:
        if not self.stderr_path or not self.stderr_path.exists():
            return ""
        return self.stderr_path.read_text(encoding="utf-8", errors="replace").strip()

    def wait_for_boot(self, timeout_sec: float) -> str:
        deadline = time.monotonic() + timeout_sec
        while time.monotonic() < deadline:
            log = self.read_serial()
            check_serial_failures(log)
            if "gui: desktop ready" in log:
                return log
            if self.proc is not None and self.proc.poll() is not None:
                err = self.read_stderr()
                raise TestFailure(
                    f"QEMU exited early with code {self.proc.returncode}"
                    + (f": {err}" if err else "")
                )
            time.sleep(0.05)

        log = self.read_serial()
        raise TestFailure(
            f"timed out after {timeout_sec:.1f}s waiting for 'gui: desktop ready' "
            f"(captured {len(log)} serial bytes)"
        )

    def wait_for_monitor_socket(self, timeout_sec: float = 5.0) -> Path:
        if not self.monitor_sock:
            raise TestFailure("monitor socket was not enabled for this QEMU session")
        deadline = time.monotonic() + timeout_sec
        while time.monotonic() < deadline:
            if self.monitor_sock.exists():
                return self.monitor_sock
            time.sleep(0.02)
        raise TestFailure("timed out waiting for QEMU monitor socket")

    def close_process(self) -> None:
        if self.proc is not None:
            if self.proc.poll() is None:
                self.proc.terminate()
                try:
                    self.proc.wait(timeout=3.0)
                except subprocess.TimeoutExpired:
                    self.proc.kill()
                    self.proc.wait(timeout=3.0)
            self.proc = None

        if self._stderr_file is not None:
            try:
                self._stderr_file.close()
            finally:
                self._stderr_file = None

    def close(self) -> None:
        self.close_process()
        if self.tmp_dir is not None:
            shutil.rmtree(self.tmp_dir, ignore_errors=True)
            self.tmp_dir = None

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()


def _recv_until_prompt(sock: socket.socket, timeout_sec: float = 5.0) -> str:
    sock.settimeout(timeout_sec)
    chunks: list[bytes] = []
    while True:
        data = sock.recv(4096)
        if not data:
            break
        chunks.append(data)
        text = b"".join(chunks).decode("utf-8", errors="replace")
        if text.endswith("(qemu) "):
            return text
    return b"".join(chunks).decode("utf-8", errors="replace")


def qemu_screendump(session: QemuSession, out_paths: list[Path], delay_sec: float = 0.4) -> None:
    sock_path = session.wait_for_monitor_socket()
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(5.0)
        sock.connect(str(sock_path))
        _recv_until_prompt(sock)
        for idx, path in enumerate(out_paths):
            if idx > 0:
                time.sleep(delay_sec)
            cmd = f"screendump {path}\n".encode("utf-8")
            sock.sendall(cmd)
            reply = _recv_until_prompt(sock, timeout_sec=10.0)
            if "Error" in reply or "error:" in reply.lower():
                raise TestFailure(f"QEMU screendump failed: {reply.strip()}")


def _char_to_sendkey(ch: str) -> str:
    special = {
        " ": "spc",
        ":": "shift-semicolon",
        "\\": "backslash",
        ".": "dot",
        "-": "minus",
        "_": "shift-minus",
        "/": "slash",
        "\n": "ret",
    }
    if ch in special:
        return special[ch]
    if "A" <= ch <= "Z":
        return f"shift-{ch.lower()}"
    return ch


def qemu_type_line(session: QemuSession, text: str) -> None:
    cmds = [f"sendkey {_char_to_sendkey(ch)}" for ch in text]
    cmds.append("sendkey ret")
    qemu_send_monitor_commands(session, cmds)


def qemu_send_monitor_commands(session: QemuSession, commands: list[str]) -> None:
    sock_path = session.wait_for_monitor_socket()
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(5.0)
        sock.connect(str(sock_path))
        _recv_until_prompt(sock)
        for cmd in commands:
            sock.sendall(f"{cmd}\n".encode("utf-8"))
            reply = _recv_until_prompt(sock, timeout_sec=5.0)
            if "Error" in reply or "error:" in reply.lower() or "unknown command" in reply.lower():
                raise TestFailure(f"QEMU monitor command {cmd!r} failed: {reply.strip()}")


def verify_ps2_live_input(session: QemuSession, screen_w: int = 1280, screen_h: int = 800) -> str:
    qemu_send_monitor_commands(
        session,
        [
            "sendkey a",
            "sendkey shift-b",
            "mouse_move 40 20",
        ],
    )

    center_x = screen_w // 2
    center_y = screen_h // 2

    deadline = time.monotonic() + 2.0
    key_a = False
    key_shift_b = False
    mouse_xy: Optional[tuple[int, int, int]] = None

    while time.monotonic() < deadline:
        log = session.read_serial()
        check_serial_failures(log)

        if re.search(r"input: key=0x[0-9A-Fa-f]+ ch=a mod=0x0+\b", log):
            key_a = True
        if re.search(r"input: key=0x[0-9A-Fa-f]+ ch=B mod=0x0*1\b", log):
            key_shift_b = True

        for m in re.finditer(
            r"input: mouse x=(0x[0-9A-Fa-f]+) y=(0x[0-9A-Fa-f]+) btn=(0x[0-9A-Fa-f]+)",
            log,
        ):
            mx = int(m.group(1), 16)
            my = int(m.group(2), 16)
            btn = int(m.group(3), 16)
            if (mx, my) != (center_x, center_y) and (mx != 0 or my != 0):
                mouse_xy = (mx, my, btn)

        if key_a and key_shift_b and mouse_xy is not None:
            return f"key 'a', 'B' (shift), mouse ({mouse_xy[0]}, {mouse_xy[1]})"
        time.sleep(0.05)

    missing: list[str] = []
    if not key_a:
        missing.append("key 'a'")
    if not key_shift_b:
        missing.append("key 'B' (shift)")
    if mouse_xy is None:
        missing.append(f"mouse move away from ({center_x}, {center_y})")
    raise TestFailure(f"timed out waiting for PS/2 input events: {', '.join(missing)}")


# ---------------------------------------------------------------------------
# PPM (P6) parsing & framebuffer verification
# ---------------------------------------------------------------------------

def parse_ppm_p6(data: bytes) -> tuple[int, int, bytes]:
    idx = 0
    length = len(data)
    tokens: list[bytes] = []

    while len(tokens) < 4:
        while idx < length and data[idx : idx + 1] in (b" ", b"\t", b"\r", b"\n"):
            idx += 1
        if idx >= length:
            raise TestFailure("unexpected EOF while parsing PPM header")
        if data[idx : idx + 1] == b"#":
            while idx < length and data[idx : idx + 1] not in (b"\n", b"\r"):
                idx += 1
            continue
        start = idx
        while idx < length and data[idx : idx + 1] not in (b" ", b"\t", b"\r", b"\n", b"#"):
            idx += 1
        tokens.append(data[start:idx])

    magic, w_raw, h_raw, maxval_raw = tokens
    if magic != b"P6":
        raise TestFailure(f"expected binary PPM P6 magic, got {magic!r}")

    try:
        width = int(w_raw)
        height = int(h_raw)
        maxval = int(maxval_raw)
    except ValueError as exc:
        raise TestFailure(f"invalid PPM header integers: {tokens!r}") from exc

    if width <= 0 or height <= 0:
        raise TestFailure(f"invalid PPM dimensions: {width}x{height}")
    if maxval != 255:
        raise TestFailure(f"unsupported PPM maxval: {maxval} (expected 255)")

    # Per Netpbm P6 spec, exactly one whitespace byte follows maxval.
    if idx >= length or data[idx : idx + 1] not in (b" ", b"\t", b"\r", b"\n"):
        raise TestFailure("missing single whitespace separator after PPM maxval")
    idx += 1

    pixels = data[idx:]
    expected_len = width * height * 3
    if len(pixels) != expected_len:
        raise TestFailure(
            f"PPM pixel data length mismatch: {len(pixels)} bytes (expected {expected_len})"
        )
    return width, height, pixels


def verify_framebuffer_frames(frame1_path: Path, frame2_path: Path) -> str:
    if not frame1_path.is_file() or not frame2_path.is_file():
        raise TestFailure("screendump output file missing")

    w1, h1, p1 = parse_ppm_p6(frame1_path.read_bytes())
    w2, h2, p2 = parse_ppm_p6(frame2_path.read_bytes())
    if (w1, h1) != (w2, h2):
        raise TestFailure(f"frame dimensions changed: {w1}x{h1} -> {w2}x{h2}")

    # Count background (#10141C) vs foreground pixels in frame1.
    total_pixels = w1 * h1
    bg_bytes = EXPECTED_BG_RGB
    bg_count = 0
    has_non_bg = False
    for off in range(0, len(p1), 3):
        if p1[off : off + 3] == bg_bytes:
            bg_count += 1
        else:
            has_non_bg = True

    if bg_count == 0:
        raise TestFailure("frame1 does not contain the expected #10141C background color")
    if not has_non_bg:
        raise TestFailure("frame1 is blank (contains only background color)")

    if p1 == p2:
        raise TestFailure("frame1 and frame2 are identical (cube animation appears frozen)")

    fg_count = total_pixels - bg_count
    # Compute changed pixels quickly for concise reporting.
    changed_pixels = sum(
        1 for off in range(0, len(p1), 3) if p1[off : off + 3] != p2[off : off + 3]
    )
    return (
        f"{w1}x{h1}, bg={bg_count:,}, fg={fg_count:,}, "
        f"changed={changed_pixels:,} px"
    )


def verify_audio_wav(wav_path: Path) -> str:
    if not wav_path.is_file():
        raise TestFailure(f"WAV output file missing: {wav_path}")

    with wave.open(str(wav_path), "rb") as wf:
        nch = wf.getnchannels()
        sampwidth = wf.getsampwidth()
        framerate = wf.getframerate()
        nframes = wf.getnframes()
        raw = wf.readframes(nframes)

    if nframes <= 0 or not raw:
        raise TestFailure("WAV file contains zero audio frames")
    if sampwidth != 2:
        raise TestFailure(f"expected 16-bit PCM WAV (sampwidth=2), got {sampwidth}")

    samples = array.array("h")
    samples.frombytes(raw)
    if sys.byteorder != "little":
        samples.byteswap()

    if not samples:
        raise TestFailure("WAV file contains zero PCM samples")

    peak = 0
    sum_sq = 0
    for s in samples:
        val = abs(s)
        if val > peak:
            peak = val
        sum_sq += s * s
    rms = math.sqrt(sum_sq / len(samples))

    if peak <= 500:
        raise TestFailure(f"WAV peak amplitude too low ({peak} <= 500); audio may be silent")
    if rms <= 100.0:
        raise TestFailure(f"WAV RMS amplitude too low ({rms:.1f} <= 100); audio may be silent")

    return f"{framerate}Hz {nch}ch, {nframes:,} frames, peak={peak}, rms={rms:.0f}"


# ---------------------------------------------------------------------------
# Runner
# ---------------------------------------------------------------------------

def print_serial_log(title: str, log: str) -> None:
    print(f"\n--- COM1 Serial Log: {title} ---")
    sys.stdout.write(log)
    if log and not log.endswith("\n"):
        sys.stdout.write("\n")
    print("--- End COM1 Serial Log ---\n")


def record_test(
    results: list[TestResult],
    name: str,
    fn: Callable[[], str],
) -> tuple[bool, Optional[str]]:
    start = time.monotonic()
    try:
        detail = fn()
        duration = time.monotonic() - start
        results.append(TestResult(name=name, status="PASS", duration=duration, detail=detail))
        return True, detail
    except TestFailure as exc:
        duration = time.monotonic() - start
        results.append(TestResult(name=name, status="FAIL", duration=duration, detail=str(exc)))
        return False, str(exc)
    except Exception as exc:  # pragma: no cover - defensive fallback
        duration = time.monotonic() - start
        results.append(
            TestResult(
                name=name,
                status="FAIL",
                duration=duration,
                detail=f"{type(exc).__name__}: {exc}",
            )
        )
        return False, str(exc)


def print_summary(results: list[TestResult]) -> int:
    name_w = max(len(r.name) for r in results)
    print("\nSwanOS Automated Test Summary")
    print("-" * 78)
    for r in results:
        tag = f"[{r.status}]"
        line = f"{tag:<6}  {r.name:<{name_w}}  {r.duration:5.2f}s"
        if r.detail:
            line += f"  {r.detail}"
        print(line)
    print("-" * 78)

    passed = sum(1 for r in results if r.status == "PASS")
    failed = sum(1 for r in results if r.status == "FAIL")
    skipped = sum(1 for r in results if r.status == "SKIP")
    total = len(results)
    if skipped:
        print(f"Result: {passed}/{total - skipped} passed ({skipped} skipped, {failed} failed)")
    else:
        print(f"Result: {passed}/{total} passed")
    return 0 if failed == 0 else 1


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Run SwanOS automated verification suite.")
    parser.add_argument(
        "--skip-qemu",
        action="store_true",
        help="Run only static version/image/ISO/PE32+ checks.",
    )
    parser.add_argument(
        "--verbose",
        action="store_true",
        help="Print full COM1 serial logs for QEMU runs.",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=15.0,
        help="Per-boot QEMU timeout in seconds (default: 15).",
    )
    parser.add_argument(
        "--ovmf-code",
        default=None,
        help=f"Path to OVMF_CODE firmware (default: {DEFAULT_OVMF_CODE}).",
    )
    parser.add_argument(
        "--ovmf-vars",
        default=None,
        help=f"Path to OVMF_VARS firmware (default: {DEFAULT_OVMF_VARS}).",
    )
    return parser.parse_args(argv)


def main(argv: list[str]) -> int:
    args = parse_args(argv)
    if args.timeout <= 0:
        print("Error: --timeout must be > 0", file=sys.stderr)
        return 2

    results: list[TestResult] = []
    version_info: Optional[VersionInfo] = None

    def _run_version() -> str:
        nonlocal version_info
        version_info, detail = test_version_macros()
        return detail

    record_test(results, "version_macros", _run_version)
    record_test(results, "disk_image", test_disk_image)
    record_test(results, "hybrid_iso", test_hybrid_iso)
    record_test(results, "data_image", test_data_image)

    def _run_pe() -> str:
        if version_info is None:
            raise TestFailure("skipped due to version_macros failure")
        return test_pe32_headers(version_info)

    record_test(results, "pe32_headers", _run_pe)

    qemu_tests = (
        "qemu_boot_img_256m",
        "framebuffer_render_and_anim",
        "ps2_input_live",
        "qemu_boot_iso_256m",
        "qemu_boot_img_512m",
        "audio_pcm_wav",
        "usb_xhci_hub_hid_live",
        "usb_ehci_uhci_ohci_smoke",
        "usb_hotplug_live",
        "ahci_swanfs_persist",
        "nvme_storage_probe",
        "ide_ata_pio_probe",
        "usb_msc_xhci_rw",
        "usb_msc_ehci_hotplug",
    )

    if args.skip_qemu:
        for name in qemu_tests:
            results.append(TestResult(name=name, status="SKIP", duration=0.0, detail="--skip-qemu"))
        return print_summary(results)

    if version_info is None:
        for name in qemu_tests:
            results.append(
                TestResult(name=name, status="SKIP", duration=0.0, detail="version_macros failed")
            )
        return print_summary(results)

    try:
        ovmf_code, ovmf_vars = resolve_ovmf_paths(args.ovmf_code, args.ovmf_vars)
    except TestFailure as exc:
        for name in qemu_tests:
            results.append(TestResult(name=name, status="FAIL", duration=0.0, detail=str(exc)))
        return print_summary(results)

    metrics_256m: Optional[BootMetrics] = None

    # 1. Boot build/swanos.img (256M) and keep alive for framebuffer screendumps.
    try:
        with QemuSession(
            drive_path=IMAGE_PATH,
            is_iso=False,
            memory_mb=256,
            ovmf_code=ovmf_code,
            ovmf_vars=ovmf_vars,
            enable_monitor=True,
        ) as session:
            t0 = time.monotonic()
            boot_ok = False
            try:
                log = session.wait_for_boot(args.timeout)
                if args.verbose:
                    print_serial_log("qemu_boot_img_256m", log)
                metrics_256m = parse_and_verify_boot_log(log, version_info.version)
                results.append(
                    TestResult(
                        name="qemu_boot_img_256m",
                        status="PASS",
                        duration=time.monotonic() - t0,
                        detail=(
                            f"pmm_total={metrics_256m.pmm_total:,} pg, "
                            f"vmm_mapped={metrics_256m.vmm_mapped:,} pg, "
                            f"heap OK, rtc={metrics_256m.rtc_iso} UTC, "
                            f"irq_ticks={metrics_256m.irq_ticks}"
                        ),
                    )
                )
                boot_ok = True
            except TestFailure as exc:
                if args.verbose:
                    print_serial_log("qemu_boot_img_256m", session.read_serial())
                results.append(
                    TestResult(
                        name="qemu_boot_img_256m",
                        status="FAIL",
                        duration=time.monotonic() - t0,
                        detail=str(exc),
                    )
                )

            if boot_ok:
                t_fb = time.monotonic()
                try:
                    assert session.tmp_dir is not None
                    frame1 = session.tmp_dir / "frame1.ppm"
                    frame2 = session.tmp_dir / "frame2.ppm"
                    # Allow initial fb_clear + fb_print_centered + fb_present to run.
                    time.sleep(0.2)
                    qemu_screendump(session, [frame1, frame2], delay_sec=0.4)
                    check_serial_failures(session.read_serial())
                    fb_detail = verify_framebuffer_frames(frame1, frame2)
                    results.append(
                        TestResult(
                            name="framebuffer_render_and_anim",
                            status="PASS",
                            duration=time.monotonic() - t_fb,
                            detail=fb_detail,
                        )
                    )
                except TestFailure as exc:
                    results.append(
                        TestResult(
                            name="framebuffer_render_and_anim",
                            status="FAIL",
                            duration=time.monotonic() - t_fb,
                            detail=str(exc),
                        )
                    )

                t_ps2 = time.monotonic()
                try:
                    ps2_detail = verify_ps2_live_input(session)
                    results.append(
                        TestResult(
                            name="ps2_input_live",
                            status="PASS",
                            duration=time.monotonic() - t_ps2,
                            detail=ps2_detail,
                        )
                    )
                except TestFailure as exc:
                    if args.verbose:
                        print_serial_log("ps2_input_live", session.read_serial())
                    results.append(
                        TestResult(
                            name="ps2_input_live",
                            status="FAIL",
                            duration=time.monotonic() - t_ps2,
                            detail=str(exc),
                        )
                    )
            else:
                results.append(
                    TestResult(
                        name="framebuffer_render_and_anim",
                        status="SKIP",
                        duration=0.0,
                        detail="qemu_boot_img_256m failed",
                    )
                )
                results.append(
                    TestResult(
                        name="ps2_input_live",
                        status="SKIP",
                        duration=0.0,
                        detail="qemu_boot_img_256m failed",
                    )
                )
    except Exception as exc:
        if not any(r.name == "qemu_boot_img_256m" for r in results):
            results.append(
                TestResult("qemu_boot_img_256m", "FAIL", 0.0, f"{type(exc).__name__}: {exc}")
            )
        if not any(r.name == "framebuffer_render_and_anim" for r in results):
            results.append(
                TestResult("framebuffer_render_and_anim", "FAIL", 0.0, f"{type(exc).__name__}: {exc}")
            )
        if not any(r.name == "ps2_input_live" for r in results):
            results.append(
                TestResult("ps2_input_live", "FAIL", 0.0, f"{type(exc).__name__}: {exc}")
            )

    # 2. Boot build/swanos.iso (256M)
    def _run_iso_boot() -> str:
        with QemuSession(
            drive_path=ISO_PATH,
            is_iso=True,
            memory_mb=256,
            ovmf_code=ovmf_code,
            ovmf_vars=ovmf_vars,
            enable_monitor=False,
        ) as session:
            try:
                log = session.wait_for_boot(args.timeout)
            finally:
                if args.verbose:
                    print_serial_log("qemu_boot_iso_256m", session.read_serial())
            m = parse_and_verify_boot_log(log, version_info.version)
            return f"pmm_total={m.pmm_total:,} pg, heap OK, irq_ticks={m.irq_ticks}"

    record_test(results, "qemu_boot_iso_256m", _run_iso_boot)

    # 3. Boot build/swanos.img (512M) and verify dynamic RAM scaling
    def _run_512m_boot() -> str:
        with QemuSession(
            drive_path=IMAGE_PATH,
            is_iso=False,
            memory_mb=512,
            ovmf_code=ovmf_code,
            ovmf_vars=ovmf_vars,
            enable_monitor=False,
        ) as session:
            try:
                log = session.wait_for_boot(args.timeout)
            finally:
                if args.verbose:
                    print_serial_log("qemu_boot_img_512m", session.read_serial())
            m = parse_and_verify_boot_log(log, version_info.version)
            if metrics_256m is None:
                raise TestFailure("cannot compare RAM scaling: qemu_boot_img_256m did not pass")
            if m.pmm_total <= metrics_256m.pmm_total:
                raise TestFailure(
                    f"512M pmm.total ({m.pmm_total:,}) did not exceed "
                    f"256M pmm.total ({metrics_256m.pmm_total:,})"
                )
            return (
                f"pmm_total={m.pmm_total:,} pg > {metrics_256m.pmm_total:,} pg (256M)"
            )

    record_test(results, "qemu_boot_img_512m", _run_512m_boot)

    # 4. Boot build/swanos.img (256M) with AC97 + WAV backend and verify real PCM audio
    def _run_audio_wav() -> str:
        with QemuSession(
            drive_path=IMAGE_PATH,
            is_iso=False,
            memory_mb=256,
            ovmf_code=ovmf_code,
            ovmf_vars=ovmf_vars,
            enable_monitor=False,
            enable_audio_wav=True,
        ) as session:
            try:
                log = session.wait_for_boot(args.timeout)
            finally:
                if args.verbose:
                    print_serial_log("audio_pcm_wav", session.read_serial())
            if "audio: AC97 ready (48000 Hz 16-bit stereo)" not in log:
                raise TestFailure("missing 'audio: AC97 ready (48000 Hz 16-bit stereo)' in COM1 log")
            # Let the 480 ms startup chime finish playing completely through AC97 DMA.
            time.sleep(0.9)
            check_serial_failures(session.read_serial())
            # Terminate QEMU cleanly so the WAV header is flushed before parsing.
            session.close_process()
            assert session.wav_path is not None
            return verify_audio_wav(session.wav_path)

    record_test(results, "audio_pcm_wav", _run_audio_wav)

    # 5. Boot with xHCI + USB hub + keyboard + mouse + tablet behind hub
    def _run_usb_xhci_hub_hid() -> str:
        usb_args = [
            "-device", "qemu-xhci,id=xhci",
            "-device", "usb-hub,bus=xhci.0,port=1",
            "-device", "usb-kbd,bus=xhci.0,port=1.1",
            "-device", "usb-mouse,bus=xhci.0,port=1.2",
            "-device", "usb-tablet,bus=xhci.0,port=1.3",
        ]
        with QemuSession(
            drive_path=IMAGE_PATH,
            is_iso=False,
            memory_mb=256,
            ovmf_code=ovmf_code,
            ovmf_vars=ovmf_vars,
            enable_monitor=True,
            extra_args=usb_args,
        ) as session:
            log = session.wait_for_boot(args.timeout)
            if args.verbose:
                print_serial_log("usb_xhci_hub_hid_live", log)
            check_serial_failures(log)
            m = re.search(
                r"usb: xhci=(\d+) ehci=(\d+) ohci=(\d+) uhci=(\d+) "
                r"hubs=(\d+) kbd=(\d+) mouse=(\d+) tablet=(\d+)",
                log,
            )
            if not m:
                raise TestFailure(f"missing 'usb:' summary line in COM1 log:\n{log}")
            xhci_n, hubs_n, kbd_n, mouse_n, tab_n = (
                int(m.group(1)), int(m.group(5)), int(m.group(6)),
                int(m.group(7)), int(m.group(8)),
            )
            if xhci_n < 1 or hubs_n < 1 or kbd_n < 1 or mouse_n < 1 or tab_n < 1:
                raise TestFailure(f"unexpected USB counts: {m.group(0)}")
            qemu_send_monitor_commands(session, [
                "sendkey a",
                "sendkey shift-b",
                "sendkey caps_lock",
                "sendkey c",
                "mouse_move 120 80",
            ])
            deadline = time.monotonic() + 2.5
            got_a = got_b = got_c = got_move = False
            while time.monotonic() < deadline:
                cur = session.read_serial()
                check_serial_failures(cur)
                if re.search(r"input: key=0x[0-9A-Fa-f]+ ch=a\b", cur):
                    got_a = True
                if re.search(r"input: key=0x[0-9A-Fa-f]+ ch=B\b", cur):
                    got_b = True
                if re.search(r"input: key=0x[0-9A-Fa-f]+ ch=C\b", cur):
                    got_c = True
                if re.search(r"input: mouse x=0x[0-9A-Fa-f]+ y=0x[0-9A-Fa-f]+", cur):
                    got_move = True
                if got_a and got_b and got_c and got_move:
                    return f"{m.group(0)} | a,B,C(caps)+move OK"
                time.sleep(0.05)
            raise TestFailure(
                f"USB xHCI input missing: a={got_a} B={got_b} C={got_c} move={got_move}"
            )

    record_test(results, "usb_xhci_hub_hid_live", _run_usb_xhci_hub_hid)

    # 6. Boot with EHCI + companion UHCI + OHCI controllers
    def _run_usb_legacy_smoke() -> str:
        usb_args = [
            "-device", "ich9-usb-ehci1,id=ehci",
            "-device", "ich9-usb-uhci1,id=uhci,masterbus=ehci.0,firstport=0",
            "-device", "pci-ohci,id=ohci",
            "-device", "usb-kbd,bus=ohci.0",
            "-device", "usb-mouse,bus=ehci.0",
            "-device", "usb-tablet,bus=ehci.0",
        ]
        with QemuSession(
            drive_path=IMAGE_PATH,
            is_iso=False,
            memory_mb=256,
            ovmf_code=ovmf_code,
            ovmf_vars=ovmf_vars,
            enable_monitor=True,
            extra_args=usb_args,
        ) as session:
            log = session.wait_for_boot(args.timeout)
            if args.verbose:
                print_serial_log("usb_ehci_uhci_ohci_smoke", log)
            check_serial_failures(log)
            m = re.search(
                r"usb: xhci=(\d+) ehci=(\d+) ohci=(\d+) uhci=(\d+) "
                r"hubs=(\d+) kbd=(\d+) mouse=(\d+) tablet=(\d+)",
                log,
            )
            if not m:
                raise TestFailure("missing 'usb:' summary line in COM1 log")
            ehci_n, ohci_n, uhci_n = int(m.group(2)), int(m.group(3)), int(m.group(4))
            kbd_n, mouse_n, tab_n = int(m.group(6)), int(m.group(7)), int(m.group(8))
            if ehci_n < 1 or ohci_n < 1 or uhci_n < 1:
                raise TestFailure(f"expected ehci+ohci+uhci >= 1: {m.group(0)}")
            if kbd_n < 1 or mouse_n < 1 or tab_n < 1:
                raise TestFailure(f"expected legacy kbd+mouse+tablet >= 1: {m.group(0)}")
            qemu_send_monitor_commands(session, ["sendkey z", "mouse_move 30 20"])
            deadline = time.monotonic() + 2.5
            got_z = got_m = False
            while time.monotonic() < deadline:
                cur = session.read_serial()
                check_serial_failures(cur)
                if re.search(r"input: key=0x[0-9A-Fa-f]+ ch=z\b", cur):
                    got_z = True
                if re.search(r"input: mouse x=0x[0-9A-Fa-f]+ y=0x[0-9A-Fa-f]+", cur):
                    got_m = True
                if got_z and got_m:
                    return f"{m.group(0)} | legacy z+move OK"
                time.sleep(0.05)
            raise TestFailure(f"legacy USB input missing: z={got_z} move={got_m}")

    record_test(results, "usb_ehci_uhci_ohci_smoke", _run_usb_legacy_smoke)

    # 7. Live USB hot-plug add/remove on xHCI
    def _run_usb_hotplug() -> str:
        usb_args = ["-device", "qemu-xhci,id=xhci"]
        with QemuSession(
            drive_path=IMAGE_PATH,
            is_iso=False,
            memory_mb=256,
            ovmf_code=ovmf_code,
            ovmf_vars=ovmf_vars,
            enable_monitor=True,
            extra_args=usb_args,
        ) as session:
            log = session.wait_for_boot(args.timeout)
            if args.verbose:
                print_serial_log("usb_hotplug_live", log)
            check_serial_failures(log)
            qemu_send_monitor_commands(session, [
                "device_add usb-kbd,bus=xhci.0,id=hkbd",
            ])
            deadline = time.monotonic() + 3.0
            attached = False
            while time.monotonic() < deadline:
                cur = session.read_serial()
                check_serial_failures(cur)
                if "usb: HID keyboard" in cur:
                    attached = True
                    break
                time.sleep(0.05)
            if not attached:
                raise TestFailure("timed out waiting for hot-plugged USB keyboard attach")
            qemu_send_monitor_commands(session, ["sendkey h"])
            deadline = time.monotonic() + 2.0
            got_h = False
            while time.monotonic() < deadline:
                cur = session.read_serial()
                check_serial_failures(cur)
                if re.search(r"input: key=0x[0-9A-Fa-f]+ ch=h\b", cur):
                    got_h = True
                    break
                time.sleep(0.05)
            if not got_h:
                raise TestFailure("hot-plugged USB keyboard did not emit key 'h'")
            qemu_send_monitor_commands(session, ["device_del hkbd"])
            deadline = time.monotonic() + 3.0
            detached = False
            while time.monotonic() < deadline:
                cur = session.read_serial()
                check_serial_failures(cur)
                if "usb: device detached" in cur:
                    detached = True
                    break
                time.sleep(0.05)
            if not detached:
                raise TestFailure("timed out waiting for hot-plugged USB keyboard detach")
            return "hot-plug attach + key 'h' + detach OK"

    record_test(results, "usb_hotplug_live", _run_usb_hotplug)

    # 8. AHCI + SwanFS persistent read/write across QEMU reboot
    def _run_ahci_persist() -> str:
        if not DATA_IMAGE_PATH.is_file():
            raise TestFailure(f"missing {DATA_IMAGE_PATH}")
        with tempfile.TemporaryDirectory(prefix="swanos-persist-") as td:
            temp_data = Path(td) / "data.img"
            shutil.copy2(DATA_IMAGE_PATH, temp_data)
            data_args = ["-drive", f"format=raw,file={temp_data}"]

            # Boot #1: write C:\PERSIST.TXT + sync
            with QemuSession(
                drive_path=IMAGE_PATH,
                is_iso=False,
                memory_mb=256,
                ovmf_code=ovmf_code,
                ovmf_vars=ovmf_vars,
                enable_monitor=True,
                extra_args=data_args,
            ) as s1:
                log1 = s1.wait_for_boot(args.timeout)
                if args.verbose:
                    print_serial_log("ahci_swanfs_persist#1", log1)
                check_serial_failures(log1)
                if "vfs: C=swanfs B=fat16 R=ramfs V=devfs" not in log1:
                    raise TestFailure(f"unexpected VFS mounts on boot #1:\n{log1}")
                if "fs: self-test OK" not in log1:
                    raise TestFailure("missing 'fs: self-test OK' on boot #1")

                time.sleep(0.15)
                qemu_type_line(s1, "write C:\\PERSIST.TXT swanfs-persist-ok")
                time.sleep(0.1)
                qemu_type_line(s1, "sync")

                deadline = time.monotonic() + 4.0
                synced = False
                while time.monotonic() < deadline:
                    cur = s1.read_serial()
                    check_serial_failures(cur)
                    if "term: sync OK" in cur:
                        synced = True
                        break
                    time.sleep(0.05)
                if not synced:
                    raise TestFailure("timed out waiting for 'term: sync OK' on boot #1")

            # Boot #2: reboot with same temp data.img and read C:\PERSIST.TXT back
            with QemuSession(
                drive_path=IMAGE_PATH,
                is_iso=False,
                memory_mb=256,
                ovmf_code=ovmf_code,
                ovmf_vars=ovmf_vars,
                enable_monitor=True,
                extra_args=data_args,
            ) as s2:
                log2 = s2.wait_for_boot(args.timeout)
                if args.verbose:
                    print_serial_log("ahci_swanfs_persist#2", log2)
                check_serial_failures(log2)
                if "vfs: C=swanfs B=fat16 R=ramfs V=devfs" not in log2:
                    raise TestFailure(f"unexpected VFS mounts on boot #2:\n{log2}")

                time.sleep(0.15)
                qemu_type_line(s2, "cat C:\\PERSIST.TXT")
                deadline = time.monotonic() + 4.0
                verified = False
                while time.monotonic() < deadline:
                    cur = s2.read_serial()
                    check_serial_failures(cur)
                    if "term: cat swanfs-persist-ok" in cur:
                        verified = True
                        break
                    time.sleep(0.05)
                if not verified:
                    raise TestFailure(
                        f"persisted file mismatch on boot #2:\n{s2.read_serial()}"
                    )
            return "C=swanfs B=fat16, WAL write+sync -> reboot -> cat OK"

    record_test(results, "ahci_swanfs_persist", _run_ahci_persist)

    # 9. NVMe PCIe controller + SwanFS R/W/Flush
    def _run_nvme_probe() -> str:
        if not DATA_IMAGE_PATH.is_file():
            raise TestFailure(f"missing {DATA_IMAGE_PATH}")
        with tempfile.TemporaryDirectory(prefix="swanos-nvme-") as td:
            temp_data = Path(td) / "data.img"
            shutil.copy2(DATA_IMAGE_PATH, temp_data)
            nvme_args = [
                "-drive", f"if=none,id=nv0,format=raw,file={temp_data}",
                "-device", "nvme,serial=swan0,drive=nv0",
            ]
            with QemuSession(
                drive_path=IMAGE_PATH,
                is_iso=False,
                memory_mb=256,
                ovmf_code=ovmf_code,
                ovmf_vars=ovmf_vars,
                enable_monitor=True,
                extra_args=nvme_args,
            ) as s:
                log = s.wait_for_boot(args.timeout)
                if args.verbose:
                    print_serial_log("nvme_storage_probe", log)
                check_serial_failures(log)
                sm = re.search(
                    r"storage: blk=(\d+) ahci=(\d+) nvme=(\d+) ide=(\d+) usb=(\d+)",
                    log,
                )
                if not sm or int(sm.group(3)) < 1:
                    raise TestFailure(f"expected nvme>=1 in storage line:\n{log}")
                if "vfs: C=swanfs B=fat16 R=ramfs V=devfs" not in log:
                    raise TestFailure(f"unexpected VFS mounts on NVMe boot:\n{log}")
                if "fs: self-test OK" not in log:
                    raise TestFailure("missing 'fs: self-test OK' on NVMe boot")

                time.sleep(0.15)
                qemu_type_line(s, "write C:\\NVME.TXT nvme-rw-ok")
                time.sleep(0.1)
                qemu_type_line(s, "sync")
                time.sleep(0.1)
                qemu_type_line(s, "cat C:\\NVME.TXT")
                deadline = time.monotonic() + 4.0
                while time.monotonic() < deadline:
                    cur = s.read_serial()
                    check_serial_failures(cur)
                    if "term: cat nvme-rw-ok" in cur:
                        return f"{sm.group(0)} | C=swanfs R/W/flush OK"
                    time.sleep(0.05)
                raise TestFailure(f"NVMe read/write verification failed:\n{s.read_serial()}")

    record_test(results, "nvme_storage_probe", _run_nvme_probe)

    # 10. Legacy IDE / ATA PIO fallback (-machine pc)
    def _run_ide_probe() -> str:
        if not DATA_IMAGE_PATH.is_file():
            raise TestFailure(f"missing {DATA_IMAGE_PATH}")
        with tempfile.TemporaryDirectory(prefix="swanos-ide-") as td:
            temp_data = Path(td) / "data.img"
            shutil.copy2(DATA_IMAGE_PATH, temp_data)
            ide_args = [
                "-drive", f"if=ide,index=1,media=disk,format=raw,file={temp_data}",
            ]
            with QemuSession(
                drive_path=IMAGE_PATH,
                is_iso=False,
                memory_mb=256,
                ovmf_code=ovmf_code,
                ovmf_vars=ovmf_vars,
                enable_monitor=True,
                extra_args=ide_args,
                machine="pc",
            ) as s:
                log = s.wait_for_boot(args.timeout)
                if args.verbose:
                    print_serial_log("ide_ata_pio_probe", log)
                check_serial_failures(log)
                sm = re.search(
                    r"storage: blk=(\d+) ahci=(\d+) nvme=(\d+) ide=(\d+) usb=(\d+)",
                    log,
                )
                if not sm or int(sm.group(4)) < 1:
                    raise TestFailure(f"expected ide>=1 in storage line:\n{log}")
                if "vfs: C=swanfs B=fat16 R=ramfs V=devfs" not in log:
                    raise TestFailure(f"unexpected VFS mounts on IDE boot:\n{log}")
                if "fs: self-test OK" not in log:
                    raise TestFailure("missing 'fs: self-test OK' on IDE boot")

                time.sleep(0.15)
                qemu_type_line(s, "write C:\\IDE.TXT ide-pio-ok")
                time.sleep(0.1)
                qemu_type_line(s, "sync")
                time.sleep(0.1)
                qemu_type_line(s, "cat C:\\IDE.TXT")
                deadline = time.monotonic() + 4.0
                while time.monotonic() < deadline:
                    cur = s.read_serial()
                    check_serial_failures(cur)
                    if "term: cat ide-pio-ok" in cur:
                        return f"{sm.group(0)} | pc IDE R/W/flush OK"
                    time.sleep(0.05)
                raise TestFailure(f"IDE ATA PIO read/write verification failed:\n{s.read_serial()}")

    record_test(results, "ide_ata_pio_probe", _run_ide_probe)

    # 11. USB Mass Storage (BOT + SCSI) on xHCI + detach
    def _run_usb_msc_xhci() -> str:
        if not DATA_IMAGE_PATH.is_file():
            raise TestFailure(f"missing {DATA_IMAGE_PATH}")
        with tempfile.TemporaryDirectory(prefix="swanos-usbmsc-") as td:
            temp_data = Path(td) / "usb_data.img"
            shutil.copy2(DATA_IMAGE_PATH, temp_data)
            usb_args = [
                "-device", "qemu-xhci,id=xhci",
                "-drive", f"if=none,id=u0,format=raw,file={temp_data}",
                "-device", "usb-storage,bus=xhci.0,drive=u0,id=umsc0",
            ]
            with QemuSession(
                drive_path=IMAGE_PATH,
                is_iso=False,
                memory_mb=256,
                ovmf_code=ovmf_code,
                ovmf_vars=ovmf_vars,
                enable_monitor=True,
                extra_args=usb_args,
            ) as s:
                log = s.wait_for_boot(args.timeout)
                if args.verbose:
                    print_serial_log("usb_msc_xhci_rw", log)
                check_serial_failures(log)
                sm = re.search(
                    r"storage: blk=(\d+) ahci=(\d+) nvme=(\d+) ide=(\d+) usb=(\d+)",
                    log,
                )
                if not sm or int(sm.group(5)) < 1:
                    raise TestFailure(f"expected usb>=1 in storage line:\n{log}")
                if "vfs: C=swanfs B=fat16 R=ramfs V=devfs" not in log:
                    raise TestFailure(f"unexpected VFS mounts on USB MSC boot:\n{log}")

                time.sleep(0.15)
                qemu_type_line(s, "write C:\\USB.TXT usb-msc-ok")
                time.sleep(0.1)
                qemu_type_line(s, "sync")
                time.sleep(0.1)
                qemu_type_line(s, "cat C:\\USB.TXT")
                deadline = time.monotonic() + 4.0
                got_rw = False
                while time.monotonic() < deadline:
                    cur = s.read_serial()
                    check_serial_failures(cur)
                    if "term: cat usb-msc-ok" in cur:
                        got_rw = True
                        break
                    time.sleep(0.05)
                if not got_rw:
                    raise TestFailure(f"USB MSC xHCI R/W failed:\n{s.read_serial()}")

                qemu_send_monitor_commands(s, ["device_del umsc0"])
                deadline = time.monotonic() + 3.0
                detached = False
                while time.monotonic() < deadline:
                    cur = s.read_serial()
                    check_serial_failures(cur)
                    if "storage: hotplug detach usb0" in cur:
                        detached = True
                        break
                    time.sleep(0.05)
                if not detached:
                    raise TestFailure(
                        f"timed out waiting for 'storage: hotplug detach usb0':\n{s.read_serial()}"
                    )
                return f"{sm.group(0)} | xHCI BOT R/W + detach OK"

    record_test(results, "usb_msc_xhci_rw", _run_usb_msc_xhci)

    # 12. USB Mass Storage live hot-plug attach/detach on EHCI (auto-mount D:\)
    def _run_usb_msc_ehci_hotplug() -> str:
        if not DATA_IMAGE_PATH.is_file():
            raise TestFailure(f"missing {DATA_IMAGE_PATH}")
        with tempfile.TemporaryDirectory(prefix="swanos-usbehci-") as td:
            temp_data = Path(td) / "data.img"
            temp_usb = Path(td) / "usb_fat.img"
            shutil.copy2(DATA_IMAGE_PATH, temp_data)
            shutil.copy2(IMAGE_PATH, temp_usb)
            args_extra = [
                "-drive", f"format=raw,file={temp_data}",
                "-device", "ich9-usb-ehci1,id=ehci",
            ]
            with QemuSession(
                drive_path=IMAGE_PATH,
                is_iso=False,
                memory_mb=256,
                ovmf_code=ovmf_code,
                ovmf_vars=ovmf_vars,
                enable_monitor=True,
                extra_args=args_extra,
            ) as s:
                log = s.wait_for_boot(args.timeout)
                if args.verbose:
                    print_serial_log("usb_msc_ehci_hotplug", log)
                check_serial_failures(log)

                qemu_send_monitor_commands(s, [
                    f"drive_add 0 if=none,id=uhp,format=raw,file={temp_usb}",
                    "device_add usb-storage,bus=ehci.0,drive=uhp,id=uhp0",
                ])
                deadline = time.monotonic() + 5.0
                attached = False
                while time.monotonic() < deadline:
                    cur = s.read_serial()
                    check_serial_failures(cur)
                    if re.search(r"storage: hotplug attach usb0 -> D:\\", cur):
                        attached = True
                        break
                    time.sleep(0.05)
                if not attached:
                    raise TestFailure(
                        f"timed out waiting for EHCI USB MSC hot-plug attach -> D:\\:\n{s.read_serial()}"
                    )

                qemu_send_monitor_commands(s, ["device_del uhp0"])
                deadline = time.monotonic() + 4.0
                detached = False
                while time.monotonic() < deadline:
                    cur = s.read_serial()
                    check_serial_failures(cur)
                    if re.search(r"storage: hotplug detach usb0 -> D:\\", cur):
                        detached = True
                        break
                    time.sleep(0.05)
                if not detached:
                    raise TestFailure(
                        f"timed out waiting for EHCI USB MSC hot-plug detach:\n{s.read_serial()}"
                    )
                return "EHCI BOT hot-plug attach -> D:\\ + detach OK"

    record_test(results, "usb_msc_ehci_hotplug", _run_usb_msc_ehci_hotplug)

    return print_summary(results)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
