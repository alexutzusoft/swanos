> [!IMPORTANT]
> SwanOS is an early prototype. It boots into 64-bit long mode and opens a minimal interactive desktop with draggable windows, a Terminal shell, Calculator, Notes, Clock, AC97 PCM audio, and live system metrics.

# SwanOS — UEFI x86-64 OS (**NASM + C/C++**)

Minimal, modular operating system written in hybrid NASM x86-64 assembly and freestanding C/C++ (Clang + `lld-link`). It boots directly into 64-bit long mode via UEFI, allocates a GOP back buffer, exits Boot Services, and runs a smooth 3D spinning cube demo with `SwanOS` text.

> **Hybrid NASM + freestanding C/C++ today, zero standard C runtime.** Built as a native PE32+ `BOOTX64.EFI` with `.reloc` support using `nasm -f win64`, `clang`, and `lld-link` (Microsoft x64 ABI). Tested on WSL 2 Debian (trixie) with `qemu-system-x86_64` `10.0.13`, `nasm` `2.16.03`, `clang`/`lld` `19.1.7`, `ovmf`, `mtools`, and `xorriso` at `1280×800`. Expected to work on other x86-64 Linux hosts with the same toolchain and OVMF firmware paths.

## Install & Usage

**Requirements:** x86-64 Linux or WSL 2 (Debian/Ubuntu recommended), `make`, `nasm`, `clang`, `lld`, `qemu-system-x86`, `ovmf`, `mtools`, and `xorriso`. Live display output requires a graphical session (such as WSLg on Windows).

### 1. Install dependencies

On Debian or Ubuntu (including WSL 2), install the build and emulation tools:

```bash
sudo apt-get update && sudo apt-get install -y make nasm clang lld qemu-system-x86 ovmf mtools xorriso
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

SwanOS uses hybrid NASM assembly and freestanding C/C++ (Clang + `lld-link`) as it grows into a desktop OS featuring:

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
| `src/boot/efi_header.asm` | COFF64 assembly entry and module aggregator (`nasm -f win64`), linked by `lld-link` into `BOOTX64.EFI`. |
| `src/boot/boot.asm` | `efi_main` entry: locates GOP, allocates back buffer, exits Boot Services, calls `kernel_main`. |
| `src/arch/gdt.asm` | SwanOS-owned 64-bit GDT, TSS, and IST1 stack for `#DF`. |
| `src/arch/idt.asm` | 256-entry 64-bit IDT and CPU exception handlers (serial + screen dump). |
| `src/arch/irq.asm` | Port I/O helpers, interrupt control (`sti`/`cli`/`hlt`), and IRQ 0–15 stubs. |
| `src/arch/irq.h` | C/C++ declarations for port I/O, 8259 PIC, IRQ dispatcher, and PIT Ch0 timer. |
| `src/arch/pic.c` | Dual 8259 PIC remap (`0x20`–`0x2F`), masking, EOI, and spurious-safe IRQ dispatch. |
| `src/mm/pmm.asm` | `4 KiB` physical page frame bitmap allocator consuming UEFI conventional memory. |
| `src/mm/vmm.asm` | 4-level x86-64 paging (`PML4`–`PT`, `4 KiB` pages) with SwanOS-owned `CR3`. |
| `src/mm/heap.h` | Kernel heap API (`kmalloc`, `kcalloc`, `krealloc`, `kfree`, `heap_get_stats`). |
| `src/mm/heap.c` | Freestanding doubly-linked 16-byte aligned kernel heap with coalescing and growth. |
| `src/mm/new.cpp` | Global freestanding C++ `operator new`/`delete` backed by the kernel heap. |
| `src/kernel/kernel.asm` | Kernel entry: initializes framebuffer & cube, draws title, runs 60 FPS loop. |
| `src/kernel/swanos.h` | Freestanding C/C++ header declaring exported NASM kernel interfaces (`extern "C"`). |
| `src/kernel/runtime.c` | Freestanding C11 implementations of `memset`, `memcpy`, `memmove`, and `memcmp`. |
| `src/kernel/kernel_c.cpp` | Freestanding C++20 runtime check (`kernel_c_init`) logging via COM1 and exercising `.reloc`. |
| `src/drivers/framebuffer.asm` | Double-buffered GOP framebuffer driver (pixels, spans, rects, lines, scaled text). |
| `src/drivers/serial.asm` | Polling COM1 (`0x3F8`) 16550 UART serial driver (`115200 8N1`) for headless logging. |
| `src/drivers/pit.c` | PIT Channel 0 periodic IRQ 0 timer (100 Hz tick counter and uptime helper). |
| `src/drivers/pci.h` | Type 1 PCI configuration space scanner declarations. |
| `src/drivers/pci.c` | PCI config space read/write, device/class lookup, and bus-master I/O enable. |
| `src/drivers/ac97.h` | Intel 82801AA AC97 real PCM audio driver API declarations. |
| `src/drivers/ac97.c` | AC97 16-bit stereo 48 kHz DMA ring buffer driver with integer sine synthesis. |
| `src/drivers/ps2.h` | Shared 8042 PS/2 controller, keyboard, and mouse event/state API. |
| `src/drivers/ps2.c` | 8042 PS/2 controller init, bounded I/O waits, buffer flush, and aux write helper. |
| `src/drivers/keyboard.c` | PS/2 keyboard driver (IRQ 1, Scancode Set 1, modifiers, extended keys, ring buffer). |
| `src/drivers/mouse.c` | PS/2 mouse driver (IRQ 12, 3-byte packet decoder, screen clamping, ring buffer). |
| `src/drivers/timer.asm` | PIT Channel 2 one-shot timer for ~60 FPS frame pacing. |
| `src/graphics/cube.asm` | Pure assembly SSE2 + x87 3D spinning cube renderer with shading and edges. |
| `src/gui/gfx.h` | Freestanding GOP graphics primitives, clipping, bitmap text, cursor, and safe formatting helpers. |
| `src/gui/gfx.cpp` | Double-buffered back-buffer renderer, RGBX/BGRX encoder, software cursor, and fast present. |
| `src/gui/gui.h` | Minimalistic desktop window manager, widget, and palette declarations. |
| `src/gui/gui.cpp` | Heap-allocated windows, z-order, dragging, close/restore taskbar, buttons/labels, Welcome & Status windows. |
| `src/apps/apps.h` | Built-in desktop app lifecycle, window constructors, and launcher declarations. |
| `src/apps/terminal.cpp` | Terminal emulator with scrollback, history, blinking cursor, and built-in shell commands. |
| `src/apps/calculator.cpp` | 64-bit signed integer calculator with 4×5 button grid and keyboard support. |
| `src/apps/notes.cpp` | In-memory multi-line text editor with caret navigation, scrolling, and status strip. |
| `src/apps/clock.cpp` | System uptime clock and Start/Pause/Reset stopwatch mini app. |
| `src/lib/font.asm` | `8×8` ASCII bitmap font (`0x20`–`0x7E`, bit 0 leftmost). |
| `src/lib/strings.asm` | Null-terminated message strings (`msg_hello`, `msg_swanos`). |
| `tests/run_tests.py` | Zero-dependency automated test suite (static PE32+/ISO checks, QEMU boots, COM1 invariants, framebuffer animation). |
| `build/swanos.img` | Bootable 16 MB FAT disk image containing `/EFI/BOOT/BOOTX64.EFI` (built from source, git-ignored). |
| `build/swanos.iso` | Hybrid GPT/El Torito UEFI ISO image for VMs and USB flashing (built from source, git-ignored). |
| `LICENSE` | Repository license text. |

## Build & test from source

**Build requirements:** `make`, `nasm`, `clang`, `lld`, `mtools`, and `xorriso` (plus `qemu-system-x86` and `ovmf` to boot).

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

Run the automated test suite (static artifact/PE32+/ISO checks, headless QEMU boots for `.img`, `.iso`, and 512 MiB RAM scaling, COM1 self-tests, and GOP framebuffer animation check):

```bash
make test
```

Verified locally: `make clean && make && make test` produces `build/swanos.img` (`16,777,216` bytes) containing a `120,320`-byte PE32+ `BOOTX64.EFI` (`Machine=0x8664`, `Subsystem=10`, `EP=0x1000`, `.reloc` present with 24 `DIR64` entries) and passes `10/10` automated checks across artifact layout, QEMU boots (`.img`, `.iso`, `512M`), COM1 self-tests, live PS/2 keyboard + mouse input, animated desktop rendering, and AC97 PCM `.wav` waveform capture.

## Transparency

AI (**Gemini** in **Antigravity**) is used as the primary development medium for SwanOS. Because Gemini in Antigravity is very fast, releases come out quickly. Even with that speed, this project is not "vibe-coded": every change still goes through a mandatory checklist by the developer (`alexutzusoft`) to ensure it meets standards, stays clean, and works properly.

## Credits & Licenses

- **SwanOS** is licensed under the [MIT License](LICENSE) — Copyright (c) 2026 `alexutzusoft`.
- Built and tested with external tools (not bundled): **NASM** (BSD-2-Clause), **QEMU** (GPL-2.0), **OVMF / EDK II** (BSD-2-Clause-Patent), **mtools** (GPL-3.0), and **xorriso** (GPL-3.0+).
