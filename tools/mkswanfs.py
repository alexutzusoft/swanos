#!/usr/bin/env python3
"""Zero-dependency SwanFS v1 + GPT disk image builder for SwanOS.

Generates a 64 MiB (configurable) raw disk image with:
  - Protective MBR (LBA 0)
  - Primary GPT header + 128-entry partition array (LBA 1..33)
  - Single SwanFS v1 partition (GUID 5357414E-4653-4F53-0001-5357414E4F53)
    aligned at 1 MiB (LBA 2048) with:
      * Block 0: Primary superblock (SWANFS01, CRC32C)
      * Blocks 1..256: WAL journal ring (1 MiB, zeroed)
      * Bitmap, Inode table (128B inodes), Data/Directory blocks (128B dirents)
      * Block N-1: Backup superblock
  - Backup GPT partition array + header at end of disk
  - Seeded files: WELCOME.TXT, DOCS/README.TXT, NOTES.TXT
"""

from __future__ import annotations

import argparse
from pathlib import Path
import struct
import time
import uuid
import zlib

SECTOR_SIZE = 512
BLOCK_SIZE = 4096
SECTORS_PER_BLOCK = BLOCK_SIZE // SECTOR_SIZE

SWANFS_MAGIC = b"SWANFS01"
SWANFS_VERSION = 1
SWANFS_FLAG_CLEAN = 1
SWANFS_TYPE_FILE = 1
SWANFS_TYPE_DIR = 2

VFS_ATTR_DIRECTORY = 0x10
VFS_ATTR_ARCHIVE = 0x20

SWANFS_PART_GUID = uuid.UUID("5357414E-4653-4F53-0001-5357414E4F53").bytes_le
DISK_GUID = uuid.UUID("5357414E-4449-534B-0001-000000000001").bytes_le
PART_UNIQUE_GUID = uuid.UUID("5357414E-5041-5254-0001-000000000001").bytes_le


def make_crc32c_table() -> list[int]:
    poly = 0x82F63B78
    tbl: list[int] = []
    for i in range(256):
        c = i
        for _ in range(8):
            c = (poly ^ (c >> 1)) if (c & 1) else (c >> 1)
        tbl.append(c)
    return tbl


_CRC32C_TABLE = make_crc32c_table()


def crc32c(data: bytes) -> int:
    c = 0xFFFFFFFF
    tbl = _CRC32C_TABLE
    for b in data:
        c = tbl[(c ^ b) & 0xFF] ^ (c >> 8)
    return (c ^ 0xFFFFFFFF) & 0xFFFFFFFF


def crc32_ieee(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def fnv1a_lower(name: str) -> int:
    h = 2166136261
    for ch in name.lower().encode("ascii"):
        h ^= ch
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def pack_superblock(
    total_blocks: int,
    journal_start: int,
    journal_blocks: int,
    bitmap_start: int,
    bitmap_blocks: int,
    inode_start: int,
    inode_blocks: int,
    data_start: int,
    data_end: int,
    inode_count: int,
    free_blocks: int,
    free_inodes: int,
    label: str,
) -> bytes:
    sb = bytearray(BLOCK_SIZE)
    lbl = label.encode("ascii")[:31]
    lbl_padded = lbl + b"\x00" * (32 - len(lbl))
    vol_uuid = uuid.UUID("5357414E-564F-4C31-0001-000000000001").bytes_le
    struct.pack_into(
        "<8sIIQQQQQQQQQQQQQII16s32sII",
        sb,
        0,
        SWANFS_MAGIC,
        SWANFS_VERSION,
        BLOCK_SIZE,
        total_blocks,
        journal_start,
        journal_blocks,
        bitmap_start,
        bitmap_blocks,
        inode_start,
        inode_blocks,
        data_start,
        data_end,
        inode_count,
        free_blocks,
        free_inodes,
        0,  # last_tx_id
        SWANFS_FLAG_CLEAN,
        0,  # crc32c placeholder
        vol_uuid,
        lbl_padded,
        1,  # root_ino
        0,  # reserved
    )
    crc = crc32c(bytes(sb))
    struct.pack_into("<I", sb, 0x7C, crc)
    return bytes(sb)


def pack_inode(
    mode: int,
    attrs: int,
    nlinks: int,
    itype: int,
    size: int,
    blocks: int,
    epoch: int,
    extents: list[tuple[int, int]],
) -> bytes:
    buf = bytearray(128)
    struct.pack_into(
        "<IIIIQQQQQQ",
        buf,
        0,
        mode,
        attrs,
        nlinks,
        itype,
        size,
        blocks,
        epoch,
        epoch,
        epoch,
        0,  # indirect_blk
    )
    for i, (start_blk, count) in enumerate(extents[:4]):
        struct.pack_into("<QII", buf, 0x40 + i * 16, start_blk, count, 0)
    return bytes(buf)


def pack_dirent(ino: int, itype: int, name: str) -> bytes:
    raw = name.encode("ascii")
    if len(raw) > 114:
        raise ValueError(f"filename too long: {name}")
    buf = bytearray(128)
    struct.pack_into("<IIIB", buf, 0, ino, itype, fnv1a_lower(name), len(raw))
    buf[13 : 13 + len(raw)] = raw
    return bytes(buf)


def build_swanfs_partition(part_bytes: int, label: str) -> bytes:
    total_blocks = part_bytes // BLOCK_SIZE
    assert total_blocks >= 1024, "partition too small for SwanFS"

    jstart = 1
    jblocks = 256
    bm_start = jstart + jblocks
    bm_blocks = (total_blocks + (BLOCK_SIZE * 8) - 1) // (BLOCK_SIZE * 8)
    inode_start = bm_start + bm_blocks
    inode_blocks = 128
    data_start = inode_start + inode_blocks
    data_end = total_blocks - 1
    inode_count = inode_blocks * (BLOCK_SIZE // 128)

    img = bytearray(total_blocks * BLOCK_SIZE)
    next_data_blk = data_start
    next_ino = 2  # 0 reserved, 1 = root
    epoch = int(time.time())
    if epoch < 1700000000:
        epoch = 1767225600  # 2026-01-01 00:00:00 UTC

    def alloc_blk() -> int:
        nonlocal next_data_blk
        b = next_data_blk
        next_data_blk += 1
        assert b < data_end
        return b

    def alloc_ino() -> int:
        nonlocal next_ino
        i = next_ino
        next_ino += 1
        assert i < inode_count
        return i

    def set_inode(ino: int, data: bytes) -> None:
        blk = inode_start + (ino // 32)
        off = (ino % 32) * 128
        img[blk * BLOCK_SIZE + off : blk * BLOCK_SIZE + off + 128] = data

    def write_file(content: bytes) -> tuple[int, list[tuple[int, int]], int]:
        nblks = (len(content) + BLOCK_SIZE - 1) // BLOCK_SIZE if content else 0
        if nblks == 0:
            return 0, [], 0
        first = alloc_blk()
        for _ in range(1, nblks):
            alloc_blk()
        img[first * BLOCK_SIZE : first * BLOCK_SIZE + len(content)] = content
        return len(content), [(first, nblks)], nblks

    def write_dir_block(entries: list[tuple[int, int, str]]) -> int:
        blk = alloc_blk()
        base = blk * BLOCK_SIZE
        for idx, (ino, itype, name) in enumerate(entries):
            de = pack_dirent(ino, itype, name)
            img[base + idx * 128 : base + (idx + 1) * 128] = de
        return blk

    # Seed files
    welcome_txt = (
        b"Welcome to SwanOS!\n"
        b"This persistent volume uses SwanFS v1 with a CRC32C write-ahead journal (WAL).\n"
        b"Try: ls, cd DOCS, cat README.TXT, or open Explorer from the Welcome window.\n"
    )
    readme_txt = (
        b"SwanOS Storage Stack (Phase 1)\n"
        b"==============================\n"
        b"- C:\\  SwanFS v1 (native, 4 KiB blocks, WAL crash recovery)\n"
        b"- B:\\  Boot/ESP FAT volume (read-only)\n"
        b"- R:\\  RamFS volatile scratch drive (8 MiB quota)\n"
        b"- V:\\  DevFS virtual devices (null, zero, urandom, disk*)\n"
    )
    notes_txt = (
        b"SwanOS Notes (C:\\NOTES.TXT)\n"
        b"Persisted automatically on SwanFS v1.\n"
        b"Press Ctrl+S to save or Ctrl+O to open another file.\n"
    )

    # Create DOCS/README.TXT
    readme_sz, readme_ext, readme_blks = write_file(readme_txt)
    readme_ino = alloc_ino()
    set_inode(
        readme_ino,
        pack_inode(0o644, VFS_ATTR_ARCHIVE, 1, SWANFS_TYPE_FILE, readme_sz, readme_blks, epoch, readme_ext),
    )

    # Create DOCS directory
    docs_blk = write_dir_block([(readme_ino, SWANFS_TYPE_FILE, "README.TXT")])
    docs_ino = alloc_ino()
    set_inode(
        docs_ino,
        pack_inode(0o755, VFS_ATTR_DIRECTORY, 1, SWANFS_TYPE_DIR, BLOCK_SIZE, 1, epoch, [(docs_blk, 1)]),
    )

    # Create WELCOME.TXT
    wel_sz, wel_ext, wel_blks = write_file(welcome_txt)
    wel_ino = alloc_ino()
    set_inode(
        wel_ino,
        pack_inode(0o644, VFS_ATTR_ARCHIVE, 1, SWANFS_TYPE_FILE, wel_sz, wel_blks, epoch, wel_ext),
    )

    # Create NOTES.TXT
    notes_sz, notes_ext, notes_blks = write_file(notes_txt)
    notes_ino = alloc_ino()
    set_inode(
        notes_ino,
        pack_inode(0o644, VFS_ATTR_ARCHIVE, 1, SWANFS_TYPE_FILE, notes_sz, notes_blks, epoch, notes_ext),
    )

    # Create root directory (ino 1)
    root_blk = write_dir_block([
        (wel_ino, SWANFS_TYPE_FILE, "WELCOME.TXT"),
        (docs_ino, SWANFS_TYPE_DIR, "DOCS"),
        (notes_ino, SWANFS_TYPE_FILE, "NOTES.TXT"),
    ])
    set_inode(
        1,
        pack_inode(0o755, VFS_ATTR_DIRECTORY, 1, SWANFS_TYPE_DIR, BLOCK_SIZE, 1, epoch, [(root_blk, 1)]),
    )

    # Build block allocation bitmap
    def mark_bit(blk: int) -> None:
        bi = blk // (BLOCK_SIZE * 8)
        bit = blk % (BLOCK_SIZE * 8)
        img[(bm_start + bi) * BLOCK_SIZE + (bit // 8)] |= 1 << (bit % 8)

    for b in range(next_data_blk):
        mark_bit(b)
    mark_bit(total_blocks - 1)

    free_blocks = data_end - next_data_blk
    free_inodes = inode_count - next_ino

    sb = pack_superblock(
        total_blocks=total_blocks,
        journal_start=jstart,
        journal_blocks=jblocks,
        bitmap_start=bm_start,
        bitmap_blocks=bm_blocks,
        inode_start=inode_start,
        inode_blocks=inode_blocks,
        data_start=data_start,
        data_end=data_end,
        inode_count=inode_count,
        free_blocks=free_blocks,
        free_inodes=free_inodes,
        label=label,
    )
    img[0:BLOCK_SIZE] = sb
    img[(total_blocks - 1) * BLOCK_SIZE : total_blocks * BLOCK_SIZE] = sb
    return bytes(img)


def build_gpt_header(
    current_lba: int,
    backup_lba: int,
    first_usable_lba: int,
    last_usable_lba: int,
    part_entry_lba: int,
    part_array_crc: int,
) -> bytes:
    hdr = bytearray(92)
    struct.pack_into(
        "<8sIIIIQQQQ16sQIII",
        hdr,
        0,
        b"EFI PART",
        0x00010000,  # revision 1.0
        92,
        0,  # header CRC placeholder
        0,
        current_lba,
        backup_lba,
        first_usable_lba,
        last_usable_lba,
        DISK_GUID,
        part_entry_lba,
        128,
        128,
        part_array_crc,
    )
    crc = crc32_ieee(bytes(hdr))
    struct.pack_into("<I", hdr, 16, crc)
    return bytes(hdr) + b"\x00" * (SECTOR_SIZE - 92)


def build_gpt_image(out_path: Path, size_mb: int, label: str) -> None:
    total_sectors = (size_mb * 1024 * 1024) // SECTOR_SIZE
    first_usable = 34
    last_usable = total_sectors - 34
    part_first = 2048  # 1 MiB aligned
    # Align partition size down to 4 KiB blocks while leaving room for backup GPT (33 sectors)
    part_sectors = ((last_usable - part_first + 1) // SECTORS_PER_BLOCK) * SECTORS_PER_BLOCK
    part_last = part_first + part_sectors - 1
    assert part_last <= last_usable

    disk = bytearray(total_sectors * SECTOR_SIZE)

    # Protective MBR (LBA 0)
    mbr = bytearray(SECTOR_SIZE)
    struct.pack_into(
        "<BBBBBBBBII",
        mbr,
        446,
        0x00,
        0x00, 0x02, 0x00,
        0xEE,  # GPT protective partition
        0xFF, 0xFF, 0xFF,
        1,
        min(total_sectors - 1, 0xFFFFFFFF),
    )
    struct.pack_into("<H", mbr, 510, 0xAA55)
    disk[0:SECTOR_SIZE] = mbr

    # Partition entry array (128 entries x 128 bytes = 16384 bytes = 32 sectors)
    part_array = bytearray(128 * 128)
    name_utf16 = "SwanOS Data".encode("utf-16le")
    struct.pack_into(
        "<16s16sQQQ",
        part_array,
        0,
        SWANFS_PART_GUID,
        PART_UNIQUE_GUID,
        part_first,
        part_last,
        0,
    )
    part_array[56 : 56 + len(name_utf16)] = name_utf16
    part_crc = crc32_ieee(bytes(part_array))

    # Primary GPT header (LBA 1) + array (LBA 2..33)
    primary_hdr = build_gpt_header(
        current_lba=1,
        backup_lba=total_sectors - 1,
        first_usable_lba=first_usable,
        last_usable_lba=last_usable,
        part_entry_lba=2,
        part_array_crc=part_crc,
    )
    disk[SECTOR_SIZE : 2 * SECTOR_SIZE] = primary_hdr
    disk[2 * SECTOR_SIZE : 34 * SECTOR_SIZE] = part_array

    # Backup GPT array (last_usable+1 .. total_sectors-2) + header (total_sectors-1)
    backup_array_lba = total_sectors - 33
    backup_hdr = build_gpt_header(
        current_lba=total_sectors - 1,
        backup_lba=1,
        first_usable_lba=first_usable,
        last_usable_lba=last_usable,
        part_entry_lba=backup_array_lba,
        part_array_crc=part_crc,
    )
    disk[backup_array_lba * SECTOR_SIZE : (total_sectors - 1) * SECTOR_SIZE] = part_array
    disk[(total_sectors - 1) * SECTOR_SIZE : total_sectors * SECTOR_SIZE] = backup_hdr

    # Populate SwanFS v1 partition
    fs_bytes = build_swanfs_partition(part_sectors * SECTOR_SIZE, label)
    off = part_first * SECTOR_SIZE
    disk[off : off + len(fs_bytes)] = fs_bytes

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(disk)


def main() -> int:
    parser = argparse.ArgumentParser(description="Build GPT + SwanFS v1 disk image.")
    parser.add_argument("-o", "--output", required=True, help="Output image path")
    parser.add_argument("--size-mb", type=int, default=64, help="Image size in MiB (default: 64)")
    parser.add_argument("--label", default="SWANOS", help="Volume label (default: SWANOS)")
    args = parser.parse_args()
    build_gpt_image(Path(args.output), args.size_mb, args.label)
    print(f"Built {args.output} ({args.size_mb} MiB GPT SwanFS v1, label={args.label})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
