#!/bin/sh
# Boot the kernel under QEMU and normalize the isa-debug-exit status.
set -eu

project=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
kernel="${1:-$project/target/baremetal_hello}"

if ! command -v qemu-system-x86_64 >/dev/null 2>&1; then
  echo "qemu-system-x86_64 is not on PATH" >&2
  exit 127
fi

if [ ! -f "$kernel" ]; then
  echo "missing $kernel; run 'oskelp build --target x86_64-freestanding-sysv --manifest-path $project/oskel.toml'" >&2
  exit 1
fi

set +e
qemu-system-x86_64 \
  -kernel "$kernel" \
  -serial stdio \
  -display none \
  -no-reboot \
  -device isa-debug-exit,iobase=0x501,iosize=0x04
status=$?
set -e

# QEMU reports a guest exit code N as (N << 1) | 1, so a successful kernel
# leaves QEMU with status 1.
if [ "$status" -ne 1 ]; then
  echo "kernel failed (QEMU status $status)" >&2
  exit "$status"
fi
