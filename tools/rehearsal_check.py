#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compares rehearsal run outputs against tests/rehearsal_expected.json and prints a one-screen verdict."""
import argparse
import json
import re
import sys
from pathlib import Path

ROUTES = ("function", "named call", "hook chain", "other DLL", "call site", "own jump", "refused")


def summarize_mod(mod: dict) -> dict:
    counts = {r: 0 for r in ROUTES}
    for p in mod.get("places") or []:
        r = p.get("route", "refused")
        counts[r] = counts.get(r, 0) + 1
    return {
        "status": mod.get("status", "missing"),
        "version": mod.get("version", "?"),
        "routes": {r: c for r, c in counts.items() if c},
        "codeChanges": len(mod.get("codeChanges") or []),
        "notFound": len(mod.get("notFound") or []),
    }


def summarize_adapter_places(run: dict) -> list[dict]:
    """Normalized adapter-owned places (no addresses) sorted for deterministic comparison."""
    items = []
    for p in run.get("adapterPlaces") or []:
        items.append({
            "function": p.get("function", ""),
            "kind": p.get("kind", ""),
            "links": int(p.get("links", 0)),
        })
    items.sort(key=lambda x: (x["function"], x["kind"], x["links"]))
    return items


def compare_run(run: dict, expected: dict) -> tuple[bool, list[str]]:
    diffs: list[str] = []
    mode = run.get("mode", "?")
    if run.get("exitCode", 0) != 0:
        diffs.append(f"[{mode}] non-zero exit code: {run.get('exitCode')}")
    for c in run.get("crashes") or []:
        diffs.append(f"[{mode}] CRASH {c.get('code')} at {c.get('module')}+{c.get('offset')}")
    if "textDiff" not in run:
        diffs.append(f"[{mode}] missing .text comparison")
    for decl in run.get("kilnInPlace", []):
        if decl["rc"]:
            diffs.append(f"[{mode}] rejected declaration {decl['ref']} ({decl['rc']})")
    if "fields" in expected:
        wanted = {(f"greeneye:{mid}", ref) for mid in expected["mods"] for ref in expected["fields"].get(mid, [])}
        got = {(d["owner"], d["ref"]) for d in run.get("kilnInPlace", [])}
        if wanted != got:
            diffs.append(f"[{mode}] in-place declarations missing {sorted(wanted - got)}, extra {sorted(got - wanted)}")
    unacc = (run.get("textDiff") or {}).get("unaccountedRuns") or []
    if unacc:
        sample = ", ".join(f"{u.get('rva')}({u.get('bytes')}B)" for u in unacc[:5])
        diffs.append(f"[{mode}] {len(unacc)} unaccounted .text change(s): {sample}")

    actual_adp = summarize_adapter_places(run)
    exp_adp = sorted(
        [{"function": p.get("function", ""), "kind": p.get("kind", ""), "links": int(p.get("links", 0))}
         for p in (expected.get("adapter") or [])],
        key=lambda x: (x["function"], x["kind"], x["links"]),
    )
    if actual_adp != exp_adp:
        diffs.append(f"[{mode}] adapter places {actual_adp} != expected {exp_adp}")

    actual_mods = {m["id"]: summarize_mod(m) for m in (run.get("report") or {}).get("mods") or []}
    exp_mods = expected.get("mods") or {}

    for mid in sorted(set(actual_mods) | set(exp_mods)):
        a = actual_mods.get(mid)
        e = exp_mods.get(mid)
        if a is None:
            diffs.append(f"[{mode}] {mid}: missing from run")
            continue
        if e is None:
            diffs.append(f"[{mode}] {mid}: unexpected new mod ({a['status']}, routes={a['routes']}, patches={a['codeChanges']})")
            continue
        if "version" in e and a["version"] != e["version"]:
            diffs.append(f"[{mode}] {mid}: version {a['version']} != expected {e['version']}")
        if a["status"] != "started":
            diffs.append(f"[{mode}] {mid}: failed to start ({a['status']})")
        elif a["status"] != e.get("status", "started"):
            diffs.append(f"[{mode}] {mid}: status {a['status']!r} != expected {e.get('status')!r}")
        e_routes = e.get("routes") or {}
        for r in sorted(set(ROUTES) | a["routes"].keys() | e_routes.keys()):
            if r not in ROUTES:
                diffs.append(f"[{mode}] {mid}: unrecognized route")
                continue
            av, ev = a["routes"].get(r, 0), e_routes.get(r, 0)
            if av != ev:
                diffs.append(f"[{mode}] {mid}: route '{r}' {av} != expected {ev}")
        if a["codeChanges"] != e.get("codeChanges", 0):
            diffs.append(f"[{mode}] {mid}: codeChanges {a['codeChanges']} != expected {e.get('codeChanges', 0)}")
        if "notFound" in e and a["notFound"] != e["notFound"]:
            diffs.append(f"[{mode}] {mid}: notFound {a['notFound']} != expected {e['notFound']}")

    return not diffs, diffs


def format_table(run: dict) -> list[str]:
    lines = [
        f"{'mod':26s} {'ver':7s} {'st':7s} {'fn':>3s} {'call':>4s} {'lnk':>3s} {'dll':>3s} {'site':>4s} {'jmp':>3s} {'pat':>3s} {'nf':>2s}"
    ]
    lines.append("-" * len(lines[0]))
    totals = {r: 0 for r in ROUTES}
    tot_pat = tot_nf = 0
    for m in (run.get("report") or {}).get("mods") or []:
        s = summarize_mod(m)
        rc = s["routes"]
        for r in ROUTES:
            totals[r] += rc.get(r, 0)
        tot_pat += s["codeChanges"]
        tot_nf += s["notFound"]
        st = "ok" if s["status"] == "started" else s["status"][:7]
        lines.append(
            f"{m['id']:26s} {s['version']:7s} {st:7s} {rc.get('function', 0):3d} {rc.get('named call', 0):4d} "
            f"{rc.get('hook chain', 0):3d} {rc.get('other DLL', 0):3d} {rc.get('call site', 0):4d} "
            f"{rc.get('own jump', 0):3d} {s['codeChanges']:3d} {s['notFound']:2d}"
        )
    lines.append("-" * len(lines[0]))
    lines.append(
        f"{'TOTAL':26s} {'':7s} {'':7s} {totals['function']:3d} {totals['named call']:4d} "
        f"{totals['hook chain']:3d} {totals['other DLL']:3d} {totals['call site']:4d} "
        f"{totals['own jump']:3d} {tot_pat:3d} {tot_nf:2d}"
    )
    return lines


def make_expected(all_run: dict, solo_runs: dict, reload_run: dict | None) -> dict:
    def mod_map(run):
        out = {}
        for m in (run.get("report") or {}).get("mods") or []:
            s = summarize_mod(m)
            out[m["id"]] = {
                "version": s["version"],
                "status": s["status"],
                "routes": s["routes"],
                "codeChanges": s["codeChanges"],
                "notFound": s["notFound"],
            }
        return out

    doc = {
        "format": 1,
        "adapter": summarize_adapter_places(all_run),
        "all": {"mods": mod_map(all_run)},
        "solo": {},
    }
    for mid, run in sorted(solo_runs.items()):
        mm = mod_map(run)
        if mid in mm:
            doc["solo"][mid] = mm[mid]
    if reload_run:
        doc["hotReload"] = {
            "reloaded": sorted((reload_run.get("hotReload") or {}).get("reloaded") or []),
            "mods": mod_map(reload_run),
        }
    return doc


def select_mods(exp: dict, ids: list[str]) -> None:
    wanted = set(ids)
    unknown = wanted - exp["all"]["mods"].keys()
    if unknown:
        raise ValueError("no expected results for " + ", ".join(sorted(unknown)))
    for rows in (exp["all"]["mods"], exp["solo"], exp["hotReload"]["mods"]):
        for mid in list(rows):
            if mid not in wanted:
                del rows[mid]
    reload = exp["hotReload"]
    reload["reloaded"] = [mid for mid in reload["reloaded"] if mid in wanted]


def summary(run: dict) -> dict:
    """Allow only counts, release metadata and place names. Never copy a raw report, pattern or log."""
    diff = run.get("textDiff", {})
    mods = {}
    for m in run.get("report", {}).get("mods", []):
        row = summarize_mod(m)
        row["places"] = [{key: p[key] for key in ("offset", "route", "function") if key in p}
                         for p in m.get("places", [])]
        row["misses"] = [int(x["matchesInOrigText"]) for x in run.get("notFoundDetails", {}).get(m["id"], [])]
        mods[m["id"]] = row
    return {"mods": mods, "adapter": summarize_adapter_places(run),
            "changedBytes": diff.get("changedBytes", 0),
            "unaccountedBytes": sum(r["bytes"] for r in diff.get("unaccountedRuns", [])),
            "declarations": len(run.get("kilnInPlace", [])), "crashes": len(run.get("crashes", [])),
            "reloaded": sorted(run.get("hotReload", {}).get("reloaded", []))}


def main() -> int:
    ap = argparse.ArgumentParser(description="Check rehearsal results against tests/rehearsal_expected.json.")
    ap.add_argument("results_dir", type=Path, help="Directory holding all.json, solo-*.json, reload.json")
    ap.add_argument("--expected", type=Path, required=True)
    ap.add_argument("--write-expected", action="store_true", help="Write expected file from current results (no diff check)")
    ap.add_argument("--only", nargs="+", help="Check just these ids in every pass")
    ap.add_argument("--export", type=Path, help="Write sanitized summaries here")
    args = ap.parse_args()
    if args.only and args.write_expected:
        ap.error("a partial run cannot replace the full expectation")

    all_path = args.results_dir / "all.json"
    if not all_path.is_file():
        print(f"FAIL missing {all_path}", file=sys.stderr)
        return 1
    all_run = json.loads(all_path.read_text())
    solo_runs = {}
    for p in sorted(args.results_dir.glob("solo-*.json")):
        mid = p.stem[len("solo-"):]
        solo_runs[mid] = json.loads(p.read_text())
    reload_path = args.results_dir / "reload.json"
    if not reload_path.is_file():
        print("FAIL missing reload.json", file=sys.stderr)
        return 1
    reload_run = json.loads(reload_path.read_text())
    runs = {"all": all_run, "reload": reload_run, **{"solo-" + mid: run for mid, run in solo_runs.items()}}
    for name, run in runs.items():
        if not re.fullmatch(r"[a-zA-Z0-9_-]+", name) or run.get("mode") != name.split("-", 1)[0]:
            print("FAIL invalid rehearsal pass", file=sys.stderr)
            return 1

    for ln in format_table(all_run):
        print(ln)
    td = all_run.get("textDiff") or {}
    print(f"all .text diff: {td.get('changedRuns', 0)} runs, {td.get('changedBytes', 0)} bytes, "
          f"{len(td.get('unaccountedRuns') or [])} unaccounted")

    if args.write_expected:
        exp = make_expected(all_run, solo_runs, reload_run)
        ids = sorted(solo_runs)
        if (not ids or sorted(exp["all"]["mods"]) != ids or sorted(exp["hotReload"]["mods"]) != ids
                or exp["hotReload"]["reloaded"] != ids or not exp["adapter"]):
            print("FAIL incomplete rehearsal, cannot update expectations", file=sys.stderr)
            return 1
    else:
        exp = json.loads(args.expected.read_text())
        if args.only:
            try:
                select_mods(exp, args.only)
            except ValueError as exc:
                ap.error(str(exc))
    all_diffs: list[str] = []

    # Compare with the same checked-in knowledge the DLL embeds, independently of what Gate accepted.
    fields = {}
    for path in (Path(__file__).resolve().parents[1] / "knowledge").glob("*.json"):
        mod = json.loads(path.read_text())
        fields[mod["id"]] = [x["ref"] for x in mod.get("inPlace", []) if x["side"] in ("client", "both")]

    shared_adapter = exp.get("adapter") or []
    all_exp = dict(exp["all"], fields=fields)
    all_exp.setdefault("adapter", shared_adapter)
    _, diffs = compare_run(all_run, all_exp)
    all_diffs.extend(diffs)

    exp_solo = exp.get("solo") or {}
    for mid in sorted(set(solo_runs) | set(exp_solo)):
        if mid not in solo_runs:
            all_diffs.append(f"[solo:{mid}] missing run")
            continue
        solo_exp = {"mods": {mid: exp_solo[mid]} if mid in exp_solo else {},
                    "adapter": shared_adapter, "fields": fields}
        _, diffs_s = compare_run(solo_runs[mid], solo_exp)
        all_diffs.extend(diffs_s)

    if reload_run and "hotReload" in exp:
        rel_exp = dict(exp["hotReload"], fields=fields)
        rel_exp.setdefault("adapter", shared_adapter)
        _, diffs_r = compare_run(reload_run, rel_exp)
        all_diffs.extend(diffs_r)
        got_rel = sorted((reload_run.get("hotReload") or {}).get("reloaded") or [])
        want_rel = sorted(exp["hotReload"].get("reloaded") or [])
        if got_rel != want_rel:
            all_diffs.append(f"[reload] reloaded={got_rel} != expected={want_rel}")

    if all_diffs:
        print(f"\nFAIL {len(all_diffs)} difference(s) from {args.expected.name}:")
        for d in all_diffs[:30]:
            print("  " + d)
        if len(all_diffs) > 30:
            print(f"  ... and {len(all_diffs) - 30} more")
        return 1
    if args.write_expected:
        args.expected.write_text(json.dumps(exp, indent=2, sort_keys=True) + "\n")
        print(f"wrote {args.expected}")
    if args.export:
        for name, run in runs.items():
            (args.export / f"{name}.json").write_text(json.dumps(summary(run), indent=2) + "\n")
    print(f"PASS rehearsal matches {args.expected.name} ({len(solo_runs)} solo, 1 all"
          f"{', 1 hot-reload' if reload_run else ''}; 0 unaccounted .text bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
