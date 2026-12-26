#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Runs the Greeneye Adapter rehearsal on a rented Linux machine under Wine:
#   - verifies the Python tools and stand-in Kiln unit tests
#   - rewrites enshrouded.exe into a temp copy whose entry runs rehearsal.dll!rehearsal_main (no game code ever runs)
#   - starts each real client mod alone, all together, and all together with hot reload
#   - compares route counts, adapter places, crashes, and byte-for-byte .text diffs against tests/rehearsal_expected.json
#
# Intended to be invoked through tools/rehearsal_run.sh (or tools/run exec ... --need wine --need xwin --need game-exes --avoid pc --avoid win1).
set -euo pipefail

if [[ -d /home/jame/Work && ${REHEARSAL_ALLOW_LOCAL:-0} != 1 ]]; then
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
export WINEDLLOVERRIDES="mscoree=;mshtml=;winedbg.exe=d"
unset DISPLAY
export WAYLAND_DISPLAY=kiln-no-display

cleanup() {
    wineserver -k >/dev/null 2>&1 || true
    rm -rf -- "$tmpdir"
}
trap cleanup EXIT

# 1. Python tools unit tests
python3 -I "$root/tests/rehearsal_tools_test.py"

# 2. Cross-build greeneye-adapter, rehearsal.dll, and rehearsal_kiln_test.exe
cmake -S "$root" -B "$out/win" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$root/sdk/cmake/clang-cl-xwin.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DGREENEYE_TESTS=ON > "$out/configure.log" 2>&1 || { tail -40 "$out/configure.log"; exit 1; }
cmake --build "$out/win" --target greeneye-adapter rehearsal rehearsal_kiln_test > "$out/build.log" 2>&1 || {
    grep -E "error|FAILED|undefined" "$out/build.log" | head -80
    exit 1
}
grep -i "warning" "$out/build.log" | sort | uniq -c | head -20 || true

mkdir -p "$WINEPREFIX"
wine wineboot -i >/dev/null 2>&1 || true

# 3. Stand-in Kiln unit tests under Wine
(cd "$out/win/tests" && timeout 60 wine rehearsal_kiln_test.exe)

# 4. Locate client exe, mods directory, and kiln-table.json
exe=${REHEARSAL_EXE:-/mnt/Dongus/kiln-wave/sfi/out/binaries/client-27410447/enshrouded.exe}
[[ -f $exe ]] || { echo "FAIL client exe not found: $exe (pass --need game-exes)" >&2; exit 1; }

mods_dir=${REHEARSAL_MODS:-}
table_json=${REHEARSAL_TABLE:-}
if [[ -z $mods_dir && -n ${KILN_KEEP:-} && -d $KILN_KEEP/mods ]]; then
    mods_dir=$KILN_KEEP/mods
    [[ -n $table_json || ! -f $KILN_KEEP/kiln-table.json ]] || table_json=$KILN_KEEP/kiln-table.json
fi
if [[ -z $mods_dir && -n ${KILN_API_BASELINE:-} && -f $KILN_API_BASELINE ]]; then
    mkdir -p "$tmpdir/stage"
    python3 -I -m zipfile -e "$KILN_API_BASELINE" "$tmpdir/stage"
    [[ -d $tmpdir/stage/mods ]] && mods_dir=$tmpdir/stage/mods
    [[ -n $table_json || ! -f $tmpdir/stage/kiln-table.json ]] || table_json=$tmpdir/stage/kiln-table.json
fi
[[ -n $mods_dir && -d $mods_dir ]] || { echo "FAIL mods folder not found (set REHEARSAL_MODS or pass via tools/rehearsal_run.sh)" >&2; exit 1; }
[[ -n $table_json && -f $table_json ]] || { echo "FAIL kiln-table.json not found (set REHEARSAL_TABLE or bundle with mods)" >&2; exit 1; }

# 5. Prepare rewritten game exe and rehearsal.dll inside $tmpdir/game (deleted on EXIT)
game_dir=$tmpdir/game
mkdir -p "$game_dir"
python3 -I "$root/tools/rehearsal_exe.py" "$exe" "$game_dir/enshrouded.exe"
cp "$out/win/tests/rehearsal.dll" "$game_dir/rehearsal.dll"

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
    REHEARSAL_MODE=$mode \
    REHEARSAL_MOD=$mod_id \
    REHEARSAL_GAME_DIR=$w_game \
    REHEARSAL_TABLE=$w_table \
    REHEARSAL_ADAPTER=$w_adapter \
    REHEARSAL_OUT=$w_out \
        timeout "$lim" wine "$game_dir/enshrouded.exe" || rc=$?
    if [[ ! -f $out_file ]]; then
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
if [[ ${REHEARSAL_SKIP_RELOAD:-0} != 1 ]]; then
    rm -rf "$game_dir/greeneye" "$game_dir/kiln"
    mkdir -p "$game_dir/greeneye" "$game_dir/kiln"
    for mp in "${mod_paths[@]}"; do
        cp -a --reflink=auto "$mp" "$game_dir/greeneye/$(basename "$mp")"
    done
    : > "$game_dir/greeneye/hotreload.enable"
    run_wine_pass reload "" "$results_dir/reload.json" 120
fi

# Drop exe and mod copies right away before reporting/exporting JSON summaries.
wineserver -k >/dev/null 2>&1 || true
rm -rf "$game_dir" "$tmpdir/stage"

# Export ONLY JSON summaries to KILN_OUT/rehearsal-out (never any DLL or exe).
if [[ -n ${KILN_OUT:-} ]]; then
    export_dir=$KILN_OUT/rehearsal-out
    rm -rf "$export_dir"
    mkdir -p "$export_dir"
    cp "$results_dir"/*.json "$export_dir/"
fi

# 9. Compare against tests/rehearsal_expected.json (or write draft when REHEARSAL_UPDATE_EXPECTED=1)
rc=0
if [[ ${REHEARSAL_UPDATE_EXPECTED:-0} == 1 ]]; then
    out_exp=${KILN_OUT:+$KILN_OUT/rehearsal-out/rehearsal_expected.json}
    out_exp=${out_exp:-$results_dir/rehearsal_expected.json}
    python3 -I "$root/tools/rehearsal_check.py" "$results_dir" --expected "$out_exp" --write-expected || rc=$?
else
    python3 -I "$root/tools/rehearsal_check.py" "$results_dir" --expected "$root/tests/rehearsal_expected.json" || rc=$?
fi

echo "rehearsal: total wall $((SECONDS - t_start))s"
exit "$rc"
