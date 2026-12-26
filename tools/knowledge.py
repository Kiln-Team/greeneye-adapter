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
import os
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
EXPECTED = ROOT / "tests/rehearsal_expected.json"
WAVE = Path("/mnt/Dongus/kiln-wave/greeneye")
KILN = Path(os.environ.get("KILN_REF", WAVE / "wt/kiln-lab"))
BINARIES = Path("/mnt/Dongus/kiln-wave/sfi/out/binaries")

# The calls a mod redirects that the adapter turns into a hook on the function itself (src/kiln/place.h kWhole).
WHOLE = ["vfx.fxUpdate", "items.areaDeposit", "creatureFlight.flyingStep", "rules.glideStep", "players.outsideZoneTick",
         "players.equipmentVisibility", "ui.mapMarkerMenu", "world.shroudClear", "players.travelRefusal", "ui.menuButton",
         "render.passRecord", "render.sceneMesher", "render.brickFocus", "render.veinProcess", "vfx.effectTick",
         "render.waterRaster", "render.preWater", "render.glowPre", "render.hideThreshold"]

FUNCTION_KINDS = {"hook": "hooked", "redirect": "one call redirected", "call": "called", "patch": "code changed"}
INSIDE = "a call inside it redirected"
# What the lists of new functions (functions/portion*.json) called a function before Kiln had it, and what Kiln calls it.
RENAMED = {"render.instanceCreate": "render.createInstance", "render.instanceDelete": "render.removeInstances",
           "world.teleportLanding": "world.guardedTeleportUpdate"}  # the last: one function under two names
GAME_KINDS = {*FUNCTION_KINDS, "state-write"}  # the kinds that touch the game's code or data
HOWS = {"reads", "writes in place", "same as"}
MAX_BYTES = 200_000  # all knowledge files together: they go into the DLL


# What becomes of the places the mods hook or redirect: the routes of src/record.h, as tests/rehearsal.sh counted them.
ROUTES = {
    "function": "A Kiln hook on a function Kiln knows by name",
    "named call": "A Kiln wrapper on one call that Kiln has a name for",
    "hook chain": "A Kiln hook on an address Kiln has no name for",
    "other DLL": "A Kiln hook in another DLL, such as the one for controllers",
    "call site": "The call leads to the mod, as with Greeneye Loader, noted with Kiln",
    "own jump": "Greeneye's own jump where Kiln can't hook, noted with Kiln",
}


def places_counted():
    mods = json.loads(EXPECTED.read_text())["all"]["mods"]
    counts = {}
    for name, mod in mods.items():
        for route, n in mod["routes"].items():
            if route not in ROUTES:
                fail(f"{EXPECTED.name}: {name} has a place of the unknown kind {route!r}")
            counts[route] = counts.get(route, 0) + n
    return [f"These places were counted when the {len(mods)} mods with a part in the player's game started together over "
            "the game's own file, without the game running:", "",
            "| What becomes of a place a mod hooks or redirects | Places |", "|---|---|",
            *(f"| {text} | {counts.get(route, 0)} |" for route, text in ROUTES.items()), ""]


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


def instance_registries(schema):
    """The registries of things in a world. A field of the others is a definition, which no mod's code writes per thing."""
    out = set()
    for path in sorted(schema.glob("*.json")):
        doc = json.loads(path.read_text())
        if doc.get("kind") == "instance":
            out.add(doc.get("registry") or path.stem)
    return out


def in_place(features, instances):
    """The fields of things the mod's own code writes, for kiln.gate declare_in_place (the adapter says them for the mod)."""
    sides = {}
    for f in features:
        for x in f.get("fields", []):
            registry, _, field = x["ref"].partition(".")
            if x["how"] == "writes in place" and registry in instances:
                sides.setdefault(f"{registry}[*].{field}", set()).add(f["side"])
    return [{"ref": ref, "side": next(iter(s)) if len(s) == 1 else "both"} for ref, s in sorted(sides.items())]


def whole_list():
    header = ROOT / "src/kiln/place.h"
    if header.is_file():
        m = re.search(r"kWhole\[\]\s*=\s*\{(.*?)\};", header.read_text(), re.S)
        if m:
            return re.findall(r'"([^"]+)"', re.sub(r"//.*", "", m.group(1)))  # a comment may quote a word
    return WHOLE


def side_of(rows):
    sides = {r.get("side") or "both" for r in rows}
    return sides.pop() if len(sides) == 1 else "both"


def intersect_side(a, b):
    if a == "both":
        return b
    if b == "both" or a == b:
        return a
    return None


class Maker:
    def __init__(self, args):
        import knowledge_features as features
        if args.features:  # a module that builds MODS and SHARED from knowledge_features' F and Mod
            import importlib.util
            spec = importlib.util.spec_from_file_location("other_features", args.features)
            features = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(features)
        self.features, self.args = features, args
        # Row id -> why it is none of the game's code or data; what the audit's kind should have been; redirects by caller.
        self.apart = {i: why for why, ids in getattr(features, "NOT_THE_GAMES", {}).items() for i in ids}
        self.kinds = getattr(features, "KINDS", {})
        self.inside = set(getattr(features, "INSIDE", ()))
        self.hook_only_also = set(getattr(features, "HOOK_ONLY_ALSO", ()))
        catalog = json.loads((args.kiln / "schema/registry/gameFunctions.json").read_text())
        self.catalog_by_id = {e["id"]: e for e in catalog["entries"]}
        portions = [json.loads((args.functions / f"portion{n}.json").read_text()) for n in (1, 2, 3)
                    if (args.functions / f"portion{n}.json").is_file()]
        self.portion = [p for part in portions for p in part]
        for p in self.portion:
            p["id"] = RENAMED.get(p["id"], p["id"])
        self.refs = registry_refs(args.kiln / "schema/registry")
        self.instances = instance_registries(args.kiln / "schema/registry")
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
        if row["kind"] not in FUNCTION_KINDS or row["_apart"]:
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
            r["kind"] = self.kinds.get(r["id"], r["kind"])
            r["_apart"] = self.apart.get(r["id"]) if r["kind"] in GAME_KINDS else None
            rows[int(r["id"].rsplit("/", 1)[1])] = r
        return rows

    def features_of(self, audit, features, fns, shared, seen, where):
        rows = self.rows_of(audit)
        out = []
        call_sides = {}
        for f in features:
            here = []
            for n in numbers(f.rows) if f.rows else ():
                if n not in rows:
                    fail(f"{where}: '{f.what}' names row {n} of {audit}, which has none")
                if (audit, n) in seen:
                    fail(f"{where}: row {n} of {audit} is in two features")
                seen.add((audit, n))
                here.append((n, rows[n]))
            functions, unnamed, kinds = {}, {}, {}
            for n, row in here:
                found = row["_functions"] = self.functions_of(row, fns.get(n), f"{where} row {n}")
                if row["_apart"]:
                    continue
                kinds[row["kind"]] = kinds.get(row["kind"], 0) + 1
                how = FUNCTION_KINDS.get(row["kind"])
                for name in found:
                    functions.setdefault((name, INSIDE if row["id"] in self.inside else how), None)
                    if row["kind"] == "call":
                        rside = row.get("side") or "both"
                        gside = (self.catalog_by_id.get(name) or {}).get("side") or "both"
                        eff = intersect_side(rside, gside)
                        if eff is None:
                            fail(f"{where} row {n}: {name} is {gside}-only in Kiln, but audit row says {rside}")
                        call_sides.setdefault(name, set()).add(eff)
                if how and not found:
                    unnamed[row["kind"]] = unnamed.get(row["kind"], 0) + 1
            if f.quiet and (GAME_KINDS & set(kinds) or f.calls or f.hooks):
                fail(f"{where}: '{f.what}' is quiet and touches the game")
            if kinds.get("state-write") and not f.writes:
                fail(f"{where}: '{f.what}' does not say what it writes")
            entry = {"what": f.what, "side": side_of([r for _, r in here])}
            if f.side:
                if not intersect_side(f.side, entry["side"]):
                    fail(f"{where}: '{f.what}' contradicts the audit side")
                entry["side"] = f.side
            # A direct call can coexist with a redirect. The audit totals still count only audit rows.
            for name in f.calls:
                self.known_function(name, where)
                target = self.catalog_by_id.get(name, {})
                if "call" not in target.get("modes", []):
                    # Autoloot calls this internal test directly. uses::only_noted records the denial.
                    if not (where == "auto-loot" and name == "players.buttonHeld" and target.get("stability") == "internal"):
                        fail(f"{where}: {name} has no call mode")
                side = target.get("side", "both")
                eff = intersect_side(entry["side"], side)
                if not eff:
                    fail(f"{where}: {name} is {side}-only in Kiln, but feature says {entry['side']}")
                call_sides.setdefault(name, set()).add(eff)
                functions[name, "called"] = None
            for name in f.hooks:
                functions[self.known_function(name, where), "hooked"] = None
            if shared:
                entry["shared"] = True
            if functions:
                entry["functions"] = [{"id": i, "how": h} for i, h in sorted(functions)]
            if unnamed:
                entry["unnamed"] = sum(unnamed.values())
            fields = []
            for ref, how in f.fields:
                if how not in HOWS:
                    fail(f"{where}: '{f.what}' says {how} of {ref}")
                fields.append({"ref": self.known_ref(ref, where), "how": how})
            if fields:
                entry["fields"] = fields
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
            entry["_also"], entry["_quiet"], entry["_unnamed"] = f.also, f.quiet, unnamed
            out.append(entry)
        return out, rows, call_sides

    def mod(self, mod):
        manifest = json.loads((self.args.ref / mod.manifest).read_text("utf-8-sig"))
        mod_id, name, version = manifest["id"], manifest["name"], str(manifest["version"])
        mod_side = manifest.get("side", "client")
        seen, all_rows, call_sides = set(), [], {}
        features, rows, more_calls = self.features_of(mod.audit, mod.features, mod.fns, False, seen, mod_id)
        for fid, sides in more_calls.items():
            call_sides.setdefault(fid, set()).update(sides)
        all_rows += rows.values()
        missing = sorted(n for n in rows if (mod.audit, n) not in seen)
        if missing:
            fail(f"{mod_id}: no feature holds row(s) {missing} of {mod.audit}")
        for audit, (audits, shared_features) in self.features.SHARED.items():
            if mod.audit not in audits:
                continue
            more, rows, more_calls = self.features_of(audit, shared_features, {}, True, seen, f"{mod_id} {audit}")
            missing = sorted(n for n in rows if (audit, n) not in seen)
            if missing:
                fail(f"{audit}: no feature holds row(s) {missing}")
            features += more
            all_rows += rows.values()
            for fid, sides in more_calls.items():
                call_sides.setdefault(fid, set()).update(sides)
        # The new functions the lists say this mod uses that no row named by its address: into the feature that says so.
        named = {x["id"] for f in features for x in f.get("functions", [])}
        rest = sorted(p["id"] for p in self.portion if mod.short and mod.short in (p.get("mods") or []) and p["id"] not in named)

        def add_also(feature, ids):
            if not ids:
                return
            funcs = feature.setdefault("functions", [])
            for i in ids:
                entry = self.catalog_by_id.get(i) or {}
                is_called = "call" in entry.get("modes", []) and (mod.short, i) not in self.hook_only_also
                funcs.append({"id": i, "how": "called" if is_called else "used"})
                if is_called:
                    eff = intersect_side(feature["side"], entry.get("side") or "both")
                    eff = intersect_side(eff, mod_side) if eff else None
                    if eff:
                        call_sides.setdefault(i, set()).add(eff)

        for f in features:
            patterns = f.pop("_also", [])
            here = [i for i in rest if any(fnmatch.fnmatchcase(i, p) for p in patterns)]
            for p in patterns:
                if "*" not in p:
                    self.known_function(p, f"{mod_id}: {f['what']}")
            if here:
                add_also(f, here)
                rest = [i for i in rest if i not in here]
        if rest:
            extra = {"what": "Other functions of the game it uses (the audit gives no address for them)",
                     "side": mod_side, "kinds": {}}
            add_also(extra, rest)
            features.append(extra)
        writes = []
        for f in features:
            for w in f.get("writes", []):
                if not any(x["name"] == w and x["side"] == f["side"] for x in writes):
                    writes.append({"name": w, "side": f["side"]})
        page = {id(f): (f.pop("_quiet", False), f.pop("_unnamed", {})) for f in features}
        doc = {"format": 1, "id": mod_id, "name": name, "version": version, "side": mod_side,
               "writes": writes, "features": features}
        calls = []
        for fid, sides in sorted(call_sides.items()):
            combined = "both" if "both" in sides or len(sides) > 1 else next(iter(sides))
            eff = intersect_side(combined, mod_side)
            if eff is None:
                fail(f"{mod_id}: called function {fid} is {combined}-only, but mod is {mod_side}-only")
            calls.append({"id": fid, "side": eff})
        if calls:
            doc["calls"] = calls
        if said := in_place(features, self.instances):
            doc["inPlace"] = said
        if mod.notes:
            doc["notes"] = mod.notes
        return doc, all_rows, page

    # --- docs/TRANSLATION.md ------------------------------------------------------------------

    def sum_of(self, mods):
        """The audit's rows that touch the game, by what becomes of them; the files the mods share once."""
        total, apart, done = {}, {}, set()

        def add(key):
            total[key] = total.get(key, 0) + 1

        for _doc, rows, _page in mods:
            for row in rows:
                if row["id"] in done or row["kind"] not in GAME_KINDS:
                    continue
                done.add(row["id"])
                kind, found = row["kind"], row["_functions"]
                if row["_apart"]:
                    apart[row["_apart"]] = apart.get(row["_apart"], 0) + 1
                elif kind == "redirect":
                    add("redirect")
                elif kind in ("hook", "call"):
                    add(f"{kind} named" if found else f"{kind} unnamed")
                elif kind == "patch":
                    add("patch")
                else:
                    add("write field" if row.get("_registry") else "write")
        return total, apart

    def translation(self, mods):
        total, apart = self.sum_of(mods)
        n = lambda key: total.get(key, 0)  # noqa: E731
        calls, writes = n("call named") + n("call unnamed"), n("write field") + n("write")
        out = [
            "# What each Greeneye mod does, and what of it goes through Kiln",
            "",
            "This page describes the released mods from their source code. Nothing here has been tried in the running game yet.",
            "Edit the inputs to `tools/knowledge.py` to update this page.",
            "",
            "The adapter asks Kiln to install hooks and wrap named calls. This lets several mods share a function. "
            "A mod still decides what to call, write and draw. Where Kiln cannot install a hook, the adapter can use "
            "a jump like Greeneye Loader's. “Noted with Kiln” means that Kiln's Gate records the place and the mod's name.",
            "",
            "For each started mod the adapter uses a list of functions found in its source. It asks Kiln to prepare "
            "`advanced` and `service` functions on the appropriate tick (`prepare_call`). The report lists "
            "`internal` functions without logging them to Kiln. When the mod writes an instance field directly, "
            "the adapter declares that field to Kiln (`declare_in_place`). A declaration describes a possible write.",
            "",
            "Kiln can send hidden chat lines that reach the server unchanged. The mod still handles the replies. "
            "See the [input and chat notes](how-it-works.md#keyboard-and-mouse) for the exceptions.",
            "",
            "## All mods together",
            "",
            "This table counts entries in the original audit. One entry may cover several places. The feature lists "
            "below also include calls and hooks found in later source checks. The adapter reports the places it found "
            "at startup in `kiln/state/greeneye-adapter.json`.",
            "",
            "| What the mods do | What becomes of it | Entries |",
            "|---|---|---|",
            f"| Run their code around a function of the game | See the places below. Kiln knows the function by name in "
            f"{n('hook named')} entries | {n('hook named') + n('hook unnamed')} |",
            f"| Take over single calls of the game | See the places below | {n('redirect')} |",
            f"| Change the game's code themselves | Stays, noted with Kiln | {n('patch')} |",
            f"| Call the game's functions themselves | Kiln has names for {n('call named')} entries | {calls} |",
            f"| Write the game's data themselves, some of it for one moment only | {n('write field')} entries "
            f"write values that Kiln's registries have too | {writes} |",
            "",
        ]
        if apart:
            left = sum(apart.values())
            out += [f"{left} more {'entry is' if left == 1 else 'entries are'} left out: not the game's own code or data in a released mod, but "
                    + ", ".join(f"{count} {why}" for why, count in sorted(apart.items(), key=lambda x: -x[1])) + ".", ""]
        out += places_counted()
        out += [
            "The adapter cannot track every Windows function a mod looks up at runtime. Code changes made through "
            "those functions may be missing from the report.",
            "",
            "The tables omit routine settings, key bindings, startup and reload steps.",
            "",
            "## What several mods share",
            "",
            *HEAD,
        ]
        shared = {}
        for doc, _rows, page in mods:
            for f in doc["features"]:
                if f.get("shared") and not page[id(f)][0]:
                    shared.setdefault(f["what"], (f, page[id(f)][1], []))[2].append(doc["name"])
        for what, (f, unnamed, names) in shared.items():
            if through(f, unnamed, self.whole) or itself(f, unnamed):
                out.append(row_of(f"{what} ({', '.join(names)})", f, unnamed, self.whole))
        out.append("")
        for doc, _rows, page in mods:
            out += [f"## {doc['name']} {doc['version']}", "",
                    f"`{doc['id']}`, {SIDES[doc['side']]}", ""]
            own, table = [], []
            for f in doc["features"]:
                quiet, unnamed = page[id(f)]
                if quiet or f.get("shared"):
                    continue
                if through(f, unnamed, self.whole) or itself(f, unnamed):
                    table.append(row_of(f["what"], f, unnamed, self.whole))
                else:
                    own.append(f["what"])
            if table:
                out += [*HEAD, *table, ""]
            if own:
                out += ["Without touching the game's code or data:", "", *(f"- {what}" for what in own), ""]
            for note in doc.get("notes", []):
                out += [note, ""]
        return "\n".join(out)


HEAD = ["| What it does | Its code in the game | What it does to the game itself |", "|---|---|---|"]
SIDES = {"client": "in the game", "server": "on the server", "both": "in the game and on the server"}


def row_of(what, f, unnamed, whole):
    cells = (what, through(f, unnamed, whole), itself(f, unnamed))
    return "| " + " | ".join(c.replace("|", "\\|") for c in cells) + " |"


def sentences(words):
    return " ".join(w[0].upper() + w[1:] + "." for w in words)


def several(n, one):
    return f"{n} {one}" if n == 1 else f"{n} {one}s"


def through(f, unnamed, whole):
    """How the mod's code gets into the game: what the adapter does for it."""
    by = {}
    for x in f.get("functions", []):
        verb = {"hooked": "hook on", "one call redirected": "hook on" if x["id"] in whole else "takes over calls of",
                INSIDE: "takes over calls inside"}.get(x["how"])
        if verb:
            by.setdefault(verb, []).append(f"`{x['id']}`")
    words = [f"{verb} {', '.join(sorted(set(ids)))}" for verb, ids in by.items()]
    if n := unnamed.get("hook", 0) + unnamed.get("redirect", 0):
        words.append(several(n, "place") + " without a name in Kiln")
    return sentences(words)


def itself(f, unnamed):
    """What the mod does to the game by itself."""
    words, kinds = [], f.get("kinds", {})
    changed = [f"`{x['id']}`" for x in f.get("functions", []) if x["how"] == "code changed"]
    if kinds.get("patch"):
        words.append("changes the game's code" + (f" in {', '.join(changed)}" if changed else ""))
    if names := f.get("writes", []):
        words.append("writes " + (", ".join(names[:-1]) + " and " + names[-1] if len(names) > 1 else names[0]))
    called = {x["id"] for x in f.get("functions", []) if x["how"] == "called"}
    if called or unnamed.get("call"):
        words.append("uses " + (several(len(called), "function") + " of the game" if called else "functions of the game")
                     + (" and some without a name in Kiln" if called and unnamed.get("call") else ""))
    if f.get("own"):
        words.append(f["own"])
    for how, said in (("writes in place", "Kiln's registry shows it as"), ("same as", "Kiln has its own way to do this:")):
        if refs := [f"`{x['ref']}`" for x in f.get("fields", []) if x["how"] == how]:
            words.append(f"{said} {', '.join(refs)}")
    return sentences(words)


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
    files = {args.out / f"{doc['id']}.json": json.dumps(doc, indent=1, ensure_ascii=False) + "\n" for doc, _, _ in mods}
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
