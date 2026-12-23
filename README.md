# SwanOS

SwanOS is an x86-64 UEFI operating system written in NASM assembly and freestanding C11/C++20, compiled with Clang and linked by `lld-link` into a PE32+ `BOOTX64.EFI` binary with no standard C runtime.

On boot, the kernel captures the UEFI GOP framebuffer, ACPI RSDP, and memory map, exits Boot Services, and initializes its own GDT, IDT, memory managers, kernel heap, device drivers (PIC, PIT, RTC, AC97 audio, PS/2, USB xHCI/EHCI/OHCI/UHCI, and I2C HID), and the full storage/VFS/filesystem stack (AHCI, NVMe, IDE/ATA PIO, USB Mass Storage BOT + hot-plug, RAMDisk, GPT/MBR, 1 MiB LRU block cache, SwanFS v1 with WAL, FAT12/16/32, RamFS, and DevFS). It then launches a double-buffered desktop window manager with draggable windows, a taskbar UTC clock, and built-in Welcome, System Status, File Explorer, Terminal, Calculator, Notes, and Clock windows. If GUI initialization fails, it falls back to a 3D spinning cube loop.

## Storage, VFS & Filesystems

- **Block Drivers**: **AHCI** (SATA DMA), **NVMe** (PCIe Admin/IO queues + namespaces), **IDE / ATA PIO** (legacy/PCI fallback with floating-bus and AHCI duplicate guards), **USB Mass Storage** (BOT + SCSI over xHCI, EHCI, OHCI, and UHCI with live hot-plug attach/detach), and **RAMDisk**.
- **Partitioning & Cache**: Protective MBR + **GPT** (primary/backup header and partition-array IEEE CRC32 verification), MBR/EBR extended partition chain fallback, and a unified **1 MiB LRU block cache** (256 × 4 KiB blocks).
- **VFS**: Case-insensitive drive letters (`A:\`–`Z:\`), normalized `\` paths, per-context file descriptor tables (64 FDs), refcounted vnodes, RTC timestamps, and Windows-style attributes.
- **Filesystems**:
  - **SwanFS v1** (`C:\`): Native 4 KiB little-endian filesystem with CRC32C checksums, inline/indirect extents, and a 1 MiB write-ahead metadata journal (WAL) with mount-time crash replay and torn-TX discard. Built by `tools/mkswanfs.py` into `build/data.img`.
  - **FAT12/16/32** (`B:\` / USB): Read-only FAT12 and read/write FAT16/FAT32 with VFAT long filename (LFN) support, FSInfo updates, and automatic ESP detection.
  - **RamFS** (`R:\`): Volatile heap-backed scratch filesystem (also used as `C:\` fallback on ISO-only boots).
  - **DevFS** (`V:\`): `V:\null`, `V:\zero`, `V:\urandom`, and live block device nodes.
- **Default Drive Map**: `C:\` SwanFS (`build/data.img`, or RamFS fallback), `B:\` boot/ESP FAT16 volume (`build/swanos.img`), `R:\` RamFS, `V:\` DevFS, and `D:\`–`Z:\` for extra or hot-plugged USB drives.

## Build, Run & Test

Requires an x86-64 Linux host (or WSL 2 with WSLg for GUI output) and `make`, `nasm`, `clang`, `lld`, `qemu-system-x86`, `ovmf`, `mtools`, `xorriso`, and `python3`.

On Debian or Ubuntu:

```bash
sudo apt-get update && sudo apt-get install -y make nasm clang lld qemu-system-x86 ovmf mtools xorriso python3
```

Intermediate build files are written to `/tmp/swanos-build` and removed after image packing.

| Target | Description |
| --- | --- |
| `make` (`all`) | Builds `build/swanos.img` (16 MB FAT16 ESP), `build/swanos.iso` (hybrid GPT/El Torito UEFI ISO), and `build/data.img` (64 MB GPT SwanFS data disk). |
| `make iso` | Builds `build/swanos.iso` from `build/swanos.img`. |
| `make data` | Generates `build/data.img` using `tools/mkswanfs.py`. |
| `make run` | Boots `build/swanos.img` + `build/data.img` in QEMU with OVMF, xHCI USB input, and AC97 audio (`QEMU_AUDIO_GUI`, default `pa,in.voices=0`). |
| `make run-iso` | Boots `build/swanos.iso` + `build/data.img` in QEMU as a CD-ROM with the same USB and audio configuration. |
| `make run-headless` | Boots `build/swanos.img` + `build/data.img` with `-display none`, `-serial stdio`, and `QEMU_AUDIO_HEADLESS` (default `none`), printing COM1 logs (`0x3F8`, `115200 8N1`). |
| `make test` | Builds all images and runs `python3 tests/run_tests.py` (forwards `OVMF_CODE` and `OVMF_VARS` overrides). |
| `make test-fast` | Builds all images and runs static checks only (`tests/run_tests.py --skip-qemu`). |
| `make clean` | Removes `build/` and `/tmp/swanos-build`. |

To boot on real hardware, write `build/swanos.iso` to a USB drive and boot in UEFI mode with Secure Boot disabled.

### Troubleshooting

- If no QEMU window opens, verify that `DISPLAY` or `WAYLAND_DISPLAY` is set.
- If OVMF firmware is not found, check that `/usr/share/OVMF/OVMF_CODE_4M.fd` and `/usr/share/OVMF/OVMF_VARS_4M.fd` exist, or pass `OVMF_CODE` and `OVMF_VARS` overrides to `make`.
- If QEMU fails to initialize audio, run with `QEMU_AUDIO_GUI=none`.

### Automated Tests

`tests/run_tests.py` validates version macros in `src/version.inc`, `build/swanos.img`, `build/swanos.iso`, `build/data.img` (GPT CRC32 + SwanFS primary/backup superblock CRC32C + seeded files), and PE32+ headers (including `.reloc` `DIR64` base relocations). Unless `--skip-qemu` is passed, it boots headlessly across 256 MiB and 512 MiB RAM configurations to verify:

- COM1 self-test invariants (PMM, VMM, heap, RTC, IRQ/PIT, storage, VFS, SwanFS WAL crash replay, GUI)
- Framebuffer rendering, animation, and live PS/2 input
- AC97 48 kHz stereo PCM WAV output
- USB HID input across xHCI (with hub), EHCI, OHCI, UHCI, and live xHCI hot-plug
- Persistent AHCI + SwanFS read/write across reboot
- NVMe PCIe controller R/W/flush (`-device nvme`)
- Legacy IDE / ATA PIO fallback R/W/flush (`-machine pc`)
- USB Mass Storage (BOT + SCSI) on xHCI and live hot-plug auto-mount/unmount (`D:\`) on EHCI

## Project Structure

```text
Makefile              Build, QEMU run, and test rules.
src/version.inc       Version macros shared by the build and kernel.
src/apps/             Desktop applications (File Explorer, Terminal, Calculator, Notes, Clock).
src/arch/             64-bit GDT/TSS, IDT exception handlers, IRQ stubs, and 8259 PIC driver.
src/boot/             UEFI entry point, GOP/ACPI/memory map capture, and Boot Services exit.
src/drivers/          Framebuffer, COM1 serial, PIT, RTC, PCI, AC97 audio, PS/2, and unified input/HID core.
src/drivers/i2c/      ACPI I2C enumeration, DesignWare APB I2C controller, and I2C HID driver.
src/drivers/storage/  Block core, CRC32/CRC32C, LRU block cache, GPT/MBR, RAMDisk, AHCI, NVMe, and ATA PIO.
src/drivers/usb/      USB core, xHCI/EHCI/OHCI/UHCI host controllers (control/intr/bulk), HID, and MSC (BOT/SCSI).
src/fs/               VFS core, SwanFS v1 (WAL), FAT12/16/32, RamFS, DevFS, and storage/hot-plug init.
src/graphics/         Fallback SSE2/x87 3D cube renderer.
src/gui/              Double-buffered graphics primitives, software cursor, and window manager.
src/kernel/           Kernel entry, C/C++ runtime glue, freestanding memory functions, and self-tests.
src/lib/              8x8 bitmap font and static string data.
src/mm/               Physical frame allocator, 4-level paging VMM, kernel heap, and C++ new/delete.
tools/                Host image generators (mkswanfs.py).
tests/                Automated Python test suite (run_tests.py).
build/                Generated swanos.img, swanos.iso, and data.img images (git-ignored).
```

## Roadmap

- ~~Native filesystem and disk layout~~ (Completed: SwanFS v1 + WAL, GPT, FAT12/16/32, VFS, AHCI/NVMe/IDE/USB-MSC)
- Native executable format, loader, and runtime model
- C++ toolchain support for external SwanOS user programs
- Support for running Windows `.exe` binaries (such as Notepad, Calculator, and Clock)

## Development Process

SwanOS is developed with AI assistance (Gemini in Antigravity). All changes are reviewed and verified manually by the maintainer (`alexutzusoft`).

## License & Credits

SwanOS is released under the [MIT License](LICENSE), Copyright (c) 2026 alexutzusoft.

External tools used for building and testing (not bundled): NASM (BSD-2-Clause), Clang/LLD (Apache-2.0 with LLVM Exception), QEMU (GPL-2.0), OVMF / EDK II (BSD-2-Clause-Patent), mtools (GPL-3.0), xorriso (GPL-3.0+), and Python (PSF License).
