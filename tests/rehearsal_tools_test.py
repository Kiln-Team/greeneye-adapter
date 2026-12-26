#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Unit tests for tools/rehearsal_exe.py, tools/rehearsal_table.py and tools/rehearsal_check.py."""
import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import rehearsal_check  # noqa: E402
import rehearsal_exe  # noqa: E402
import rehearsal_table  # noqa: E402


def make_synthetic_pe64() -> bytes:
    """Builds a minimal valid PE32+ image with .text, .rdata, .pdata and trailing cert bytes."""
    file_align = 0x200
    sec_align = 0x1000
    e_lfanew = 0x80
    num_sections = 3
    opt_size = 0xF0  # PE32+ standard optional header with 16 data directories
    size_of_headers = 0x400

    text_raw = 0x400
    text_rsize = 0x200
    text_va = 0x1000
    text_vsize = 0x120
    text_bytes = bytes([0x48, 0x83, 0xEC, 0x28, 0xE8, 0x10, 0x00, 0x00, 0x00, 0x48, 0x83, 0xC4, 0x28, 0xC3]) + bytes(
        text_rsize - 14
    )

    rdata_raw = 0x600
    rdata_rsize = 0x200
    rdata_va = 0x2000
    rdata_vsize = 0x100
    rdata_bytes = b"\x00" * rdata_rsize

    pdata_raw = 0x800
    pdata_rsize = 0x200
    pdata_va = 0x3000
    pdata_vsize = 0x0C
    pdata_bytes = struct.pack("<III", 0x1000, 0x100E, 0x2000) + bytes(pdata_rsize - 12)

    size_of_image = 0x4000
    orig_entry = 0x1000
    orig_import_va, orig_import_sz = 0x2040, 0x28
    orig_iat_va, orig_iat_sz = 0x2000, 0x20
    orig_tls_va, orig_tls_sz = 0x2080, 0x28
    orig_lcfg_va, orig_lcfg_sz = 0x20B0, 0x40
    cert_off = 0xA00
    cert_bytes = b"CERTDATA" * 8

    hdr = bytearray(size_of_headers)
    struct.pack_into("<H", hdr, 0, 0x5A4D)  # MZ
    struct.pack_into("<I", hdr, 0x3C, e_lfanew)
    struct.pack_into("<I", hdr, e_lfanew, 0x00004550)  # PE\0\0
    # COFF header
    coff = e_lfanew + 4
    struct.pack_into("<HHIIIHH", hdr, coff, 0x8664, num_sections, 0x6789ABCD, 0, 0, opt_size, 0x22)
    # Optional header (PE32+)
    opt = coff + 20
    struct.pack_into("<HBBIIIIIQIIHHHHHHIIIIHHQQQQII", hdr, opt,
                     0x20B, 14, 0, text_rsize, rdata_rsize, 0, orig_entry, text_va,
                     0x140000000, sec_align, file_align, 6, 0, 0, 0, 6, 0, 0,
                     size_of_image, size_of_headers, 0x12345,
                     2,       # Subsystem = WINDOWS_GUI
                     0xC160,  # DllCharacteristics incl. GUARD_CF (0x4000)
                     0x100000, 0x1000, 0x100000, 0x1000, 0, 16)
    dd = opt + 112
    dirs = {
        1: (orig_import_va, orig_import_sz),
        3: (pdata_va, pdata_vsize),
        4: (cert_off, len(cert_bytes)),
        9: (orig_tls_va, orig_tls_sz),
        10: (orig_lcfg_va, orig_lcfg_sz),
        12: (orig_iat_va, orig_iat_sz),
    }
    for idx, (va, sz) in dirs.items():
        struct.pack_into("<II", hdr, dd + idx * 8, va, sz)

    sec_off = opt + opt_size
    sections = [
        (b".text\x00\x00\x00", text_vsize, text_va, text_rsize, text_raw, 0x60000020),
        (b".rdata\x00\x00", rdata_vsize, rdata_va, rdata_rsize, rdata_raw, 0x40000040),
        (b".pdata\x00\x00", pdata_vsize, pdata_va, pdata_rsize, pdata_raw, 0x40000040),
    ]
    for i, (name, vsz, va, rsz, raw, chars) in enumerate(sections):
        struct.pack_into("<8sIIIIIIHHI", hdr, sec_off + i * 40, name, vsz, va, rsz, raw, 0, 0, 0, 0, chars)

    return bytes(hdr) + text_bytes + rdata_bytes + pdata_bytes + cert_bytes


class RehearsalExeTest(unittest.TestCase):
    def test_rewrite_preserves_text_and_adds_rehearsal_section(self):
        raw = make_synthetic_pe64()
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "game.exe"
            dst = Path(tmp) / "rehearsal.exe"
            src.write_bytes(raw)
            info = rehearsal_exe.rewrite(src, dst)
            out = dst.read_bytes()

        e_lfanew = struct.unpack_from("<I", out, 0x3C)[0]
        coff = e_lfanew + 4
        machine, nsec, ts, _, _, opt_sz, _ = struct.unpack_from("<HHIIIHH", out, coff)
        self.assertEqual(machine, 0x8664)
        self.assertEqual(nsec, 4)
        self.assertEqual(ts, 0x6789ABCD)

        opt = coff + 20
        entry = struct.unpack_from("<I", out, opt + 16)[0]
        size_of_image = struct.unpack_from("<I", out, opt + 56)[0]
        checksum = struct.unpack_from("<I", out, opt + 64)[0]
        subsystem, dll_char = struct.unpack_from("<HH", out, opt + 68)
        self.assertEqual(entry, 0x4000)
        self.assertEqual(size_of_image, 0x5000)
        self.assertEqual(checksum, 0)
        self.assertEqual(subsystem, 3)  # CONSOLE
        self.assertEqual(dll_char & 0x4000, 0)  # GUARD_CF cleared

        # Original .text untouched at exact same offset
        self.assertEqual(out[0x400:0x600], raw[0x400:0x600])

        # Data directories: import/IAT point to .reh, TLS/LOAD_CONFIG/SECURITY zeroed, .pdata kept
        dd = opt + 112
        imp_va, imp_sz = struct.unpack_from("<II", out, dd + 1 * 8)
        exc_va, exc_sz = struct.unpack_from("<II", out, dd + 3 * 8)
        sec_va, sec_sz = struct.unpack_from("<II", out, dd + 4 * 8)
        tls_va, tls_sz = struct.unpack_from("<II", out, dd + 9 * 8)
        lcfg_va, lcfg_sz = struct.unpack_from("<II", out, dd + 10 * 8)
        iat_va, iat_sz = struct.unpack_from("<II", out, dd + 12 * 8)
        self.assertEqual((imp_va, imp_sz), (0x4100, 40))
        self.assertEqual((exc_va, exc_sz), (0x3000, 0x0C))
        self.assertEqual((sec_va, sec_sz), (0, 0))
        self.assertEqual((tls_va, tls_sz), (0, 0))
        self.assertEqual((lcfg_va, lcfg_sz), (0, 0))
        self.assertEqual((iat_va, iat_sz), (0x4150, 16))

        # RehearsalInfo inside .reh (raw offset 0xA00, +0x80)
        reh_raw = info["reh_raw"]
        magic, o_imp_va, o_imp_sz, o_iat_va, o_iat_sz, o_entry, o_img, reh_va = struct.unpack_from(
            "<IIIIIIII", out, reh_raw + 0x80
        )
        self.assertEqual(magic, 0x52454831)
        self.assertEqual((o_imp_va, o_imp_sz), (0x2040, 0x28))
        self.assertEqual((o_iat_va, o_iat_sz), (0x2000, 0x20))
        self.assertEqual(o_entry, 0x1000)
        self.assertEqual(o_img, 0x4000)
        self.assertEqual(reh_va, 0x4000)

        # Import strings present
        self.assertIn(b"rehearsal.dll\x00", out[reh_raw:reh_raw + 0x200])
        self.assertIn(b"rehearsal_main\x00", out[reh_raw:reh_raw + 0x200])

    def test_rejects_non_pe(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "bad.exe"
            dst = Path(tmp) / "out.exe"
            src.write_bytes(b"NOTAPE" * 32)
            with self.assertRaises(ValueError):
                rehearsal_exe.rewrite(src, dst)


class RehearsalTableTest(unittest.TestCase):
    def test_builds_functions_calls_and_fields(self):
        br = {
            "sha256": "a" * 64,
            "side": "client",
            "steam_build": 27410447,
            "verified": True,
            "symbols": {
                "ui/PlayState": "0x1000",
                "world/IterNext": "0x2000",
                "world/PlayerSys": "0x3000",
                "world/PlayerSys.NextCall": "0x3050",
            },
            "constants": {"chat/cmd.tail": "0x321", "chat/cmd.send_chat": 17},
            "features": {
                "ui.play": True,
                "disabled.feat": False,
            },
        }
        gf = {
            "entries": [
                {
                    "id": "ui.playStateUi",
                    "displayName": "Play State UI",
                    "side": "client",
                    "thread": "clientMain",
                    "symbol": "ui/PlayState",
                    "stability": "service",
                    "modes": ["before", "after"],
                    "capability": "ui.play",
                },
                {
                    "id": "world.iterNext",
                    "displayName": "Iter Next",
                    "side": "both",
                    "thread": "any",
                    "symbol": "world/IterNext",
                    "stability": "advanced",
                    "modes": ["call"],
                },
                {
                    "id": "world.playerSystem",
                    "displayName": "Player System",
                    "side": "both",
                    "thread": "serverTick",
                    "symbol": "world/PlayerSys",
                    "stability": "internal",
                    "modes": ["before"],
                    "calls": [
                        {
                            "name": "nextRow",
                            "displayName": "Player System: Next Row",
                            "callee": "world.iterNext",
                            "symbol": "world/PlayerSys.NextCall",
                        }
                    ],
                },
                {
                    "id": "server.onlyFn",
                    "displayName": "Server Only",
                    "side": "server",
                    "thread": "serverTick",
                    "symbol": "server/Only",
                    "stability": "internal",
                    "modes": ["before"],
                },
                {
                    "id": "ui.offFn",
                    "displayName": "Off",
                    "side": "client",
                    "thread": "clientMain",
                    "symbol": "ui/PlayState",
                    "stability": "internal",
                    "modes": ["before"],
                    "capability": "disabled.feat",
                },
            ]
        }
        reg_player = {
            "registry": "playerState",
            "kind": "instance",
            "fields": [
                {"name": "attributes", "fields": [{"name": "stamina"}, {"name": "mana"}]},
                {"name": "outsideCountdown"},
            ],
        }
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            (t / "br.json").write_text(json.dumps(br))
            (t / "gf.json").write_text(json.dumps(gf))
            reg_dir = t / "registry"
            reg_dir.mkdir()
            (reg_dir / "playerState.json").write_text(json.dumps(reg_player))
            table = rehearsal_table.build_table(t / "br.json", t / "gf.json", reg_dir)

        self.assertEqual(table["sha256"], "a" * 64)
        self.assertEqual(table["symbols"]["ui/PlayState"], 0x1000)
        self.assertEqual(table["constants"], {"chat/cmd.tail": 801, "chat/cmd.send_chat": 17})
        by_id = {f["id"]: f for f in table["functions"]}
        self.assertEqual(by_id["ui.playStateUi"]["rva"], 0x1000)
        self.assertEqual(by_id["ui.playStateUi"]["state"], 1)  # RESOLVED
        self.assertEqual(by_id["ui.playStateUi"]["modes"], (1 << 2) | (1 << 3))
        self.assertEqual(by_id["server.onlyFn"]["side"], 1)  # SERVER
        self.assertEqual(by_id["ui.offFn"]["state"], 4)  # UNAVAILABLE (capability false)
        self.assertEqual(len(table["calls"]), 1)
        c = table["calls"][0]
        self.assertEqual(c["name"], "world.playerSystem#nextRow")
        self.assertEqual(c["rva"], 0x3050)
        self.assertEqual(c["callee"], "world.iterNext")
        self.assertIn("playerState[*].attributes.stamina", table["inPlaceFields"])
        self.assertIn("playerState[*].outsideCountdown", table["inPlaceFields"])


class RehearsalCheckTest(unittest.TestCase):
    def _sample_run(self, places_by_route=None, unaccounted=0, status="started"):
        places = []
        for route, cnt in (places_by_route or {"function": 2, "named call": 1}).items():
            for i in range(cnt):
                places.append({"route": route, "offset": f"+0x{1000 + i:x}"})
        return {
            "mode": "all",
            "exitCode": 0,
            "crashes": [],
            "textDiff": {
                "changedRuns": 3,
                "changedBytes": 20,
                "unaccountedRuns": [{"rva": "0x5000", "bytes": 5}] if unaccounted else [],
            },
            "report": {
                "mods": [
                    {
                        "id": "sample-mod",
                        "version": "1.0.0",
                        "status": status,
                        "places": places,
                        "codeChanges": [{"offset": "+0x2000", "bytes": 2}],
                        "notFound": [],
                    }
                ]
            },
        }

    def test_selection_checks_each_pass(self):
        exp = {"all": {"mods": {"a": {}, "b": {}}}, "solo": {"a": {}, "b": {}},
               "hotReload": {"mods": {"a": {}, "b": {}}, "reloaded": ["a", "b"]}}
        rehearsal_check.select_mods(exp, ["b"])
        self.assertEqual(list(exp["all"]["mods"]), ["b"])
        self.assertEqual(list(exp["solo"]), ["b"])
        self.assertEqual(exp["hotReload"], {"mods": {"b": {}}, "reloaded": ["b"]})
        with self.assertRaises(ValueError):
            rehearsal_check.select_mods(exp, ["typo"])

    def test_versions_and_unrecognized_routes(self):
        run = self._sample_run()
        expected = rehearsal_check.make_expected(run, {}, None)["all"]
        run["report"]["mods"][0]["version"] = "2.0.0"
        self.assertFalse(rehearsal_check.compare_run(run, expected)[0])
        run = self._sample_run()
        run["report"]["mods"][0]["places"].append({"route": "unknown"})
        self.assertFalse(rehearsal_check.compare_run(run, expected)[0])

    def test_declarations_belong_to_each_started_mod(self):
        run = self._sample_run()
        expected = rehearsal_check.make_expected(run, {}, None)["all"]
        expected["fields"] = {"sample-mod": ["sample[*].value"]}
        self.assertFalse(rehearsal_check.compare_run(run, expected)[0])
        run["kilnInPlace"] = [{"owner": "greeneye:other", "ref": "sample[*].value", "rc": 0}]
        self.assertFalse(rehearsal_check.compare_run(run, expected)[0])
        run["kilnInPlace"][0]["owner"] = "greeneye:sample-mod"
        self.assertTrue(rehearsal_check.compare_run(run, expected)[0])
        run["kilnInPlace"][0]["rc"] = 1
        self.assertFalse(rehearsal_check.compare_run(run, expected)[0])

    def test_failed_start_cannot_become_the_expected_result(self):
        run = self._sample_run(status="failed")
        self.assertFalse(rehearsal_check.compare_run(run, rehearsal_check.make_expected(run, {}, None)["all"])[0])

    def test_export_drops_private_data(self):
        run = self._sample_run()
        run["modLogs"] = {"log": "private"}
        run["report"]["mods"][0]["notFound"] = [{"pattern": "private"}]
        run["textDiff"]["unaccountedRuns"] = [{"origHex": "private", "liveHex": "private", "bytes": 2}]
        out = rehearsal_check.summary(run)
        self.assertNotIn("private", json.dumps(out))
        self.assertEqual(out["mods"]["sample-mod"]["notFound"], 1)
        self.assertEqual(out["unaccountedBytes"], 2)

    def test_matching_expected_passes(self):
        expected = {
            "mods": {
                "sample-mod": {
                    "status": "started",
                    "routes": {"function": 2, "named call": 1},
                    "codeChanges": 1,
                }
            }
        }
        ok, lines = rehearsal_check.compare_run(self._sample_run(), expected)
        self.assertTrue(ok, "\n".join(lines))

    def test_route_diff_fails(self):
        expected = {
            "mods": {
                "sample-mod": {
                    "status": "started",
                    "routes": {"function": 3, "named call": 0},
                    "codeChanges": 1,
                }
            }
        }
        ok, lines = rehearsal_check.compare_run(self._sample_run(), expected)
        self.assertFalse(ok)
        self.assertTrue(any("sample-mod" in ln and "function" in ln for ln in lines))

    def test_unaccounted_text_change_fails(self):
        expected = {
            "mods": {
                "sample-mod": {
                    "status": "started",
                    "routes": {"function": 2, "named call": 1},
                    "codeChanges": 1,
                }
            }
        }
        ok, lines = rehearsal_check.compare_run(self._sample_run(unaccounted=1), expected)
        self.assertFalse(ok)
        self.assertTrue(any("unaccounted" in ln.lower() for ln in lines))

    def test_adapter_places_match_and_mismatch(self):
        run = self._sample_run()
        run["adapterPlaces"] = [{"function": "ui.dispatchCommand", "kind": "wrap", "links": 2, "rva": "+0x9999"}]
        expected_ok = {
            "adapter": [{"function": "ui.dispatchCommand", "kind": "wrap", "links": 2}],
            "mods": {
                "sample-mod": {
                    "status": "started",
                    "routes": {"function": 2, "named call": 1},
                    "codeChanges": 1,
                }
            },
        }
        ok, lines = rehearsal_check.compare_run(run, expected_ok)
        self.assertTrue(ok, "\n".join(lines))

        expected_bad = dict(expected_ok, adapter=[])
        ok2, lines2 = rehearsal_check.compare_run(run, expected_bad)
        self.assertFalse(ok2)
        self.assertTrue(any("adapter places" in ln for ln in lines2))


if __name__ == "__main__":
    unittest.main()
