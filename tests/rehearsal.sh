#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Runs the Greeneye Adapter rehearsal on a rented Linux machine under Wine:
#   - verifies the Python tools and stand-in Kiln unit tests
#   - rewrites enshrouded.exe into a temp copy whose entry runs rehearsal.dll!rehearsal_main (no game code ever runs)
#   - starts each real client mod alone, all together, and all together with hot reload
#   - compares route counts, adapter places, crashes, and byte-for-byte .text diffs against tests/rehearsal_expected.json
#
# Invoke through tools/rehearsal_run.sh. Its archive is private to this one job.
set -euo pipefail

if [[ -d /home/jame/Work || -d /mnt/c/Windows ]]; then
    echo "REFUSED: tests/rehearsal.sh must run on a rented machine, never on this PC." >&2
    exit 2
fi

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
out=${KILN_OUT:-$root/build}/greeneye-rehearsal
mkdir -p "$out"

t_start=$SECONDS
tmpdir=$(mktemp -d "${TMPDIR:-/tmp}/ge-rehearsal.XXXXXX")
export WINEPREFIX=$tmpdir/pfx
export WINEDEBUG=-all
export WINEDLLOVERRIDES="xinput1_4=n;mscoree=;mshtml=;winedbg.exe=d"
unset DISPLAY
export WAYLAND_DISPLAY=kiln-no-display

# Do not let a crash put a dump outside this job. No Wine process needs the original package.
ulimit -c 0
pkg=${KILN_API_BASELINE:?missing rehearsal archive}
[[ ${pkg##*/} == rehearsal-mods.nupkg ]] || { echo "Unexpected rehearsal archive" >&2; exit 2; }
cleanup() {
    wineserver -k >/dev/null 2>&1 || true
    rm -f -- "$pkg"
    rm -rf -- "$tmpdir"
    [[ ! -e $tmpdir && ! -e $pkg ]] || exit 1
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

# 1. Python tools unit tests
python3 -I "$root/tests/rehearsal_tools_test.py"

# 2. Cross-build greeneye-adapter, rehearsal.dll, and rehearsal_kiln_test.exe
cmake -S "$root" -B "$out/win" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$root/sdk/cmake/clang-cl-xwin.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DGREENEYE_TESTS=ON > "$out/configure.log" 2>&1 || { tail -40 "$out/configure.log"; exit 1; }
cmake --build "$out/win" --target greeneye-adapter rehearsal rehearsal_kiln_test pad_xinput > "$out/build.log" 2>&1 || {
    grep -E "error|FAILED|undefined" "$out/build.log" | head -80
    exit 1
}
grep -i "warning" "$out/build.log" | sort | uniq -c | head -20 || true

mkdir -p "$WINEPREFIX"
wine wineboot -i >/dev/null 2>&1 || true

# 3. Stand-in Kiln unit tests under Wine
(cd "$out/win/tests" && timeout 60 wine rehearsal_kiln_test.exe)

# 4. Unpack once. ONLY comes from the packer, never from what happened to start successfully.
python3 -I -m zipfile -e "$pkg" "$tmpdir/stage"
rm -f -- "$pkg"
mods_dir=$tmpdir/stage/mods
table_json=$tmpdir/stage/kiln-table.json
exe=$tmpdir/stage/client.bin
selection=()
if [[ -f $tmpdir/stage/only.txt ]]; then
    mapfile -t selected < "$tmpdir/stage/only.txt"
    selection=(--only "${selected[@]}")
fi
python3 -I - "$exe" "$table_json" <<'VERIFY'
import hashlib, json, sys
from pathlib import Path
if hashlib.sha256(Path(sys.argv[1]).read_bytes()).hexdigest() != json.loads(Path(sys.argv[2]).read_text())["sha256"]:
    sys.exit("Rehearsal input does not match the build record")
VERIFY

# 5. Prepare rewritten game exe and rehearsal.dll inside $tmpdir/game (deleted on EXIT)
game_dir=$tmpdir/game
mkdir -p "$game_dir"
python3 -I "$root/tools/rehearsal_exe.py" "$exe" "$game_dir/enshrouded.exe"
rm -- "$exe"
cp "$out/win/tests/"{rehearsal,xinput1_4}.dll "$game_dir/"

adapter_dll="$out/win/mod/greeneye-adapter/greeneye-adapter.dll"
[[ -f $adapter_dll ]] || { echo "FAIL built adapter missing: $adapter_dll" >&2; exit 1; }

results_dir=$tmpdir/results
mkdir -p "$results_dir"

w_game=$(winepath -w "$game_dir")
w_table=$(winepath -w "$table_json")
w_adapter=$(winepath -w "$adapter_dll")

run_wine_pass() {
    local mode=$1 mod_id=$2 out_file=$3 lim=$4
    local w_out
    w_out=$(winepath -w "$out_file")
    local rc=0
    (cd "$game_dir" && REHEARSAL_MODE=$mode \
    REHEARSAL_MOD=$mod_id \
    REHEARSAL_GAME_DIR=$w_game \
    REHEARSAL_TABLE=$w_table \
    REHEARSAL_ADAPTER=$w_adapter \
    REHEARSAL_OUT=$w_out \
        timeout -k 5 "$lim" wine "$game_dir/enshrouded.exe") >"$tmpdir/wine.log" 2>&1 || rc=$?
    if [[ $rc != 0 || ! -f $out_file ]]; then
        python3 -I - "$mode" "$mod_id" "$rc" "$out_file" <<'PY'
import json, sys
mode, mod_id, rc, out = sys.argv[1:5]
doc = {"mode": mode, "exitCode": int(rc), "crashes": [{"code": f"exit:{rc}", "module": "<process>", "offset": "0x0"}]}
if mod_id:
    doc["mod"] = mod_id
open(out, "w").write(json.dumps(doc, indent=2) + "\n")
PY
    fi
}

# Collect sorted list of mod folders
mapfile -t mod_paths < <(find "$mods_dir" -mindepth 1 -maxdepth 1 -type d | sort)
[[ ${#mod_paths[@]} -gt 0 ]] || { echo "FAIL no mod folders under $mods_dir" >&2; exit 1; }
echo "rehearsal: ${#mod_paths[@]} mod(s) staged; running solo, all, and hot-reload passes..."

# 6. Solo pass: each mod alone (copied without symlinks, then cleaned immediately)
for mp in "${mod_paths[@]}"; do
    id=$(basename "$mp")
    rm -rf "$game_dir/greeneye" "$game_dir/kiln"
    mkdir -p "$game_dir/greeneye" "$game_dir/kiln"
    cp -a --reflink=auto "$mp" "$game_dir/greeneye/$id"
    run_wine_pass solo "$id" "$results_dir/solo-$id.json" 90
done

# 7. All-together pass
rm -rf "$game_dir/greeneye" "$game_dir/kiln"
mkdir -p "$game_dir/greeneye" "$game_dir/kiln"
for mp in "${mod_paths[@]}"; do
    cp -a --reflink=auto "$mp" "$game_dir/greeneye/$(basename "$mp")"
done
run_wine_pass all "" "$results_dir/all.json" 120

# 8. Hot-reload pass (all mods together with hotreload.enable)
{
    rm -rf "$game_dir/greeneye" "$game_dir/kiln"
    mkdir -p "$game_dir/greeneye" "$game_dir/kiln"
    for mp in "${mod_paths[@]}"; do
        cp -a --reflink=auto "$mp" "$game_dir/greeneye/$(basename "$mp")"
    done
    : > "$game_dir/greeneye/hotreload.enable"
    run_wine_pass reload "" "$results_dir/reload.json" 120
}

# Drop exe and mod copies right away before reporting/exporting JSON summaries.
wineserver -k >/dev/null 2>&1 || true
rm -rf "$game_dir" "$tmpdir/stage"

# Only the checker writes to the export folder. Full diagnostics stay in the temporary directory.
export_dir=${KILN_OUT:-$tmpdir}/rehearsal-out
rm -rf -- "$export_dir"
mkdir -p "$export_dir"
expected=$root/tests/rehearsal_expected.json
if [[ ${REHEARSAL_UPDATE_EXPECTED:-0} == 1 ]]; then
    python3 -I "$root/tools/rehearsal_check.py" "$results_dir" --expected "$expected" || echo "Review the changes before adopting the draft."
    expected=$export_dir/rehearsal_expected.json
    selection+=(--write-expected)
fi
python3 -I "$root/tools/rehearsal_check.py" "$results_dir" --expected "$expected" --export "$export_dir" "${selection[@]}"
echo "rehearsal: total wall $((SECONDS - t_start))s"
