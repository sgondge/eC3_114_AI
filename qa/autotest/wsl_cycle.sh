#!/bin/bash
# One ecook3qa cycle for qa/autotest/autotest.py, run inside WSL2 (or any Linux).
#   wsl_cycle.sh <repo path> <full|impacted> [extra ecook3qa args]
#
# When the repo is on the Windows drive (/mnt/c/...), it is mirrored into the Linux file system first
# (~/.ecook3qa/mirror): building and running over the 9P bridge is several times slower. The history database stays
# in ~/.ecook3qa/data. Reports, the regression set and the generated test gaps are copied back into the Windows tree
# (qa/data/ecook3qa/reports, qa/regression_set.json, qa/generated/ecook3qa), which stays the source of truth.
#
# Exit: 0 no new problems, 1 new problems, 3 Linux side not set up (run qa/setup_wsl.sh), other = error.
set -u
SRC=${1:?repo path}; SCOPE=${2:-impacted}; shift 2 || true
STATE=${ECOOK3QA_HOME:-$HOME/.ecook3qa}

missing=""
for t in python3 gcc git; do command -v $t >/dev/null || missing="$missing $t"; done
if [ -z "$missing" ] && ! echo 'int main(void){return 0;}' | gcc -m32 -x c - -o /tmp/.ecook3qa_m32 2>/dev/null; then
    missing="$missing gcc-multilib"
fi
if [ -n "$missing" ]; then
    echo "SETUP NEEDED: missing$missing. In WSL: cd $SRC && bash qa/setup_wsl.sh"
    exit 3
fi

if [[ "$SRC" == /mnt/* ]]; then
    WORK="$STATE/mirror"
    mkdir -p "$WORK"
    echo "== mirror $SRC -> $WORK"
    if command -v rsync >/dev/null; then
        for d in project utilities library .git; do
            [ -e "$SRC/$d" ] && rsync -a --delete "$SRC/$d" "$WORK/"
        done
        rsync -a --delete --exclude 'data/' --exclude '.tools/' --exclude '__pycache__/' --exclude 'generated/ecook3qa/' \
              "$SRC/qa/" "$WORK/qa/"
    else
        echo "   (rsync not installed: full copy; apt install rsync makes this incremental)"
        rm -rf "$WORK.new" && mkdir -p "$WORK.new"
        for d in project utilities library .git; do [ -e "$SRC/$d" ] && cp -a "$SRC/$d" "$WORK.new/"; done
        tar -C "$SRC" --exclude='qa/data' --exclude='qa/.tools' --exclude='__pycache__' -cf - qa | tar -C "$WORK.new" -xf -
        [ -d "$WORK/qa/generated/ecook3qa" ] && mkdir -p "$WORK.new/qa/generated" && cp -a "$WORK/qa/generated/ecook3qa" "$WORK.new/qa/generated/"
        rm -rf "$WORK" && mv "$WORK.new" "$WORK"
    fi
    # Windows checkouts may carry CRLF: scripts must be LF; git compares with CRLF normalised
    find "$WORK/qa" -name '*.sh' -exec sed -i 's/\r$//' {} +
    git -C "$WORK" config core.autocrlf true 2>/dev/null
    export ECOOK3QA_DATA=${ECOOK3QA_DATA:-$STATE/data}
    COPY_BACK=1
else
    WORK="$SRC"
    COPY_BACK=0
fi

cd "$WORK/qa" || exit 2
echo "== ecook3qa all --scope $SCOPE ($(date '+%F %T'))"
python3 -m ecook3qa all --scope "$SCOPE" --trigger auto "$@"
rc=$?

if [ $COPY_BACK = 1 ]; then
    echo "== copy results back to $SRC/qa"
    DATA=$ECOOK3QA_DATA
    mkdir -p "$SRC/qa/data/ecook3qa/reports"
    latest=$(ls -d "$DATA"/reports/run-* 2>/dev/null | sort | tail -1)
    if [ -n "$latest" ]; then
        rm -rf "$SRC/qa/data/ecook3qa/reports/$(basename "$latest")"
        cp -r "$latest" "$SRC/qa/data/ecook3qa/reports/"
    fi
    cp "$DATA"/reports/latest.* "$DATA"/reports/fsm.* "$SRC/qa/data/ecook3qa/reports/" 2>/dev/null
    cp "$WORK/qa/regression_set.json" "$SRC/qa/regression_set.json"
    if [ -d "$WORK/qa/generated/ecook3qa" ]; then
        mkdir -p "$SRC/qa/generated/ecook3qa"
        if command -v rsync >/dev/null; then
            rsync -a --delete "$WORK/qa/generated/ecook3qa/" "$SRC/qa/generated/ecook3qa/"
        else
            cp -r "$WORK/qa/generated/ecook3qa/." "$SRC/qa/generated/ecook3qa/"
        fi
    fi
fi
exit $rc
