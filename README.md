# SwanOS

SwanOS is an x86-64 UEFI operating system written in NASM assembly and freestanding C11/C++20, compiled with Clang and linked by `lld-link` into a PE32+ `BOOTX64.EFI` binary with no standard C runtime.

On boot, the kernel captures the UEFI GOP framebuffer, ACPI RSDP, and memory map, exits Boot Services, and initializes its own GDT, IDT, memory managers, kernel heap, and device drivers (PIC, PIT, RTC, AC97 audio, PS/2, USB xHCI/EHCI/OHCI/UHCI, and I2C HID). It then launches a double-buffered desktop window manager with draggable windows, a taskbar UTC clock, and built-in Welcome, System Status, Terminal, Calculator, Notes, and Clock windows. If GUI initialization fails, it falls back to a 3D spinning cube loop.

## Build, Run & Test

Requires an x86-64 Linux host (or WSL 2 with WSLg for GUI output) and `make`, `nasm`, `clang`, `lld`, `qemu-system-x86`, `ovmf`, `mtools`, `xorriso`, and `python3`.

On Debian or Ubuntu:

```bash
sudo apt-get update && sudo apt-get install -y make nasm clang lld qemu-system-x86 ovmf mtools xorriso python3
```

Intermediate build files are written to `/tmp/swanos-build` and removed after image packing.

| Target | Description |
| --- | --- |
| `make` (`all`) | Builds `build/swanos.img` (16 MB FAT image) and `build/swanos.iso` (hybrid GPT/El Torito UEFI ISO). |
| `make iso` | Builds `build/swanos.iso` from `build/swanos.img`. |
| `make run` | Boots `build/swanos.img` in QEMU with OVMF, xHCI USB input, and AC97 audio (`QEMU_AUDIO_GUI`, default `pa,in.voices=0`). |
| `make run-iso` | Boots `build/swanos.iso` in QEMU as a CD-ROM with the same USB and audio configuration. |
| `make run-headless` | Boots `build/swanos.img` with `-display none`, `-serial stdio`, and `QEMU_AUDIO_HEADLESS` (default `none`), printing COM1 logs (`0x3F8`, `115200 8N1`). |
| `make test` | Builds both images and runs `python3 tests/run_tests.py` (forwards `OVMF_CODE` and `OVMF_VARS` overrides). |
| `make test-fast` | Builds both images and runs static checks only (`tests/run_tests.py --skip-qemu`). |
| `make clean` | Removes `build/` and `/tmp/swanos-build`. |

To boot on real hardware, write `build/swanos.iso` to a USB drive and boot in UEFI mode with Secure Boot disabled.

### Troubleshooting

- If no QEMU window opens, verify that `DISPLAY` or `WAYLAND_DISPLAY` is set.
- If OVMF firmware is not found, check that `/usr/share/OVMF/OVMF_CODE_4M.fd` and `/usr/share/OVMF/OVMF_VARS_4M.fd` exist, or pass `OVMF_CODE` and `OVMF_VARS` overrides to `make`.
- If QEMU fails to initialize audio, run with `QEMU_AUDIO_GUI=none`.

### Automated Tests

`tests/run_tests.py` validates version macros in `src/version.inc`, image and hybrid ISO layouts, and PE32+ headers (including `.reloc` `DIR64` base relocations). Unless `--skip-qemu` is passed, it also boots both images headlessly across 256 MiB and 512 MiB RAM configurations to verify COM1 self-test invariants (PMM, VMM, heap, RTC, IRQ/PIT, GUI), framebuffer updates, PS/2 and USB HID input (xHCI, EHCI, UHCI, OHCI, and xHCI hot-plug), and AC97 PCM WAV output.

## Project Structure

```text
Makefile              Build, QEMU run, and test rules.
src/version.inc       Version macros shared by the build and kernel.
src/apps/             Built-in desktop applications (Terminal, Calculator, Notes, Clock).
src/arch/             64-bit GDT/TSS, IDT exception handlers, IRQ stubs, and 8259 PIC driver.
src/boot/             UEFI entry point, GOP/ACPI/memory map capture, and Boot Services exit.
src/drivers/          Framebuffer, COM1 serial, PIT, RTC, PCI, AC97 audio, PS/2, and unified input/HID core.
src/drivers/i2c/      ACPI I2C enumeration, DesignWare APB I2C controller, and I2C HID driver.
src/drivers/usb/      USB core, xHCI/EHCI/OHCI/UHCI host controllers, and USB HID class driver.
src/graphics/         Fallback SSE2/x87 3D cube renderer.
src/gui/              Double-buffered graphics primitives, software cursor, and window manager.
src/kernel/           Kernel entry, C/C++ runtime glue, freestanding memory functions, and self-tests.
src/lib/              8x8 bitmap font and static string data.
src/mm/               Physical frame allocator, 4-level paging VMM, kernel heap, and C++ new/delete.
tests/                Automated Python test suite (run_tests.py).
build/                Generated swanos.img and swanos.iso images (git-ignored).
```

## Roadmap

- Native filesystem and disk layout
- Native executable format, loader, and runtime model
- C++ toolchain support for external SwanOS user programs
- Support for running Windows `.exe` binaries (such as Notepad, Calculator, and Clock)

## Development Process

SwanOS is developed with AI assistance (Gemini in Antigravity). All changes are reviewed and verified manually by the maintainer (`alexutzusoft`).

## License & Credits

SwanOS is released under the [MIT License](LICENSE), Copyright (c) 2026 alexutzusoft.

External tools used for building and testing (not bundled): NASM (BSD-2-Clause), Clang/LLD (Apache-2.0 with LLVM Exception), QEMU (GPL-2.0), OVMF / EDK II (BSD-2-Clause-Patent), mtools (GPL-3.0), xorriso (GPL-3.0+), and Python (PSF License).