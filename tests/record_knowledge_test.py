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
    ids = ["world.playerSystem", "ui.playStateUi", *knowledge.whole_list()]
    put(root / "kiln/schema/registry/gameFunctions.json", {"entries": [{"id": i, "symbol": i + "Sym"} for i in ids]})
    put(root / "kiln/schema/registry/playerState.json",
        {"registry": "playerState", "kind": "instance",
         "fields": [{"name": "attributes", "fields": [{"name": "stamina"}]}, {"name": "velocity", "fields": [{"name": "x"}]},
                    {"name": "level"}]})
    put(root / "kiln/schema/registry/fog.json", {"registry": "fog", "fields": [{"name": "thickness"}]})  # a definition
    put(root / "audit/some-mod.json", [
        {"id": "some-mod/1", "kind": "hook", "side": "client", "game": {"symbol": "world.playerSystem"}},
        {"id": "some-mod/2", "kind": "state-write", "side": "client", "game": {"symbol": "a field"}},
    ])
    put(root / "ref/some-mod/mod.json", {"id": "some-mod", "name": "Some Mod", "version": "2.0"})

    def run(features, fns="{}", *extra, more=""):
        put(root / "features.py",
            f"from knowledge_features import F, Mod\n{more}\n"
            f"MODS = [Mod('some-mod', 'some-mod/mod.json', features=[{features}], fns={fns}, notes=['A note.'])]\n"
            "SHARED = {}\n")
        return subprocess.run(
            [sys.executable, "-I", "-B", str(TOOLS / "knowledge.py"), "--audit", str(root / "audit"), "--functions",
             str(root / "functions"), "--kiln", str(root / "kiln"), "--ref", str(root / "ref"), "--client-exe", "none",
             "--features", str(root / "features.py"), "--out", str(root / "out"), "--doc", str(root / "out/T.md"), *extra],
            capture_output=True, text=True)

    def stops(run_, words, what):
        check(run_.returncode != 0 and words in run_.stderr, f"{what}: {run_.returncode} {run_.stderr.strip()[-200:]}")

    stamina = "('playerState.attributes.stamina', 'writes in place')"
    good = f"F('Sprints without stamina', '1-2', fields=[{stamina}], writes=['stamina'])"
    result = run(good)
    check(result.returncode == 0, "a right audit: " + result.stderr[-300:])
    if result.returncode == 0:
        doc = json.loads((root / "out/some-mod.json").read_text())
        feature = doc["features"][0]
        check(doc["format"] == 1 and doc["version"] == "2.0" and doc["notes"] == ["A note."]
              and doc["writes"] == [{"name": "stamina", "side": "client"}]
              and feature["functions"] == [{"id": "world.playerSystem", "how": "hooked"}]
              and feature["fields"] == [{"ref": "playerState.attributes.stamina", "how": "writes in place"}],
              f"what it writes: {doc}")
        text = (root / "out/T.md").read_text()
        check("Some Mod" in text and "A note." in text and "Hook on `world.playerSystem`." in text
              and "by name | A Kiln hook on that function | 1 |" in text, "the page")
        check(doc["inPlace"] == [{"ref": "playerState[*].attributes.stamina", "side": "client"}], f"in place: {doc}")
        check(run(good, "{}", "--check").returncode == 0, "--check on fresh files")
        put(root / "out/some-mod.json", "{}\n")
        stops(run(good, "{}", "--check"), "not up to date", "--check on a changed file")

    more = ("('playerState.velocity.x', 'writes in place'), ('fog.thickness', 'writes in place'), "
            "('playerState.level', 'reads')")
    result = run(f"F('Sprints', '1-2', fields=[{stamina}, {more}], writes=['stamina'])")
    check(result.returncode == 0, "several fields: " + result.stderr[-300:])
    if result.returncode == 0:
        doc = json.loads((root / "out/some-mod.json").read_text())
        check([x["ref"] for x in doc["inPlace"]] == ["playerState[*].attributes.stamina", "playerState[*].velocity.x"],
              f"only what it writes of a thing in the world: {doc['inPlace']}")

    stops(run(good, "{1: ['world.playerSystems']}"), "not a function Kiln lists", "a wrong function name")
    stops(run(good.replace("attributes.stamina", "attributes.stanima")), "not a registry field", "a wrong registry ref")
    stops(run("F('x', '1')"), "no feature holds row(s) [2]", "a row left out")
    stops(run("F('x', '1-3')"), "which has none", "a row that is not there")
    stops(run("F('x', '1-2', writes=['x']), F('y', '2')"), "in two features", "a row twice")
    stops(run("F('x', '1-2')"), "does not say what it writes", "a write without a name")
    stops(run("F('x', '1-2', writes=['x'], quiet=True)"), "is quiet and touches the game", "a hook left off the page")

    # What the audit's kind or address does not say: calls inside a function, another kind, nothing of the game's.
    result = run("F('Looks', '1'), F('Counts', '2')", more="KINDS = {'some-mod/1': 'redirect'}\nINSIDE = ['some-mod/1']\n"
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

found = list(knowledge_match.addresses("client 0x10 / server 0x20 (was 0x99), 0x30", "client"))
check(found == [("client", 0x10), ("server", 0x20), ("server", 0x30)], f"addresses: {found}")

print(f"record knowledge: {checks} checks, {failed} failed")
sys.exit(1 if failed else 0)
