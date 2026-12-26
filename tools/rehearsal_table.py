#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Builds the stand-in Kiln symbol, function, call and in-place field table for rehearsal.

Reads Kiln's client build record and schema/registry/gameFunctions.json (plus sibling registry schemas for
declare_in_place validation) and writes one JSON table for rehearsal.dll. No addresses live in the repository.
"""
import argparse
import hashlib
import json
from pathlib import Path

SIDE_MAP = {"server": 1, "client": 2, "both": 3}
THREAD_MAP = {"any": 0, "serverTick": 1, "clientMain": 2, "render": 3, "jobWorker": 4}
STABILITY_MAP = {"internal": 1, "service": 2, "advanced": 3}
MODE_BITS = {
    "call": 1 << 0,
    "observe": 1 << 1,
    "before": 1 << 2,
    "after": 1 << 3,
    "cancel": 1 << 4,
    "override": 1 << 5,
}
STATE_UNRESOLVED = 0
STATE_RESOLVED = 1
STATE_UNAVAILABLE = 4


def _parse_rva(val) -> int:
    if isinstance(val, int):
        return val
    return int(str(val), 16)


def _collect_instance_fields(registry_dir: Path | None) -> list[str]:
    if not registry_dir or not registry_dir.is_dir():
        return []
    out: set[str] = set()

    def walk(prefix: str, fields):
        if isinstance(fields, dict):
            fields = [dict(v, name=k) if isinstance(v, dict) else {"name": k} for k, v in fields.items()]
        for f in fields or []:
            name = f.get("name") or f.get("id")
            if not name:
                continue
            ref = f"{prefix}.{name}"
            out.add(ref)
            walk(ref, f.get("fields"))

    for p in sorted(registry_dir.glob("*.json")):
        try:
            doc = json.loads(p.read_text())
        except (OSError, ValueError):
            continue
        if doc.get("kind") != "instance" or "fields" not in doc:
            continue
        reg = doc.get("registry") or p.stem
        walk(f"{reg}[*]", doc["fields"])
    return sorted(out)


def _load_stable_ids(registry_dir: Path | None) -> dict[str, int]:
    if not registry_dir:
        return {}
    lock = registry_dir / "ids.lock.json"
    if not lock.is_file():
        return {}
    try:
        doc = json.loads(lock.read_text())
    except (OSError, ValueError):
        return {}
    regs = doc.get("registries") or {}
    gf = regs.get("gameFunctions") or {}
    reg_id = gf.get("registryId") or gf.get("id")
    entries = gf.get("entries") or {}
    if not isinstance(reg_id, int) or not isinstance(entries, dict):
        return {}
    return {k: (reg_id << 16) | int(v) for k, v in entries.items() if isinstance(v, int)}


def build_table(build_record: Path, game_functions: Path, registry_dir: Path | None = None,
                exe_path: Path | None = None) -> dict:
    br = json.loads(Path(build_record).read_text())
    gf = json.loads(Path(game_functions).read_text())

    if exe_path is not None:
        sha = hashlib.sha256(Path(exe_path).read_bytes()).hexdigest()
        if sha != br.get("sha256"):
            raise ValueError(f"exe sha256 {sha} does not match build record {br.get('sha256')}")

    symbols = {name: _parse_rva(rva) for name, rva in (br.get("symbols") or {}).items()}
    features = {name: bool(val) for name, val in (br.get("features") or {}).items()}
    stable_ids = _load_stable_ids(registry_dir or Path(game_functions).parent)

    target_side = br.get("side", "client")
    side_bit = SIDE_MAP.get(target_side, 2)

    functions = []
    id_to_stable: dict[str, int] = {}
    for idx, entry in enumerate(gf.get("entries") or []):
        fid = entry["id"]
        sid = stable_ids.get(fid, idx + 1)
        id_to_stable[fid] = sid
        side = SIDE_MAP.get(entry.get("side", "both"), 3)
        side_ok = (side & side_bit) != 0
        cap = entry.get("capability") or ""
        cap_ok = (not cap) or features.get(cap, False)
        sym = entry.get("symbol") or ""
        rva = symbols.get(sym, 0)
        modes = 0
        for m in entry.get("modes") or []:
            modes |= MODE_BITS.get(m, 0)
        if not side_ok or not cap_ok:
            state = STATE_UNAVAILABLE
        elif rva:
            state = STATE_RESOLVED
        else:
            state = STATE_UNRESOLVED
        functions.append({
            "id": fid,
            "stable_id": sid,
            "symbol": sym,
            "display_name": entry.get("displayName") or fid,
            "side": side,
            "thread": THREAD_MAP.get(entry.get("thread", "any"), 0),
            "stability": STABILITY_MAP.get(entry.get("stability", "internal"), 1),
            "modes": modes,
            "capability": cap,
            "rva": rva if (side_ok and cap_ok) else 0,
            "state": state,
        })

    calls = []
    for entry in gf.get("entries") or []:
        fid = entry["id"]
        func_sid = id_to_stable[fid]
        parent_side = entry.get("side", "both")
        for cidx, call in enumerate(entry.get("calls") or []):
            cname = f"{fid}#{call['name']}"
            cside_name = call.get("side") or parent_side
            cside = SIDE_MAP.get(cside_name, 3)
            cap = call.get("capability") or entry.get("capability") or ""
            sym = call.get("symbol") or ""
            callee = call.get("callee") or ""
            calls.append({
                "name": cname,
                "display_name": call.get("displayName") or cname,
                "func_id": func_sid,
                "func": fid,
                "call_index": cidx,
                "callee": callee,
                "callee_id": id_to_stable.get(callee, 0),
                "symbol": sym,
                "side": cside,
                "capability": cap,
                "rva": symbols.get(sym, 0),
            })

    return {
        "format": 1,
        "sha256": br.get("sha256", ""),
        "side": target_side,
        "steam_build": br.get("steam_build", 0),
        "verified": bool(br.get("verified", False)),
        "symbols": symbols,
        "constants": {k: _parse_rva(v) for k, v in br.get("constants", {}).items()
                      if k in ("chat/cmd.tail", "chat/cmd.send_chat")},
        "features": features,
        "functions": functions,
        "calls": calls,
        "inPlaceFields": _collect_instance_fields(registry_dir or Path(game_functions).parent),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate Kiln table JSON for Greeneye rehearsal.")
    ap.add_argument("--build-record", type=Path, required=True)
    ap.add_argument("--registry", type=Path, required=True, help="Path to gameFunctions.json")
    ap.add_argument("--registry-dir", type=Path, default=None, help="Directory of registry schemas (default: registry parent)")
    ap.add_argument("--exe", type=Path, default=None, help="Optional game exe to verify sha256 against build record")
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()
    table = build_table(args.build_record, args.registry, args.registry_dir, args.exe)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(table, separators=(",", ":")) + "\n")
    print(f"rehearsal_table: {len(table['functions'])} functions, {len(table['calls'])} calls, "
          f"{len(table['symbols'])} symbols, {len(table['inPlaceFields'])} fields -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
