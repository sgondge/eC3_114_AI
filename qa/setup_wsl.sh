#!/bin/bash
# One-time setup of the ecook3qa agent and the host simulation (qa/sim) in WSL2 (Ubuntu 22.04 or later).
#
#   1. In Windows PowerShell (once):   wsl --install -d Ubuntu-22.04
#   2. In the Ubuntu shell:            git clone https://github.com/sgondge/eC3_114_AI.git ~/eC3_114_AI
#                                      cd ~/eC3_114_AI && git checkout fw_1.1.4 && bash qa/setup_wsl.sh
#
# Work in the Linux clone (~/eC3_114_AI), not /mnt/c/...: WSL reads the Windows drive through a slow 9P bridge,
# which makes builds and runs several times slower. Keep the Windows/OneDrive copy for Keil; sync both through
# GitHub (push from one, pull in the other).
set -e
cd "$(dirname "$0")/.."

echo "== packages"
sudo apt-get update -q
sudo apt-get install -y -q gcc gcc-multilib make git python3 python3-pip python3-pytest cmake cppcheck clang-tidy qemu-user rsync

echo "== page 0 mapping (the simulated flash lives at address 0, like on the MCU)"
if [ "$(cat /proc/sys/vm/mmap_min_addr)" != "0" ]; then
    echo "vm.mmap_min_addr=0" | sudo tee /etc/sysctl.d/90-ecook3-sim.conf >/dev/null
    sudo sysctl -q -w vm.mmap_min_addr=0 || true
fi
echo "   mmap_min_addr = $(cat /proc/sys/vm/mmap_min_addr)  (if not 0, runs fall back to qemu-i386: slower but works)"

echo "== line endings (bash scripts must be LF)"
git config core.autocrlf input
for f in qa/sim/*.sh qa/setup_wsl.sh; do [ -f "$f" ] && sed -i 's/\r$//' "$f"; done

echo "== smoke test"
python3 -m pytest -q -p no:cacheprovider qa/tests/ecook3qa/test_agent.py
cd qa && python3 -m ecook3qa list | head -3 && echo "   ($(python3 -m ecook3qa list | wc -l) scenarios)"

cat <<'EOF'

Ready. Typical use (from ~/eC3_114_AI/qa):
  python3 -m ecook3qa all --scope full          # first run: builds the coverage map and history (~10-40 min)
  python3 -m ecook3qa all                       # after a change: only impacted scenarios + regression set
  python3 -m ecook3qa watch                     # continuous: re-run on every change, full run daily
  python3 -m ecook3qa all --variant bench-serial-off   # same tree with the bench serial line disabled
Reports: qa/data/ecook3qa/reports/latest.html (from Windows: \\wsl$\Ubuntu-22.04\home\<you>\eC3_114_AI\qa\data\ecook3qa\reports\)
Test gaps for Claude Code: qa/generated/ecook3qa/CLAUDE_TASKS.md
EOF
