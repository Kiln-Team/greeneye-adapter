#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# --send is Mac-only. The runner transports one temporary zip in KILN_API_BASELINE to a Wine job.
# Pack just this verified client file alongside the selected mods and table. --need game-exes would
# populate a shared cache for the life of the VM. The job deletes the archive and its private copies.
# Only numeric summaries and names can come back. Never put any input in the checkout.
#
# ONLY=continue or ONLY="auto-loot,unlock-map-markers" limits the archive and every pass.
#   bash tools/rehearsal_run.sh [--dirty] [--update-expected] [--result <dir>]
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
wt=$(cd "$here/.." && pwd)
mods_x=${GREENEYE_MODS_X:-/mnt/Dongus/kiln-wave/greeneye/mods/x}
kiln_ref=${KILN_REF:-/mnt/Dongus/kiln-wave/greeneye/wt/kiln-lab}
game_exe=${GAME_EXE:-/mnt/Dongus/kiln-wave/sfi/out/binaries/client-27410447/enshrouded.exe}
build_record=${BUILD_RECORD:-$kiln_ref/sigdb/builds/client/189a2b130a91ebcd87a5735c48e54ec6f6e29f8c91db6d49c3fece672add8478.json}
registry_json=${REGISTRY_JSON:-$kiln_ref/schema/registry/gameFunctions.json}

dirty=0
update_expected=0
result_dir=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --dirty) dirty=1; shift ;;
        --update-expected) update_expected=1; shift ;;
        --result) result_dir=$2; shift 2 ;;
        -h|--help)
            echo "Usage: bash tools/rehearsal_run.sh [--dirty] [--update-expected] [--result <dir>]"
            exit 0
            ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

[[ -d $mods_x ]] || { echo "FAIL mods/x not found: $mods_x" >&2; exit 1; }
[[ -f $game_exe ]] || { echo "FAIL client exe not found: $game_exe" >&2; exit 1; }
[[ -f $build_record ]] || { echo "FAIL build record not found: $build_record" >&2; exit 1; }
[[ -f $registry_json ]] || { echo "FAIL gameFunctions.json not found: $registry_json" >&2; exit 1; }

if [[ -n ${ONLY:-} && $update_expected == 1 ]]; then
    echo "Cannot update the full expected list with ONLY set" >&2
    exit 2
fi
stage=$(mktemp -d "${TMPDIR:-/tmp}/ge-rehearsal-pkg.XXXXXX")
trap 'rm -rf -- "$stage"' EXIT

# 1. Build kiln-table.json (verified against the real client exe sha256)
python3 -I "$wt/tools/rehearsal_table.py" \
    --build-record "$build_record" \
    --registry "$registry_json" \
    --exe "$game_exe" \
    --out "$stage/kiln-table.json"

# 2. Pick the newest client/both release of every Greeneye mod under mods/x and pack into a temporary .nupkg zip
#    (tools/run transports KILN_API_BASELINE=.nupkg directly into the remote job's temp dir without touching git).
pkg="$stage/rehearsal-mods.nupkg"
nice -n 19 python3 -I - "$mods_x" "$stage/kiln-table.json" "$pkg" "$game_exe" "${ONLY:-}" <<'PY'
import json
import re
import sys
import zipfile
from pathlib import Path

mods_x = Path(sys.argv[1]).resolve()
table_path = Path(sys.argv[2])
pkg_path = Path(sys.argv[3])
only = set(sys.argv[5].replace(",", " ").split())
if sys.argv[5] and not only:
    sys.exit("ONLY needs at least one mod id")


def parse_ver(v: str) -> tuple:
    return tuple(int(x) if x.isdigit() else x for x in re.split(r"([0-9]+)", str(v)))


chosen: dict[str, tuple[tuple, str, Path]] = {}
for mj in sorted(mods_x.glob("*/greeneye/*/mod.json")):
    doc = json.loads(mj.read_text(encoding="utf-8-sig"))
    side = doc.get("side", "client")
    if side not in ("client", "both"):
        continue
    mid = doc.get("id") or mj.parent.name
    if only and mid not in only:
        continue
    if not re.fullmatch(r"[a-zA-Z0-9_-]+", mid) or mid != mj.parent.name or mj.resolve() != mj:
        sys.exit(f"Invalid mod path or id: {mj}")
    ver = doc.get("version", "0")
    key = parse_ver(ver)
    prev = chosen.get(mid)
    if prev is None or key > prev[0]:
        chosen[mid] = (key, ver, mj.parent)

if only - chosen.keys():
    sys.exit("Unknown client mod(s): " + ", ".join(sorted(only - chosen.keys())))
print(f"rehearsal_run: packing {len(chosen)} client mod(s):")
with zipfile.ZipFile(pkg_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=1) as zf:
    zf.write(table_path, "kiln-table.json")
    zf.write(sys.argv[4], "client.bin")
    if only:
        zf.writestr("only.txt", "\n".join(sorted(only)))
    for mid in sorted(chosen):
        _, ver, mdir = chosen[mid]
        print(f"  {mid:26s} {ver:8s} ({mdir.parent.parent.name})")
        for f in sorted(mdir.rglob("*")):
            if f.is_symlink():
                sys.exit(f"Refusing link in mod data: {f}")
            if not f.is_file():
                continue
            rel = f.relative_to(mdir).as_posix()
            zf.write(f, f"mods/{mid}/{rel}")

mb = pkg_path.stat().st_size / (1024 * 1024)
print(f"rehearsal_run: packed {pkg_path.name} ({mb:.1f} MiB)")
PY

run_args=(exec "$wt")
[[ $dirty == 1 ]] && run_args+=(--dirty)
# A real requirement, not a preference: this starts other people's DLLs, so only on a rented machine that is thrown
# away, never on the owner's PC or win1. tests/rehearsal.sh refuses both too.
run_args+=(--need wine --need xwin --avoid pc --avoid win1)
if [[ -n $result_dir ]]; then
    mkdir -p "$result_dir"
    run_args+=(--result "KILN_OUT/rehearsal-out:$result_dir")
fi

remote_cmd="bash tests/rehearsal.sh"
if [[ $update_expected == 1 ]]; then
    remote_cmd="REHEARSAL_UPDATE_EXPECTED=1 bash tests/rehearsal.sh"
fi

KILN_API_BASELINE="$pkg" /mnt/Dongus/kiln-wave/tools/run "${run_args[@]}" -- bash -c "$remote_cmd"
