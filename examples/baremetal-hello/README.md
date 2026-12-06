# Bare-metal hello

A real multiboot kernel written in Oskel and scaffolded with `oskelp new`. It
boots with no operating system underneath: the boot loader enters the image at
1 MiB, a 32-bit trampoline turns on long mode, and the Oskel program talks to
the machine through the hardware.

The program reads and reports:

- the multiboot memory map (`memSize()`), so the RAM line is real;
- the CPU vendor with `cpuid`;
- the time-stamp counter with `rdtsc`;
- the CMOS real-time clock through port I/O (`out 0x70` / `in 0x71`);
- the PIT timer interrupt: it waits for `clock()` to advance, which only
  happens when IRQ0 reaches the IDT and the handler returns with `iretq`;
- a million-iteration checksum timed with `rdtsc`.

Output goes to the 16550 UART at COM1, the serial console the prelude drives for
`print`.

## Build

From this directory:

```sh
oskelp build --target x86_64-freestanding-sysv
```

From the repository root:

```sh
oskelp build --target x86_64-freestanding-sysv \
  --manifest-path examples/baremetal-hello/oskel.toml
```

The image is `target/baremetal_hello` (ELF32/i386, multiboot 1). It is not a
Linux executable and the host cannot run it directly.

## Run

QEMU is the easiest machine to boot it on:

```sh
./scripts/run-qemu.sh
```

Or run QEMU directly:

```sh
qemu-system-x86_64 \
  -kernel target/baremetal_hello \
  -serial stdio -display none -no-reboot \
  -device isa-debug-exit,iobase=0x501,iosize=0x04
```

`isa-debug-exit` lets the kernel's `exit(0)` stop QEMU. QEMU maps guest exit
code `N` to `(N << 1) | 1`, so a successful boot leaves QEMU with status `1`;
the script normalizes that. Without the device the kernel halts the CPU and
QEMU keeps running until you press Ctrl+C.

Sample output (the RAM, CPU, TSC, RTC and cycle values depend on the host):

```text
Oskel bare metal
================

platform : freestanding / x86_64
RAM      : 127 MiB
CPU      : AuthenticAMD
TSC      : 201483698
RTC      : 2026-12-06 16:23:41
uptime   : 0 s

PIT IRQ0 : clock() advanced
sum      : 500000500000
cycles   : 9679020

halt
```

## Test

```sh
oskelp test
```

The test imports `baremetal_hello.report`, the pure formatting layer, and runs
on the development VM. The hardware module is not executed by `oskelp test` or
`oskelp run`: a VM cannot execute an `asm fn` body, and `memSize()` is
bare-metal only under `oskel build`.

## Layout

```text
baremetal-hello/
  oskel.toml                    package `baremetal_hello`
  oskel.lock                    no dependencies
  src/baremetal_hello/
    main.oskl                   the kernel entry and the boot report
    hardware.oskl               port I/O, CPUID, RDTSC and the CMOS RTC
    report.oskl                 pure hex/BCD/vendor formatting
  tests/report_test.oskl        the formatting tests
  scripts/run-qemu.sh           build-agnostic QEMU launcher
```

## On real hardware

The image is a normal multiboot 1 kernel, so GRUB or Limine can load it. Serial
output is on COM1 (115200 8N1 is a safe terminal setting; the prelude polls the
UART instead of programming a baud rate). `isa-debug-exit` does not exist on
real hardware, so `exit(0)` leaves the CPU halted; reset the machine to leave
the kernel. The kernel does not use a display, a disk or a keyboard.
