> [!IMPORTANT]
> SwanOS is an early prototype. It boots into 64-bit long mode and renders a double-buffered spinning 3D cube with `SwanOS` centered below it at ~60 FPS.

# SwanOS — bare-metal assembly OS (**UEFI x86-64**)

Minimal, modular operating system written in pure NASM x86-64 assembly. It boots directly into 64-bit long mode via UEFI, allocates a GOP back buffer, exits Boot Services, and runs a smooth 3D spinning cube demo with `SwanOS` text.

> **Pure assembly today, zero C runtime** (C/C++ planned for the future). Tested on WSL 2 Debian (trixie) with `qemu-system-x86_64` `10.0.13`, `nasm` `2.16.03`, `ovmf`, `mtools`, and `xorriso` at `1280×800`. Expected to work on other x86-64 Linux hosts with the same toolchain and OVMF firmware paths.

## Install & Usage

**Requirements:** x86-64 Linux or WSL 2 (Debian/Ubuntu recommended), `make`, `nasm`, `qemu-system-x86`, `ovmf`, `mtools`, and `xorriso`. Live display output requires a graphical session (such as WSLg on Windows).

### 1. Install dependencies

On Debian or Ubuntu (including WSL 2), install the build and emulation tools:

```bash
sudo apt-get update && sudo apt-get install -y make nasm qemu-system-x86 ovmf mtools xorriso
```

### 2. Build and boot in QEMU

Run the default target from the repository root to build `build/swanos.img` and `build/swanos.iso` and open the disk image in QEMU:

```bash
make run
```

To boot the hybrid UEFI ISO instead:

```bash
make run-iso
```

To test on real hardware, flash `build/swanos.iso` to a USB drive (e.g., with Rufus in DD/ISO mode, balenaEtcher, or Ventoy) and boot in **UEFI mode** with **Secure Boot disabled**.

SwanOS clears the screen to `#10141C`, renders centered `SwanOS` text in `#F2F5F9` (`4×` scaled `8×8` bitmap font), and animates a shaded, back-face culled 3D cube with crisp `#C6E2FF` edges using double buffering and PIT Channel 2 frame pacing (~60 FPS). Close the QEMU window to exit.

- **No QEMU window opens:** Confirm `DISPLAY` or `WAYLAND_DISPLAY` is set (WSLg must be active in WSL 2).
- **Missing OVMF firmware error:** Check that `/usr/share/OVMF/OVMF_CODE_4M.fd` and `/usr/share/OVMF/OVMF_VARS_4M.fd` exist, or override `OVMF_CODE` and `OVMF_VARS` on the `make` command line.
- **Headless serial logs:** `make run-headless` prints boot diagnostics over COM1 (`0x3F8`, `115200 8N1`).

## Goals

SwanOS starts in pure assembly today, with plans to use C/C++ in the future as it grows into a desktop OS featuring:

- **GUI** — modern, minimalistic graphical interface.
- **Apps** — native desktop applications.
- **Custom filesystem** — SwanOS-native disk and file layout.
- **Custom app system** — native executable format, loader, and runtime model.
- **C++ compiler support** — toolchain support for writing SwanOS programs in C++.
- **Windows `.exe` support** — running simple Windows executables (such as Notepad, Calculator, and Clock) on SwanOS.

## Files

| Path | Description |
| --- | --- |
| `Makefile` | Builds `build/swanos.img` and `build/swanos.iso`, and launches QEMU with OVMF. |
| `src/version.inc` | Single source of truth for `SWANOS_VERSION` and numeric version macros. |
| `src/boot/efi_defs.inc` | UEFI struct offsets, status codes, and `BootInfo` layout. |
| `src/boot/efi_header.asm` | Pure NASM PE32+ header emitting `BOOTX64.EFI` with `nasm -f bin`. |
| `src/boot/boot.asm` | `efi_main` entry: locates GOP, allocates back buffer, exits Boot Services, calls `kernel_main`. |
| `src/arch/gdt.asm` | SwanOS-owned 64-bit GDT, TSS, and IST1 stack for `#DF`. |
| `src/arch/idt.asm` | 256-entry 64-bit IDT and CPU exception handlers (serial + screen dump). |
| `src/mm/pmm.asm` | `4 KiB` physical page frame bitmap allocator consuming UEFI conventional memory. |
| `src/mm/vmm.asm` | 4-level x86-64 paging (`PML4`–`PT`, `4 KiB` pages) with SwanOS-owned `CR3`. |
| `src/kernel/kernel.asm` | Kernel entry: initializes framebuffer & cube, draws title, runs 60 FPS loop. |
| `src/drivers/framebuffer.asm` | Double-buffered GOP framebuffer driver (pixels, spans, rects, lines, scaled text). |
| `src/drivers/serial.asm` | Polling COM1 (`0x3F8`) 16550 UART serial driver (`115200 8N1`) for headless logging. |
| `src/drivers/timer.asm` | PIT Channel 2 one-shot timer for ~60 FPS frame pacing. |
| `src/graphics/cube.asm` | Pure assembly SSE2 + x87 3D spinning cube renderer with shading and edges. |
| `src/lib/font.asm` | `8×8` ASCII bitmap font (`0x20`–`0x7E`, bit 0 leftmost). |
| `src/lib/strings.asm` | Null-terminated message strings (`msg_hello`, `msg_swanos`). |
| `build/swanos.img` | Bootable 16 MB FAT disk image containing `/EFI/BOOT/BOOTX64.EFI` (built from source, git-ignored). |
| `build/swanos.iso` | Hybrid GPT/El Torito UEFI ISO image for VMs and USB flashing (built from source, git-ignored). |
| `LICENSE` | Repository license text. |

## Build & test from source

**Build requirements:** `make`, `nasm`, `mtools`, and `xorriso` (plus `qemu-system-x86` and `ovmf` to boot).

Build both the disk image and the hybrid ISO (all intermediates stay in `/tmp/swanos-build` and are removed after packing):

```bash
make clean && make
```

Check the image and ISO contents:

```bash
ls -la build/
mdir -i build/swanos.img ::/EFI/BOOT
xorriso -indev build/swanos.iso -report_el_torito plain -ls /EFI/BOOT
```

Boot with QEMU headless (for monitor-based checks such as `screendump` and `info registers`):

```bash
make run-headless
```

Verified locally: `make clean && make` produces `build/swanos.img` (`16,777,216` bytes) containing a `45,056`-byte PE32+ `BOOTX64.EFI` (`Machine=0x8664`, `Subsystem=10`, `EP=0x1000`). Under QEMU + OVMF at `1280×800`, the shaded 3D cube rotates smoothly above centered `SwanOS` text with zero flicker.

## Transparency

AI (**Gemini** in **Antigravity**) is used as the primary development medium for SwanOS. This project is not "vibe-coded": every change is reviewed against a mandatory checklist by the developer (`alexutzusoft`) to ensure it meets standards, stays clean, and works properly.

## Credits & Licenses

- **SwanOS** is licensed under the [MIT License](LICENSE) — Copyright (c) 2026 `alexutzusoft`.
- Built and tested with external tools (not bundled): **NASM** (BSD-2-Clause), **QEMU** (GPL-2.0), **OVMF / EDK II** (BSD-2-Clause-Patent), **mtools** (GPL-3.0), and **xorriso** (GPL-3.0+).
