#!/bin/bash
# Build the host simulation against a firmware tree.
#   qa/sim/build.sh <firmware-root> <output-binary> [extra -D flags for the tests]
# Needs: gcc with 32-bit support (gcc-multilib), Linux. Run the binary as root or with
# vm.mmap_min_addr=0 (the simulated flash is mapped at address 0, like on the MCU).
set -e
SIM=$(cd "$(dirname "$0")" && pwd)
FW=$(cd "$1" && pwd); OUT=$2; shift 2
# Optional (used by the QA agent, qa/):
#   SIM_OBJDIR=<dir>      keep objects there (coverage .gcda/.gcno, -fstack-usage .su files)
#   SIM_FW_CFLAGS="..."   extra flags for the firmware objects, e.g. --coverage -fstack-usage
#   SIM_LDFLAGS="..."     extra link flags
#   SIM_MONITOR=1         link sim_mon.c (heap tracking via --wrap, main-loop stall, per-scenario line)
if [ -n "$SIM_OBJDIR" ]; then B=$SIM_OBJDIR; mkdir -p "$B"; KEEP=1; else B=$(mktemp -d); KEEP=0; fi
MON_OBJ=""; MON_LD=""
INC="-I$SIM/stubs -I$SIM -I$FW -I$FW/library -I$FW/library/Device/Holtek/HT32F5xxxx/Include -I$FW/library/HT32F5xxxx_Driver/inc -I$FW/library/HT32_TouchKey_Library/inc -I$FW/utilities -I$FW/utilities/common -I$FW/project/AP"
DEF="-DUSE_HT32_DRIVER -DUSE_HT32F54253_SK -DUSE_HT32F54243_53 -DUSE_MEM_HT32F54253 -DUSE_HT32_CHIP=20 -DUSE_LIBCFG_RAM_SIZE=0x4000 -DSIM_HOST"
CF="-m32 -std=gnu99 -O0 -g -w -fno-builtin -fno-pie -Werror=implicit-function-declaration"
# case-insensitive includes used by the Windows build
mkdir -p $B/ci; ln -sf $FW/project/AP/Utils.h $B/ci/utils.h; ln -sf $FW/project/AP/gsm.h $B/ci/GSM.h; ln -sf $FW/project/AP/Payload.h $B/ci/payload.h
INC="$INC -I$B/ci"
for f in main FSM Payload Utils EEPROM ota_commands ota_backup RTC BFTM0 eCooker stove_stats gsm cli USART1 GPIO dbg_log; do
  R="-DGPTM0_ProcessEvents=sim_GPTM0_PE_wait"; [ $f = main ] && R="-DGPTM0_ProcessEvents=sim_GPTM0_PE_main -Dmain=fw_main"
  STD=""; [ $f = cli ] && STD="-std=c99"
  gcc $CF $STD $INC $DEF $R $SIM_FW_CFLAGS -Dprintf=sim_printf -c $FW/project/AP/$f.c -o $B/$f.o
done
gcc $CF $INC $DEF -c $FW/project/AP/GPTM0.c -o $B/GPTM0.o
gcc $CF $INC $DEF $SIM_FW_CFLAGS -DGPTM0_ProcessEvents=sim_GPTM0_PE_wait -c $FW/utilities/UART0.c -o $B/UART0.o
gcc $CF $INC $DEF -c $FW/utilities/common/memory_utils.c -o $B/memory_utils.o
gcc $CF $INC $DEF -c $SIM/stubs/cJSON.c -o $B/cJSON.o
for f in sim_core sim_modem sim_fw sim_stubs_void tests; do gcc $CF $INC $DEF "$@" -c $SIM/$f.c -o $B/sim_$f.o; done
if [ "$SIM_MONITOR" = 1 ]; then
  gcc $CF $INC $DEF -c $SIM/sim_mon.c -o $B/sim_mon.o
  MON_LD="-Wl,--wrap=malloc,--wrap=free,--wrap=calloc,--wrap=realloc"
else rm -f $B/sim_mon.o; fi
gcc -m32 -no-pie $B/*.o -o $OUT -lm $MON_LD $SIM_LDFLAGS
[ $KEEP = 1 ] || rm -rf $B
echo "built $OUT"
