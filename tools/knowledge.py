#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The audit of the Greeneye mods -> knowledge/<mod id>.json and docs/TRANSLATION.md.

Reads only: the audit (out/audit), the new functions (functions/portion*.json), Kiln's function and registry lists and
build records, the two game exes (to match addresses) and the mods' mod.json. A function id or registry ref that Kiln's
lists don't have, a row no feature holds, or a feature naming a row that isn't there stops it: nothing is guessed.

  python3 -I tools/knowledge.py [--check]
"""
import argparse
import fnmatch
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WAVE = Path("/mnt/Dongus/kiln-wave/greeneye")
KILN = Path("/mnt/Dongus/kiln-wave/dev33/wt/greeneye-functions")
BINARIES = Path("/mnt/Dongus/kiln-wave/sfi/out/binaries")

# The calls a mod redirects that the adapter turns into a hook on the function itself (src/kiln/place.h kWhole).
WHOLE = ["vfx.fxUpdate", "items.areaDeposit", "creatureFlight.flyingStep", "rules.glideStep", "players.outsideZoneTick",
         "players.equipmentVisibility", "ui.mapMarkerMenu", "world.shroudClear"]

FUNCTION_KINDS = {"hook": "hooked", "redirect": "one call redirected", "call": "called", "patch": "code changed"}
HOWS = {"reads", "writes in place", "same as"}
MAX_BYTES = 200_000  # all knowledge files together: they go into the DLL


def fail(message):
    raise SystemExit(f"knowledge: {message}")


def numbers(spec):
    for part in spec.split(","):
        a, _, b = part.strip().partition("-")
        yield from range(int(a), int(b or a) + 1)


def registry_refs(schema):
    refs = set()

    def walk(prefix, fields):
        if isinstance(fields, dict):
            fields = [dict(v, name=k) if isinstance(v, dict) else {"name": k} for k, v in fields.items()]
        for f in fields or []:
            name = f.get("name") or f.get("id")
            ref = f"{prefix}.{name}"
            refs.add(ref)
            walk(ref, f.get("fields"))

    for path in sorted(schema.glob("*.json")):
        doc = json.loads(path.read_text())
        if "fields" in doc:
            walk(doc.get("registry") or path.stem, doc["fields"])
    return refs


def whole_list():
    header = ROOT / "src/kiln/place.h"
    if header.is_file():
        m = re.search(r"kWhole\[\]\s*=\s*\{(.*?)\};", header.read_text(), re.S)
        if m:
            return re.findall(r'"([^"]+)"', m.group(1))
    return WHOLE


def side_of(rows):
    sides = {r.get("side") or "both" for r in rows}
    return sides.pop() if len(sides) == 1 else "both"


class Maker:
    def __init__(self, args):
        import knowledge_features as features
        if args.features:  # a module that builds MODS and SHARED from knowledge_features' F and Mod
            import importlib.util
            spec = importlib.util.spec_from_file_location("other_features", args.features)
            features = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(features)
        self.features, self.args = features, args
        catalog = json.loads((args.kiln / "schema/registry/gameFunctions.json").read_text())
        portions = [json.loads((args.functions / f"portion{n}.json").read_text()) for n in (1, 2, 3)
                    if (args.functions / f"portion{n}.json").is_file()]
        self.portion = [p for part in portions for p in part]
        self.refs = registry_refs(args.kiln / "schema/registry")
        self.whole = whole_list()
        if args.client_exe == "none":
            entries = catalog["entries"]
            self.ids = {e["id"] for e in entries}
            self.lists = None
        else:
            import knowledge_match as match
            exes = {"client": match.Exe(args.client_exe)}
            if args.server_exe != "none":
                exes["server"] = match.Exe(args.server_exe)
            self.lists = match.Lists(catalog, portions, args.kiln / "sigdb/builds", exes)
            self.ids = self.lists.ids
        for name in self.whole:
            self.known_function(name, "the list of calls a hook replaces")

    def known_function(self, name, where):
        if name not in self.ids:
            fail(f"{where}: {name} is not a function Kiln lists")
        return name

    def known_ref(self, ref, where):
        if ref not in self.refs:
            fail(f"{where}: {ref} is not a registry field of Kiln's")
        return ref

    def functions_of(self, row, override, where):
        """The listed functions a row is about, and whether its kind is one that names any."""
        if row["kind"] not in FUNCTION_KINDS:
            return []
        if override is not None:
            return [self.known_function(n, where) for n in override]
        found = []
        if self.lists:
            m = self.lists.match(row)
            found = m["calls"] if row["kind"] == "redirect" and m["calls"] else m["at"] or m["calls"]
        if not found:
            symbol = str((row.get("game") or {}).get("symbol") or "")
            if symbol in self.ids:
                found = [symbol]
            elif self.lists:
                found = self.lists.by_symbol.get(symbol, [])
        return sorted(found)

    def rows_of(self, audit):
        path = self.args.audit / f"{audit}.json"
        rows = {}
        for r in json.loads(path.read_text()):
            rows[int(r["id"].rsplit("/", 1)[1])] = r
        return rows

    def features_of(self, audit, features, fns, shared, seen, where):
        rows = self.rows_of(audit)
        out = []
        for f in features:
            here = []
            for n in numbers(f.rows):
                if n not in rows:
                    fail(f"{where}: '{f.what}' names row {n} of {audit}, which has none")
                if (audit, n) in seen:
                    fail(f"{where}: row {n} of {audit} is in two features")
                seen.add((audit, n))
                here.append((n, rows[n]))
            functions, unnamed, notes = {}, 0, []
            for n, row in here:
                found = self.functions_of(row, fns.get(n), f"{where} row {n}")
                how = FUNCTION_KINDS.get(row["kind"])
                for name in found:
                    functions.setdefault((name, how), None)
                if how and not found:
                    unnamed += 1
                row["_functions"] = found
            entry = {"what": f.what, "side": side_of([r for _, r in here])}
            if shared:
                entry["shared"] = True
            if functions:
                entry["functions"] = [{"id": i, "how": h} for i, h in sorted(functions)]
            if unnamed:
                entry["unnamed"] = unnamed
            fields = []
            for ref, how in f.fields:
                if how not in HOWS:
                    fail(f"{where}: '{f.what}' says {how} of {ref}")
                fields.append({"ref": self.known_ref(ref, where), "how": how})
            if fields:
                entry["fields"] = fields
            kinds = {}
            for _, row in here:
                kinds[row["kind"]] = kinds.get(row["kind"], 0) + 1
            entry["kinds"] = dict(sorted(kinds.items()))
            # Entries of Kiln's own menus are not the mod's drawing.
            if any(r["kind"] == "ui" and (r.get("kiln") or {}).get("verdict") in ("pass", "gap", "hooks") for _, r in here):
                entry["draws"] = True
            if f.writes:
                entry["writes"] = f.writes
            if f.own:
                entry["own"] = f.own
            for n in numbers(f.field_rows) if f.field_rows else ():
                if (n, rows.get(n)) not in here or rows[n]["kind"] != "state-write":
                    fail(f"{where}: '{f.what}' says row {n} writes a registry field, but it is no state write of this feature")
                rows[n]["_registry"] = True
            entry["_also"] = f.also
            out.append(entry)
        return out, rows

    def mod(self, mod):
        manifest = json.loads((self.args.ref / mod.manifest).read_text("utf-8-sig"))
        mod_id, name, version = manifest["id"], manifest["name"], str(manifest["version"])
        seen, all_rows = set(), []
        features, rows = self.features_of(mod.audit, mod.features, mod.fns, False, seen, mod_id)
        all_rows += rows.values()
        missing = sorted(n for n in rows if (mod.audit, n) not in seen)
        if missing:
            fail(f"{mod_id}: no feature holds row(s) {missing} of {mod.audit}")
        for audit, (audits, shared_features) in self.features.SHARED.items():
            if mod.audit not in audits:
                continue
            more, rows = self.features_of(audit, shared_features, {}, True, seen, f"{mod_id} {audit}")
            missing = sorted(n for n in rows if (audit, n) not in seen)
            if missing:
                fail(f"{audit}: no feature holds row(s) {missing}")
            features += more
            all_rows += rows.values()
        # The new functions the lists say this mod uses that no row named by its address: into the feature that says so.
        named = {x["id"] for f in features for x in f.get("functions", [])}
        rest = sorted(p["id"] for p in self.portion if mod.short and mod.short in (p.get("mods") or []) and p["id"] not in named)
        for f in features:
            patterns = f.pop("_also", [])
            here = [i for i in rest if any(fnmatch.fnmatchcase(i, p) for p in patterns)]
            for p in patterns:
                if "*" not in p:
                    self.known_function(p, f"{mod_id}: {f['what']}")
            if here:
                f["functions"] = f.get("functions", []) + [{"id": i, "how": "used"} for i in here]
                rest = [i for i in rest if i not in here]
        if rest:
            features.append({"what": "Other functions of the game it uses (the audit gives no address for them)",
                             "side": manifest.get("side", "client"), "kinds": {},
                             "functions": [{"id": i, "how": "used"} for i in rest]})
        writes = []
        for f in features:
            for w in f.get("writes", []):
                if not any(x["name"] == w and x["side"] == f["side"] for x in writes):
                    writes.append({"name": w, "side": f["side"]})
        doc = {"format": 1, "id": mod_id, "name": name, "version": version, "side": manifest.get("side", "client"),
               "writes": writes, "features": features}
        if mod.notes:
            doc["notes"] = mod.notes
        return doc, all_rows

    # --- docs/TRANSLATION.md ------------------------------------------------------------------

    def places(self, row):
        game = row.get("game") or {}
        addresses = 0
        for key in ("rva", "serverRva"):
            found = re.findall(r"0x[0-9A-Fa-f]+", re.sub(r"\([^)]*\)", "", str(game.get(key) or "")))
            if found:
                addresses = len(found)
                break
        return max(1, len(row["_functions"]), addresses)

    def sum_of(self, mods):
        """Over every mod's own rows and the shared ones once."""
        total = {k: 0 for k in ("hook named", "hook unnamed", "redirect function", "redirect site", "patch",
                                "call named", "call unnamed", "write field", "write none")}
        done = set()
        for doc, rows in mods:
            for row in rows:
                if row["id"] in done:
                    continue
                done.add(row["id"])
                kind, found = row["kind"], row.get("_functions") or []
                if kind == "hook":
                    total["hook named" if found else "hook unnamed"] += self.places(row)
                elif kind == "redirect":
                    total["redirect function" if found and all(f in self.whole for f in found) else "redirect site"] += self.places(row)
                elif kind == "patch":
                    total["patch"] += self.places(row)
                elif kind == "call":
                    total["call named" if found else "call unnamed"] += self.places(row)
                elif kind == "state-write":
                    total["write field" if row.get("_registry") else "write none"] += 1
        return total

    def translation(self, mods):
        t = self.sum_of(mods)
        out = [
            "# What each Greeneye mod does, in Kiln's words",
            "",
            "Made by `tools/knowledge.py` from the audit of the mods' sources. Do not edit by hand.",
            "",
            "**A mod's direct call of a game function by address is the mod calling the game itself (Kiln knows the function's "
            "name, it does not run the call). An in-place write of a field is the mod's own write even when the field is in a "
            "Kiln registry.**",
            "",
            "The adapter changes which way a mod's code reaches the game where Kiln has a way, and nothing about what the mod "
            "does. A function the mod gets through `GetProcAddress` itself (for example `VirtualProtect`) is not seen.",
            "",
            "## The sum",
            "",
            "Counted by the places in the audit's rows (the shared files' rows once); what a running game does per mod is in "
            "`state/greeneye-adapter.json`.",
            "",
            "| What the adapter does with it | Places |",
            "|---|---|",
            f"| Hooks on functions Kiln lists: a wrapper on the function (a link in Kiln's hook chain on a Kiln without wrap) "
            f"| {t['hook named']} |",
            f"| Single calls that become a hook on the whole function (only where that call is the only one) | {t['redirect function']} |",
            f"| Hooks on places Kiln has no name for: Kiln's hook chain, or the mod's own jump inside a function "
            f"| {t['hook unnamed']} |",
            f"| Single calls that stay one redirected call in the game's code, recorded in Kiln's Gate | {t['redirect site']} |",
            f"| Code the mod changes itself: stays a patch, recorded in Kiln's Gate | {t['patch']} |",
            f"| The mod's own calls of the game's functions (Kiln names {t['call named']} of them) "
            f"| {t['call named'] + t['call unnamed']} |",
            f"| Fields the mod writes itself, in a Kiln registry | {t['write field']} |",
            f"| Fields the mod writes itself that no Kiln registry has | {t['write none']} |",
            "",
            "Writes stay in place because a mod writes inside the step that needs them; Kiln does not take a mod's own write "
            "over.",
            "",
        ]
        for doc, _rows in mods:
            out += [f"## {doc['name']} {doc['version']} (`{doc['id']}`, {doc['side']})", "",
                    "| What it does | What that is in Kiln | What stays the mod's own, and why |", "|---|---|---|"]
            for f in doc["features"]:
                if f.get("shared"):
                    continue
                out.append(f"| {cell(f['what'])} | {cell(kiln_words(f, self.whole))} | {cell(own_words(f))} |")
            shared = [f for f in doc["features"] if f.get("shared")]
            if shared:
                out += ["", "From the files the mods share: " + "; ".join(cell(f["what"]) for f in shared) + "."]
            for note in doc.get("notes", []):
                out += ["", note]
            out.append("")
        return "\n".join(out)


def cell(text):
    return text.replace("|", "\\|") or "—"


def kiln_words(f, whole):
    words = []
    for x in f.get("fields", []):
        words.append({"same as": "Kiln has the same: `{}`", "reads": "reads what `{}` holds",
                      "writes in place": "field `{}`"}[x["how"]].format(x["ref"]))
    by = {}
    for x in f.get("functions", []):
        how = x["how"]
        if how == "one call redirected" and x["id"] in whole:
            how = "one call turned into a hook on the function"
        by.setdefault({"hooked": "wraps", "one call redirected": "redirects one call of", "called": "calls",
                       "code changed": "changes code of", "used": "uses"}.get(how, how), []).append(f"`{x['id']}`")
    words += [f"{verb} {', '.join(ids)}" for verb, ids in by.items()]
    return "; ".join(words)


def own_words(f):
    kinds, words = f.get("kinds", {}), []
    if kinds.get("patch"):
        words.append("changes the game's code itself")
    if any(x["how"] == "called" for x in f.get("functions", [])) or (kinds.get("call") and f.get("unnamed")):
        words.append("its own calls of the game")
    if kinds.get("state-write") or f.get("writes"):
        names = f.get("writes", [])
        said = ", ".join(names[:-1]) + " and " + names[-1] if len(names) > 1 else (names[0] if names else "the game's data")
        words.append(f"writes {said} itself")
    if f.get("unnamed"):
        n = f["unnamed"]
        words.append(f"{n} place{'s' if n != 1 else ''} Kiln has no name for")
    if f.get("own"):
        words.append(f["own"])
    if f.get("draws"):
        words.append("draws its own panels and marks")
    for kind, what in (("gpu", "its own graphics work"),
                       ("save", "its own files"), ("net", "its own messages"), ("thread", "its own threads")):
        if kinds.get(kind):
            words.append(what)
    return "; ".join(words)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--audit", type=Path, default=WAVE / "out/audit")
    ap.add_argument("--functions", type=Path, default=WAVE / "functions")
    ap.add_argument("--kiln", type=Path, default=KILN)
    ap.add_argument("--ref", type=Path, default=WAVE / "ref")
    ap.add_argument("--client-exe", default=str(BINARIES / "client-27410447/enshrouded.exe"))
    ap.add_argument("--server-exe", default=str(BINARIES / "server-27410843/enshrouded_server.exe"))
    ap.add_argument("--features", help="another features module (tests)")
    ap.add_argument("--out", type=Path, default=ROOT / "knowledge")
    ap.add_argument("--doc", type=Path, default=ROOT / "docs/TRANSLATION.md")
    ap.add_argument("--check", action="store_true", help="fail if the files are not what would be written")
    args = ap.parse_args()
    maker = Maker(args)
    mods = [maker.mod(m) for m in maker.features.MODS]
    files = {args.out / f"{doc['id']}.json": json.dumps(doc, indent=1, ensure_ascii=False) + "\n" for doc, _ in mods}
    total = sum(len(text.encode()) for text in files.values())
    if total > MAX_BYTES:
        fail(f"the knowledge files are {total} bytes, more than {MAX_BYTES}")
    files[args.doc] = maker.translation(mods)
    if args.check:
        stale = [str(p) for p, text in files.items() if not p.is_file() or p.read_text() != text]
        if stale:
            fail("not up to date: " + ", ".join(stale))
    else:
        args.out.mkdir(parents=True, exist_ok=True)
        args.doc.parent.mkdir(parents=True, exist_ok=True)
        for path, text in files.items():
            path.write_text(text)
    print(f"knowledge: {len(mods)} mods, {total} bytes")


if __name__ == "__main__":
    sys.path.insert(0, str(HERE))  # knowledge_features and knowledge_match, also under python3 -I
    main()
