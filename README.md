<div align="center">
<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/open386-logo-dark.svg">
    <img src="assets/open386-logo-light.svg" alt="Open386" height="72">
  </picture>
</p>  
  
https://github.com/user-attachments/assets/60e7365f-372c-4a02-82b6-1c287745c61f

<sub>Open386 demo of BASIC interpreter running next to the instruction trace, F-Bird and Space Invaders-style game. </sub>

[![License: GPL v2](https://img.shields.io/badge/license-GPLv2-blue.svg)](LICENSE)
![Language: C](https://img.shields.io/badge/language-C-00599C.svg?logo=c)
![Platform: Linux](https://img.shields.io/badge/platform-linux-E95420.svg?logo=linux&logoColor=white)
![Platform: Windows](https://img.shields.io/badge/platform-windows-0078D4.svg)
[![Platform: Web](https://img.shields.io/badge/platform-web-654FF0.svg?logo=webassembly&logoColor=white)](https://clarencelubrin.github.io/open386/)
![Status: WIP](https://img.shields.io/badge/status-work_in_progress-orange.svg)

</div>

Open386 is an Intel 386 emulator implemented in C. It includes an emulation of the Intel 386 processor, support for I/O devices, paging and segmentation. This emulator is designed to run the ICS-OS operating system.


The goal is a faithful software model of the 80386 written in portable C11, wrapped in just enough PC-compatible hardware to boot the ICS-OS floppy image through GRUB Legacy to its interactive console. The CPU core is built on a model and feature-flag layer, so later IA-32 features (i486, Pentium) can be turned on without changing the core.

## Why

ICS-OS is taught on *QEMU*, which works but is a black box to students.
Open386 aims to be a readable, well-commented model of the 386 and the PC hardware
around it, so that you can follow ICS-OS from the first BIOS instruction to the shell.
It also serves as an educational tool on simulating the hardware mechanisms that the CPU provide to system developers. 

## Design

**CPU models and feature flags.** The core doesn't hard-code "386". Each CPU model
(`i386dx`, `i386-icsos`, `i486dx`, `pentium`) is a set of feature flags, and handlers
check flags instead of model names. Adding i486 instructions later means adding flags,
not forking the core. Flags can be overridden from the command line:
`-cpu i386dx,+feature,-feature`.

**High-level BIOS.** Instead of running a real BIOS ROM, Open386 handles BIOS
interrupts ([INT 10h video, INT 13h disk, INT 16h keyboard]) in C. Real BIOS ROM support is planned for M6.

**Built for debugging.** Tracing is designed in from the start (`-trace cpu,io,int,...`),
and M6 adds a GDB stub and differential tracing against QEMU, so finding a divergence
means comparing two logs instead of guessing.

## Requirements

| Package | Needed for |
|---|---|
| GCC (or Clang) with C11, GNU make 4.0+ | building anything |
| SDL2 | the window display, `-display sdl` (the default) |
| ncurses, wide-character build (`ncursesw`) | the terminal display, `-display term` |
| NASM | the assembly tests, `make test-asm` |

The Makefile finds the display libraries through their config scripts, `ncursesw6-config`
and `sdl2-config`. Both ship in the development packages, so the runtime library alone is
not enough.

Open386 builds on Linux (WSL included) and on Windows. On Windows the compiler, make and SDL2
come from [MSYS2](https://www.msys2.org/). The terminal display is not available there, the
window display is.

## Setup

### 1. Install the packages

Ubuntu, Debian and WSL:

```bash
sudo apt update && sudo apt install build-essential libncurses-dev libsdl2-dev nasm
```

Other distributions (package names not tested here):

```bash
sudo dnf install gcc make ncurses-devel SDL2-devel nasm
```

```bash
sudo pacman -S base-devel ncurses sdl2 nasm
```

### 2. Check that the libraries are visible

```bash
make --version | head -1 && ncursesw6-config --version && sdl2-config --version
```

make must be 4.0 or newer. If either config script is "not found", that display will be
left out of the build.

### Windows

Install [MSYS2](https://www.msys2.org/), open **MSYS2 UCRT64** from the Start menu and install
the packages there:

```bash
pacman -S --needed git make mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-SDL2
```

Use the UCRT64 shell for building, the plain MSYS shell has no compiler on its path.

## Build

Optional: Clean previous builds
```
make clean
```

Build from the source. This builds the emulator and the unit tests.
```
make
```

Run the executable.
```
./bin/open386 -fda <FLOPPY_IMAGE>
```

For example, to boot the ICS-OS demo floppy with 64 MiB of RAM:
```
./bin/open386 -fda ics-os-demo-floppy.img -m 64
```

Clean the build files (if you want to rebuild from source).
```
make clean
```

## Building on Windows

In the **MSYS2 UCRT64** shell the commands are the same:

```bash
make
```

This writes `bin/open386.exe` and the unit tests. The program is a single file: SDL2 is linked
into it, so it needs no DLL beside it and can be copied to another Windows PC. It keeps its
console, so the log and the usage text show in the terminal it was started from.

```
bin\open386.exe -fda <FLOPPY_IMAGE>
```

The terminal display needs ncurses and is left out on Windows.

### From WSL

With MSYS2 installed on the Windows side, the Windows program can be built without leaving WSL:

```bash
make windows
```

```bash
make windows-test
```

`make windows` copies the sources to a folder inside MSYS2, builds them with its compiler and
leaves the result at `bin/open386.exe`. `make windows-test` also runs the unit tests on Windows.
MSYS2 is looked for at `/mnt/c/msys64`, set `WIN_MSYS` if it is somewhere else. A program built
this way takes Windows paths for its images, such as `C:\images\dos.img`.

## Building without a display library

Detection is automatic, but either display can be forced off:

```bash
make clean && make SDL=0
```

```bash
make clean && make CURSES=0
```

## Usage

```
usage: open386 [options]
  -fda FILE         floppy A image (1.44 MB)         -fdb FILE   floppy B image
                    repeat -fda to queue more disks for drive A, the swap key puts the next one in
                    (Ctrl+Alt+F in the sdl window, Ctrl+\ in the terminal)
  -hda FILE         hard disk image, through the BIOS only
  -int13-ext        INT 13h extensions for the hard disk (LBA access past the CHS limit)
  -bios FILE        real BIOS ROM instead of the built-in HLE BIOS (M6+)
  -m MB             RAM in MiB (default 64; '64M' accepted)
  -cpu MODEL[,+f,-f]  i386dx | i386-icsos (default) | i486dx | pentium, with feature overrides
  -mhz N            virtual core clock in MHz (default 33)
  -display KIND     none | term | sdl (default)      -nographic  same as -display none
                    (and web, the page's canvas in the web build)
  -boot a|c         boot from the floppy (a) or the hard disk (c) only, an error if it cannot boot
                    without it the floppy is tried first, then the hard disk
  -s                GDB stub on port 1234            -gdb PORT   GDB stub on PORT
  -S                start stopped; wait for the debugger
  -trace LIST       cpu,regs,int,io,pf,task,bios,dev,mode,all   -trace-file FILE
  -idle-skip        skip ahead while the guest only polls the BIOS clock or the retrace, for a host that
                    holds guest time to real time (the web build). Elsewhere such a guest races.
  -max-insn N       stop after N instructions (tests)
  -vga-dump FILE    headless: write the VGA text buffer here on exit
  -log LEVEL        error | warn | info (default) | debug | trace
  -h                this help
```

In the sdl window a click captures the mouse for the guest and Ctrl+Alt+G gives it back.

## Tests

Build and run all unit tests.
```
make test
```

Each test binary is placed in `bin/tests/` and can also be run on its own.
```
./bin/tests/test_ioport
```

The same tests build and run on Windows, with `make test` in the MSYS2 UCRT64 shell or
`make windows-test` from WSL.

Tests for features from later milestones are reported as skipped until those milestones are implemented.

## License

Copyright (C) 2026 Clarence U. Lubrin

Open386 is free software: you can redistribute it and/or modify it under the terms of the
GNU General Public License as published by the Free Software Foundation, either version 2
of the License, or (at your option) any later version. It is distributed WITHOUT ANY
WARRANTY; see [LICENSE](LICENSE) for the full text (`SPDX-License-Identifier: GPL-2.0-or-later`).

Third-party code:
- `src/dev/vga_font.c`: the CP437 8x16 VGA font from the Linux kernel
  ([`lib/fonts/font_8x16.c`](https://github.com/torvalds/linux/blob/master/lib/fonts/font_8x16.c)),
  licensed GPL-2.0-only. Because it is included, Open386 builds are distributed under GPL-2.0.

## Citations

- Intel Corporation. (1986). 80386 programmer’s reference manual. https://pdos.csail.mit.edu/6.828/2011/readings/i386.pdf
- Intel Corporation. (1988). 8259A programmable interrupt controller (8259A/8259A-2) (Order No. 231468-003) [Data sheet]. https://pdos.csail.mit.edu/6.828/2010/readings/hardware/8259A.pdf
- Intel Corporation. (1993). 8254 programmable interval timer (Order No. 231164-005) [Data sheet]. https://www.scs.stanford.edu/10wi-cs140/pintos/specs/8254.pdf
- Intel Corporation. (1994). 82077AA CHMOS single-chip floppy disk controller (Order No. 290166-007) [Datasheet]. http://www.osdever.net/documents/82077AA_FloppyControllerDatasheet.pdf
- Intel Corporation. (2026). Intel® 64 and IA-32 architectures software developer’s manual: Combined volumes 1, 2A, 2B, 2C, 2D, 3A, 3B, 3C, 3D, and 4 (Order No. 325462-093US). https://cdrdv2-public.intel.com/929349/325462-093-sdm-vol-1-2abcd-3abcd-4.pdf
- Intel Corporation. (n.d.). Intel 8042 [Data sheet]. DOS Days. https://www.dosdays.co.uk/media/intel/Intel%208042.pdf
- Motorola, Inc. (1984). MC146818A real-time clock plus RAM (RTC) [Data sheet]. NXP Semiconductors. https://www.nxp.com/docs/en/data-sheet/MC146818.pdf
- Neal, J. (1998). VGA chipset reference. FreeVGA Project. http://www.osdever.net/FreeVGA/vga/vga.htm
- srg-ics-uplb. (n.d.). ics-os: An instructional operating system [Computer software]. GitHub. Retrieved November 2, 2026, from https://github.com/srg-ics-uplb/ics-os
