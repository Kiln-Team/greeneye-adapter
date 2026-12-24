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
        {"registry": "playerState", "fields": [{"name": "attributes", "fields": [{"name": "stamina"}]}]})
    put(root / "audit/some-mod.json", [
        {"id": "some-mod/1", "kind": "hook", "side": "client", "game": {"symbol": "world.playerSystem"}},
        {"id": "some-mod/2", "kind": "state-write", "side": "client", "game": {"symbol": "a field"}},
    ])
    put(root / "ref/some-mod/mod.json", {"id": "some-mod", "name": "Some Mod", "version": "2.0"})

    def run(features, fns="{}", *extra):
        put(root / "features.py",
            "from knowledge_features import F, Mod\n"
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
        check("Some Mod" in text and "A note." in text, "the page")
        check(run(good, "{}", "--check").returncode == 0, "--check on fresh files")
        put(root / "out/some-mod.json", "{}\n")
        stops(run(good, "{}", "--check"), "not up to date", "--check on a changed file")

    stops(run(good, "{1: ['world.playerSystems']}"), "not a function Kiln lists", "a wrong function name")
    stops(run(good.replace("attributes.stamina", "attributes.stanima")), "not a registry field", "a wrong registry ref")
    stops(run("F('x', '1')"), "no feature holds row(s) [2]", "a row left out")
    stops(run("F('x', '1-3')"), "which has none", "a row that is not there")
    stops(run("F('x', '1-2'), F('y', '2')"), "in two features", "a row twice")

    try:
        knowledge_match.Lists({"entries": []}, [[{"id": "world.gone"}]], root, {})
        check(False, "a new function the catalog lacks")
    except SystemExit as error:
        check("world.gone" in str(error), "a new function the catalog lacks")

found = list(knowledge_match.addresses("client 0x10 / server 0x20 (was 0x99), 0x30", "client"))
check(found == [("client", 0x10), ("server", 0x20), ("server", 0x30)], f"addresses: {found}")

print(f"record knowledge: {checks} checks, {failed} failed")
sys.exit(1 if failed else 0)
