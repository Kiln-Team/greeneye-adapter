#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""tools/knowledge.py on a made-up audit: a wrong function name or registry ref, a row left out or named twice stop it."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent / "tools"
sys.path.insert(0, str(TOOLS))
sys.dont_write_bytecode = True
import knowledge  # noqa: E402
import knowledge_match  # noqa: E402

checks = failed = 0


def check(ok, what):
    global checks, failed
    checks += 1
    failed += not ok
    if not ok:
        print("FAIL", what)


def put(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(value if isinstance(value, str) else json.dumps(value))


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    ids = ["world.playerSystem", "ui.playStateUi", "ui.dispatchCommand", "queries.voxelRay", "ui.button",
           "render.sceneTick", *knowledge.whole_list()]
    catalog_entries = []
    for i in ids:
        entry = {"id": i, "symbol": i + "Sym", "side": "both", "modes": ["call", "observe", "before", "after"]}
        if i == "ui.dispatchCommand":
            entry["side"] = "client"
        elif i == "world.playerSystem":
            entry["modes"] = ["observe"]
        elif i == "ui.button":
            entry["side"] = "client"
            entry["modes"] = ["call"]
        elif i == "render.sceneTick":
            entry["side"] = "client"
        catalog_entries.append(entry)
    put(root / "kiln/schema/registry/gameFunctions.json", {"entries": catalog_entries})
    put(root / "functions/portion1.json", [
        {"id": "ui.button", "modes": ["call"], "mods": ["some-mod"]},
        {"id": "world.playerSystem", "modes": ["observe"], "mods": ["some-mod"]},
        {"id": "render.sceneTick", "modes": ["call", "observe", "before"], "mods": ["some-mod"]},
    ])
    put(root / "kiln/schema/registry/playerState.json",
        {"registry": "playerState", "kind": "instance",
         "fields": [{"name": "attributes", "fields": [{"name": "stamina"}]}, {"name": "velocity", "fields": [{"name": "x"}]},
                    {"name": "airJumpsUsed"}, {"name": "updraftUsed"}, {"name": "gliderBlocked"}, {"name": "level"}]})
    put(root / "kiln/schema/registry/fog.json", {"registry": "fog", "fields": [{"name": "thickness"}]})  # a definition
    put(root / "audit/some-mod.json", [
        {"id": "some-mod/1", "kind": "hook", "side": "client", "game": {"symbol": "world.playerSystem"}},
        {"id": "some-mod/2", "kind": "state-write", "side": "client", "game": {"symbol": "a field"}},
        {"id": "some-mod/3", "kind": "call", "side": "client", "game": {"symbol": "ui.dispatchCommand"}},
        {"id": "some-mod/4", "kind": "call", "side": "server", "game": {"symbol": "queries.voxelRay"}},
    ])
    put(root / "ref/some-mod/mod.json", {"id": "some-mod", "name": "Some Mod", "version": "2.0", "side": "both"})

    def run(features, fns="{}", *extra, more=""):
        put(root / "features.py",
            f"from knowledge_features import F, Mod\n{more}\n"
            f"MODS = [Mod('some-mod', 'some-mod/mod.json', short='some-mod', features=[{features}], fns={fns}, notes=['A note.'])]\n"
            "SHARED = {}\n")
        return subprocess.run(
            [sys.executable, "-I", "-B", str(TOOLS / "knowledge.py"), "--audit", str(root / "audit"), "--functions",
             str(root / "functions"), "--kiln", str(root / "kiln"), "--ref", str(root / "ref"), "--client-exe", "none",
             "--features", str(root / "features.py"), "--out", str(root / "out"), "--doc", str(root / "out/T.md"), *extra],
            capture_output=True, text=True)

    def stops(run_, words, what):
        check(run_.returncode != 0 and words in run_.stderr, f"{what}: {run_.returncode} {run_.stderr.strip()[-200:]}")

    stamina = "('playerState.attributes.stamina', 'writes in place')"
    good = (f"F('Sprints without stamina', '1-2', fields=[{stamina}], writes=['stamina']), "
            "F('Sends chat and casts rays', '3-4', also=['ui.*', 'render.*'])")
    result = run(good, "{}", more="HOOK_ONLY_ALSO = {('some-mod', 'render.sceneTick')}")
    check(result.returncode == 0, "a right audit: " + result.stderr[-300:])
    if result.returncode == 0:
        doc = json.loads((root / "out/some-mod.json").read_text())
        feature = doc["features"][0]
        check(doc["format"] == 1 and doc["version"] == "2.0" and doc["notes"] == ["A note."]
              and doc["writes"] == [{"name": "stamina", "side": "client"}]
              and feature["functions"] == [{"id": "world.playerSystem", "how": "hooked"}]
              and feature["fields"] == [{"ref": "playerState.attributes.stamina", "how": "writes in place"}],
              f"what it writes: {doc}")
        # Calls keep each row's side (never promoting a client call to 'both' in a mixed feature), include callable 'also'
        # entries, and leave out hook-only / non-call entries.
        check(doc.get("calls") == [
            {"id": "queries.voxelRay", "side": "server"},
            {"id": "ui.button", "side": "client"},
            {"id": "ui.dispatchCommand", "side": "client"},
        ], f"calls with exact sides and no hook-only functions: {doc.get('calls')}")
        f1_fns = {x["id"]: x["how"] for x in doc["features"][1]["functions"]}
        check(f1_fns.get("ui.button") == "called" and f1_fns.get("render.sceneTick") == "used",
              f"called vs hook-only also: {f1_fns}")
        text = (root / "out/T.md").read_text()
        check("Some Mod" in text and "A note." in text and "Hook on `world.playerSystem`." in text
              and "by name | A Kiln hook on that function | 1 |" in text
              and "Nothing here has been tried in the running game yet." in text, "the page")
        check(doc["inPlace"] == [{"ref": "playerState[*].attributes.stamina", "side": "client"}], f"in place: {doc}")
        check(run(good, "{}", "--check", more="HOOK_ONLY_ALSO = {('some-mod', 'render.sceneTick')}").returncode == 0,
              "--check on fresh files")
        put(root / "out/some-mod.json", "{}\n")
        stops(run(good, "{}", "--check", more="HOOK_ONLY_ALSO = {('some-mod', 'render.sceneTick')}"),
              "not up to date", "--check on a changed file")

    more = ("('playerState.velocity.x', 'writes in place'), ('playerState.airJumpsUsed', 'writes in place'), "
            "('playerState.updraftUsed', 'writes in place'), ('playerState.gliderBlocked', 'writes in place'), "
            "('fog.thickness', 'writes in place'), ('playerState.level', 'reads')")
    result = run(f"F('Sprints', '1-2', fields=[{stamina}, {more}], writes=['stamina']), F('Calls', '3-4')")
    check(result.returncode == 0, "several fields: " + result.stderr[-300:])
    if result.returncode == 0:
        doc = json.loads((root / "out/some-mod.json").read_text())
        check([x["ref"] for x in doc["inPlace"]] == [
            "playerState[*].airJumpsUsed", "playerState[*].attributes.stamina", "playerState[*].gliderBlocked",
            "playerState[*].updraftUsed", "playerState[*].velocity.x"],
            f"only what it writes of a thing in the world: {doc['inPlace']}")

    stops(run(good, "{1: ['world.playerSystems']}"), "not a function Kiln lists", "a wrong function name")
    stops(run(good.replace("attributes.stamina", "attributes.stanima")), "not a registry field", "a wrong registry ref")
    stops(run("F('x', '1'), F('y', '3-4')"), "no feature holds row(s) [2]", "a row left out")
    stops(run("F('x', '1-5')"), "which has none", "a row that is not there")
    stops(run("F('x', '1-2', writes=['x']), F('y', '2-4')"), "in two features", "a row twice")
    stops(run("F('x', '1-2'), F('y', '3-4')"), "does not say what it writes", "a write without a name")
    stops(run("F('x', '1-2', writes=['x'], quiet=True), F('y', '3-4')"), "is quiet and touches the game", "a hook left off the page")

    def with_call(name):
        return run(good.replace("writes=['stamina']", f"writes=['stamina'], calls=['{name}']"))

    stops(with_call("world.noSuch"), "not a function Kiln lists", "unknown source call")
    stops(with_call("world.playerSystem"), "no call mode", "source call without a callable binding")
    stops(run(good.replace("'3-4', also", "'3', also").replace("'render.*'])", "'render.*']), F('Server', '4', calls=['ui.button'])")),
          "client-only in Kiln", "source call contradicts feature side")
    result = with_call("queries.voxelRay")
    check(result.returncode == 0, "source call also in another feature: " + result.stderr[-250:])
    if result.returncode == 0:
        doc = json.loads((root / "out/some-mod.json").read_text())
        check([c for c in doc["calls"] if c["id"] == "queries.voxelRay"] == [{"id": "queries.voxelRay", "side": "both"}],
              "same function called on two sides is listed once")

    # A call row whose audit side contradicts Kiln's catalog side must stop loudly.
    put(root / "audit/some-mod.json", [
        {"id": "some-mod/1", "kind": "hook", "side": "client", "game": {"symbol": "world.playerSystem"}},
        {"id": "some-mod/2", "kind": "state-write", "side": "client", "game": {"symbol": "a field"}},
        {"id": "some-mod/3", "kind": "call", "side": "server", "game": {"symbol": "ui.dispatchCommand"}},
        {"id": "some-mod/4", "kind": "call", "side": "server", "game": {"symbol": "queries.voxelRay"}},
    ])
    stops(run(good, "{}"), "client-only in Kiln", "a call row contradicting Kiln's side")

    # Restore audit for the rest of the checks.
    put(root / "audit/some-mod.json", [
        {"id": "some-mod/1", "kind": "hook", "side": "client", "game": {"symbol": "world.playerSystem"}},
        {"id": "some-mod/2", "kind": "state-write", "side": "client", "game": {"symbol": "a field"}},
        {"id": "some-mod/3", "kind": "call", "side": "client", "game": {"symbol": "ui.dispatchCommand"}},
        {"id": "some-mod/4", "kind": "call", "side": "server", "game": {"symbol": "queries.voxelRay"}},
    ])

    # What the audit's kind or address does not say: calls inside a function, another kind, nothing of the game's.
    result = run("F('Looks', '1'), F('Counts', '2'), F('Calls', '3-4')",
                 more="KINDS = {'some-mod/1': 'redirect'}\nINSIDE = ['some-mod/1']\n"
                      "NOT_THE_GAMES = {'about the mod\\'s own things': ['some-mod/2']}")
    check(result.returncode == 0, "rows set right by hand: " + result.stderr[-300:])
    if result.returncode == 0:
        doc, text = json.loads((root / "out/some-mod.json").read_text()), (root / "out/T.md").read_text()
        check(doc["features"][0]["functions"] == [{"id": "world.playerSystem", "how": knowledge.INSIDE}]
              and doc["features"][1]["kinds"] == {} and "Takes over calls inside `world.playerSystem`." in text
              and "- Counts" in text and "1 about the mod's own things" in text,
              "calls inside a function, and a row that is none of the game's")

    class Exe:  # two calls, of which Kiln names the first
        sha = "made-up"

        def call_at(self, rva):
            return {0x10: 0x100, 0x20: 0x100}.get(rva)

        def function_of(self, rva):
            return None

    put(root / "builds/client/made-up.json", {"symbols": {"firstCall": "0x10"}})
    lists = knowledge_match.Lists(
        {"entries": [{"id": "world.x", "symbol": "x", "calls": [{"name": "first", "symbol": "firstCall"}]}]}, [],
        root / "builds", {"client": Exe()})
    named = [lists.match({"game": {"rva": rva}})["named"] for rva in ("0x10", "0x10, 0x20", "0x20", "0x30", "")]
    check(named == [True, False, False, False, False], f"a row all of whose calls Kiln names: {named}")

    try:
        knowledge_match.Lists({"entries": []}, [[{"id": "world.gone"}]], root, {})
        check(False, "a new function the catalog lacks")
    except SystemExit as error:
        check("world.gone" in str(error), "a new function the catalog lacks")

# Check every real knowledge/*.json against Kiln's synced instance registry fields (tools/sync-kiln.sh) and call rules.
REPO = TOOLS.parent
instance_file = REPO / "sdk/instance_fields.txt"
check(instance_file.is_file(), "sdk/instance_fields.txt exists (synced by tools/sync-kiln.sh)")
if instance_file.is_file():
    valid_fields = {line.strip() for line in instance_file.read_text().splitlines() if line.strip() and not line.startswith("#")}
    check(len(valid_fields) > 50, f"synced instance fields count: {len(valid_fields)}")
    docs = {p.stem: json.loads(p.read_text()) for p in sorted((REPO / "knowledge").glob("*.json"))}
    check(len(docs) == 12, f"12 knowledge files: {len(docs)}")
    in_place_refs = {}
    for stem, doc in docs.items():
        refs = []
        for entry in doc.get("inPlace", []):
            ref = entry.get("ref", "")
            side = entry.get("side", "")
            stripped = ref.replace("[*]", "")
            check(stripped in valid_fields and side in ("client", "server", "both"),
                  f"{stem}: invalid inPlace entry {entry}")
            refs.append(ref)
        in_place_refs[stem] = set(refs)
        calls = doc.get("calls", [])
        if stem != "hd-map":
            check(len(calls) > 0, f"{stem}: has top-level calls list")
        ids_seen = [c["id"] for c in calls]
        check(ids_seen == sorted(set(ids_seen)), f"{stem}: calls are sorted and unique")
        for c in calls:
            check(c.get("side") in ("client", "server", "both"), f"{stem}: call side valid {c}")
            if doc["side"] == "client":
                check(c["side"] == "client", f"{stem}: client-only mod never lists non-client call {c}")
            if c["id"] == "ui.dispatchCommand":
                check(c["side"] == "client", f"{stem}: ui.dispatchCommand is client-only, got {c}")
    check({"playerState[*].airJumpsUsed", "playerState[*].updraftUsed"} <= in_place_refs["air-time"],
          f"air-time declares airJumpsUsed and updraftUsed: {sorted(in_place_refs['air-time'])}")
    check("playerState[*].gliderBlocked" in in_place_refs["map-teleport"],
          f"map-teleport declares gliderBlocked: {sorted(in_place_refs['map-teleport'])}")
    check(not in_place_refs["deshrouded"], "deshrouded does not put definition fog.* in inPlace")
    panel = {"skills.uiLayerBegin", "skills.uiLayerEnd", "ui.uiScopeOpen", "ui.frameEnd",
             "ui.nativeTextLine", "ui.nativeTextDraw"}
    images = {"ui.imageRegister", "ui.imageUnregister", "ui.imageUpload", "ui.bindImage",
              "preview.imageRelease", "render.cmdChunkAlloc"}
    source_calls = {
        "air-time": {"gameplay.programTime", "items.attrFind", "vfx.fxStop", "world.currentEntityId"},
        "quick-deposit": {"render.outlineInstance", "ui.childFrame", "ui.frameEnd"},
        "auto-loot": panel | {"ui.childFrame", "ui.frameSetSize", "ui.drawImageRef", "vfx.setTransform",
                              "players.buttonHeld", "items.componentMapFind"},
        "find": panel | {"ui.childFrame", "ui.subLayerPush", "ui.subLayerPop", "render.outlineInstance"},
        "town-portal": panel | images | {"ui.drawImageSubUv", "ui.playSound", "vfx.setTransform", "world.readOther",
                                         "world.markWritten", "items.writeComponentTick", "preview.imageSize",
                                         "render.passDeclareUse", "render.passFlushBarriers", "render.resolveHandle"},
        "unlock-map-markers": images,
    }
    for mid, ids in source_calls.items():
        calls = {c["id"]: c["side"] for c in docs[mid]["calls"]}
        for fid in sorted(ids):
            side = "both" if (mid, fid) in {("auto-loot", "players.buttonHeld"), ("auto-loot", "items.componentMapFind"),
                                             ("town-portal", "world.readOther"), ("town-portal", "world.markWritten")} else "client"
            check(calls.get(fid) == side, f"{mid} calls {fid} on {side}")
        called = {x["id"] for f in docs[mid]["features"] for x in f.get("functions", []) if x["how"] == "called"}
        check(called == calls.keys(), f"{mid} feature calls and top-level calls agree")
    for mid, ids in {"town-portal": {"render.viewUpdate", "render.importImage"},
                     "quick-deposit": {"world.currentEntityId", "gameplay.emitEvent"},
                     "auto-loot": {"world.entityRecord"}}.items():
        check(not ids.intersection(c["id"] for c in docs[mid]["calls"]), f"{mid} excludes lookups and unused code")
    for mid, version in (("auto-loot", "1.4.2"), ("unlock-map-markers", "1.4.9")):
        check(docs[mid]["version"] == version, f"{mid} source version {version}")
    for mid in ("air-time", "unlock-map-markers"):
        check({f"localCamera[*].position.{axis}" for axis in "xyz"} <= in_place_refs[mid], f"{mid} shifts camera output")
    check({"ref": "playerState[*].pendingFallDamage", "side": "both"} in docs["air-time"]["inPlace"],
          "Air Time clears a player's pending fall damage on both sides")
    check(any(e == {"ref": "playerState[*].outsideCountdown", "side": "client"} for e in docs["air-time"]["inPlace"]),
          "Air Time installs the height hook on the client only")

    # Hook-only functions from portion*.json must not appear in calls.
    check("world.playerSystem" not in {c["id"] for c in docs["air-time"].get("calls", [])},
          "air-time calls excludes hook-only world.playerSystem")
    check("render.brickTreeCreate" not in {c["id"] for c in docs["town-portal"].get("calls", [])}
          and "render.memoryAllocate" not in {c["id"] for c in docs["town-portal"].get("calls", [])},
          "town-portal calls excludes hook-only render.brickTreeCreate and render.memoryAllocate")
    check("render.sceneTick" not in {c["id"] for c in docs["unlock-map-markers"].get("calls", [])}
          and "render.viewDestroy" not in {c["id"] for c in docs["unlock-map-markers"].get("calls", [])},
          "unlock-map-markers calls excludes hook-only render.sceneTick and render.viewDestroy")

found = list(knowledge_match.addresses("client 0x10 / server 0x20 (was 0x99), 0x30", "client"))
check(found == [("client", 0x10), ("server", 0x20), ("server", 0x30)], f"addresses: {found}")

print(f"record knowledge: {checks} checks, {failed} failed")
sys.exit(1 if failed else 0)
