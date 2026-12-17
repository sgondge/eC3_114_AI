#!/bin/bash
# Build the host simulation from this tree and run it.
#   qa/sim/run.sh              all scenarios
#   qa/sim/run.sh T7           only scenarios whose ID starts with T7
# Needs gcc-multilib. The simulated flash sits at address 0 like on the MCU; where the kernel refuses a
# mapping at page 0 (vm.mmap_min_addr, or a security module), it runs under user-mode QEMU instead
# (apt install qemu-user), which gives the 32-bit binary its own address space.
set -e
SIM=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-/tmp/ecook3_sim}
bash "$SIM/build.sh" "$SIM/../.." "$OUT" >/dev/null
if "$OUT" __none__ >/dev/null 2>&1; then exec "$OUT" "$@"; fi
if ! command -v qemu-i386 >/dev/null; then
    echo "page 0 cannot be mapped here and qemu-i386 is not installed (apt install qemu-user)" >&2; exit 2
fi
exec qemu-i386 -B 0x100000000 -L / "$OUT" "$@"
