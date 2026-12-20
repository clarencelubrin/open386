# Open386 Emulator

https://github.com/user-attachments/assets/60e7365f-372c-4a02-82b6-1c287745c61f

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

## Status

Open386 is in early development. The emulator builds and parses its command line, but it does not boot anything yet.

| Milestone | Scope | Status |
|---|---|---|
| M0 | Scaffolding: repository layout, headers, stubs, build, unit-test harness | Done |
| M1 | Real-mode core: decoder, instruction handlers, memory, port I/O, BIOS, VGA text, PIC/PIT/8042/CMOS | Done |
| M2 | Protected mode: descriptors, GDT/LDT/IDT, privilege checks, gates, mode switching | In progress |
| M3 | ICS-OS boots: paging and TLB, task switching, ring 3, x87 interface | Planned |
| M4 | Interactive ICS-OS: keyboard, mouse, DMA, floppy controller | Planned |
| M5 | Complete 80386: virtual-8086 mode, every remaining opcode, VGA graphics | Planned |
| M6 | Tooling: GDB stub, monitor, differential tracing against QEMU | Planned |
| M7 | IA-32 expansion: i486 and Pentium CPU models | Planned |

## Requirements

- GCC or Clang with C11 support
- GNU make 4.0 or newer
- A Linux or other POSIX environment (WSL works)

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

## Usage

```
usage: open386 [options]
  -fda FILE           floppy A image (1.44 MB)
  -fdb FILE           floppy B image
  -hda FILE           IDE disk image (M7+)
  -bios FILE          real BIOS ROM instead of the built-in HLE BIOS (M6+)
  -m MB               RAM in MiB (default 64; '64M' accepted)
  -cpu MODEL[,+f,-f]  i386dx | i386-icsos (default) | i486dx | pentium, with feature overrides
  -mhz N              virtual core clock in MHz (default 33)
  -display KIND       none | term (default) | sdl
  -nographic          same as -display none
  -boot a|c           boot order: floppy first (default) or disk first
  -s                  GDB stub on port 1234
  -gdb PORT           GDB stub on PORT
  -S                  start stopped; wait for the debugger
  -trace LIST         cpu,regs,int,io,pf,task,bios,dev,mode,all
  -trace-file FILE    write the trace to FILE
  -max-insn N         stop after N instructions (tests)
  -vga-dump FILE      headless: write the VGA text buffer here on exit
  -log LEVEL          error | warn | info (default) | debug | trace
  -h                  show this help
```

## Tests

Build and run all unit tests.
```
make test
```

Each test binary is placed in `bin/tests/` and can also be run on its own.
```
./bin/tests/test_ioport
```

Tests for features from later milestones are reported as skipped until those milestones are implemented.

## Project Structure

```
open386/
├── src/
│   ├── cpu/        80386 core: registers, decoder, instruction handlers, segmentation,
│   │               paging, protection, interrupts, tasks, x87, debug registers
│   ├── mem/        physical memory, ROM, MMIO regions, A20 gate
│   ├── io/         I/O port bus
│   ├── dev/        PIC 8259, PIT 8254, 8042 keyboard, DMA 8237, FDC 82077, VGA,
│   │               CMOS/RTC, PC speaker, PCI, IDE, RTL8139
│   ├── bios/       high-level emulated BIOS services
│   ├── machine/    board wiring and the main run loop
│   ├── debugger/   disassembler, monitor, tracer, GDB stub
│   ├── ui/         display front ends (headless, terminal, SDL)
│   ├── util/       configuration and logging
│   └── main.c
├── tests/
│   ├── unit/       unit tests
│   └── asm/        assembly micro-tests (planned)
├── tools/          helper scripts (planned)
└── Makefile
```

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
