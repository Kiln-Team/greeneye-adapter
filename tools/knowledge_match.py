# SPDX-License-Identifier: MIT
"""Which of Kiln's listed functions each audit row is about, by address (tools/knowledge.py).

Addresses come from the game's two exe files: Kiln's build record for that exe (symbol -> RVA), and for the functions that
are new for this mod the signatures of functions/portion*.json. A row's address is matched as a function start, as the call
made there (E8 rel32), and as the function it lies in (the exe's unwind table)."""
import bisect
import hashlib
import json
import re
import struct
from pathlib import Path

HEX = re.compile(r"0x[0-9A-Fa-f]+")


class Exe:
    def __init__(self, path):
        data = Path(path).read_bytes()
        self.sha = hashlib.sha256(data).hexdigest()
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        sections = struct.unpack_from("<H", data, pe + 6)[0]
        optional = struct.unpack_from("<H", data, pe + 20)[0]
        entry = pe + 24 + optional
        self.sections = {}
        for i in range(sections):
            name = data[entry + 40 * i:entry + 40 * i + 8].rstrip(b"\0").decode("ascii", "replace")
            vsize, va, rsize, raw = struct.unpack_from("<IIII", data, entry + 40 * i + 8)
            self.sections[name] = (va, data[raw:raw + min(vsize, rsize)])
        self.text_va, self.text = self.sections[".text"]
        pdata_va, pdata = self.sections.get(".pdata", (0, b""))
        entries = [struct.unpack_from("<III", pdata, o) for o in range(0, len(pdata) - 11, 12)]
        self.functions = sorted((b, e, u) for b, e, u in entries if b)
        self.begins = [f[0] for f in self.functions]

    def read(self, rva, n):
        for va, data in self.sections.values():
            if va <= rva < va + len(data):
                return data[rva - va:rva - va + n]
        return b""

    def function_of(self, rva):
        """Where the function around rva starts (a chained fragment leads to its first part); None: no function."""
        i = bisect.bisect_right(self.begins, rva) - 1
        if i < 0 or rva >= self.functions[i][1]:
            return None
        begin, _end, unwind = self.functions[i]
        for _ in range(32):
            head = self.read(unwind, 4)
            if len(head) < 4 or not (head[0] >> 3) & 4:
                break
            chained = unwind + 4 + ((head[2] + 1) & ~1) * 2
            entry = self.read(chained, 12)
            if len(entry) < 12:
                break
            begin, _end, unwind = struct.unpack("<III", entry)
        return begin

    def call_at(self, rva):
        """The target of a `call rel32` at rva; None: no call there."""
        code = self.read(rva, 5)
        if len(code) < 5 or code[0] != 0xE8:
            return None
        return rva + 5 + struct.unpack_from("<i", code, 1)[0]

    def find(self, pattern):
        """The single match of an AOB pattern in .text ('??' wildcards); None: none or several."""
        parts = pattern.split()
        rx = re.compile(b"".join(b"." if p.startswith("?") else re.escape(bytes([int(p, 16)])) for p in parts), re.S)
        hits = [m.start() for m, _ in zip(rx.finditer(self.text), range(2))]
        return self.text_va + hits[0] if len(hits) == 1 else None

    def call_through(self, pattern):
        """The target of the call a `via` pattern points at ('E8 {} ...'): {} is its rel32."""
        head, _, tail = pattern.partition("{}")
        lead = len(head.split())
        rva = self.find(head + " ?? ?? ?? ?? " + tail)
        return None if rva is None else self.call_at(rva + lead - 1)


class Lists:
    """Kiln's function lists, and where each function is in the client and the server exe."""

    def __init__(self, catalog, portions, builds, exes):
        entries = catalog["entries"]
        self.ids = {e["id"] for e in entries}
        for t in (t for e in entries for t in e.get("taps", [])):
            self.ids.add(t.get("id") or t.get("name"))
        self.by_symbol = {}
        for e in entries:
            self.by_symbol.setdefault(e.get("symbol"), []).append(e["id"])
        self.exes = exes
        self.at = {side: {} for side in exes}  # rva -> ids
        self.calls = {side: set() for side in exes}  # where the calls are that Kiln names (wrap_call)
        self.new = set()
        portion = [p for part in portions for p in part]
        for p in portion:
            if p["id"] not in self.ids:
                raise SystemExit(f"knowledge: {p['id']} of functions/portion*.json is not in Kiln's gameFunctions list")
            self.new.add(p["id"])
        for side, exe in exes.items():
            record = builds / side / f"{exe.sha}.json"
            if not record.is_file():
                raise SystemExit(f"knowledge: Kiln has no build record for the {side} exe ({record})")
            symbols = json.loads(record.read_text())["symbols"]
            symbols = {name: int(v, 16) if isinstance(v, str) else v for name, v in symbols.items()}
            for symbol, ids in self.by_symbol.items():
                if symbol in symbols:
                    self.at[side].setdefault(symbols[symbol], set()).update(ids)
            self.calls[side].update(symbols[c["symbol"]] for e in entries for c in e.get("calls", []) if c["symbol"] in symbols)
            for p in portion:
                sig, via = (p.get("sig") or {}).get(side), (p.get("via") or {}).get(side)
                rva = exe.find(sig) if sig else exe.call_through(via) if via else None
                if (sig or via) and rva is None:
                    raise SystemExit(f"knowledge: the {side} signature of {p['id']} does not give one place")
                if rva is not None:
                    self.at[side].setdefault(rva, set()).add(p["id"])

    def name(self, side, rva):
        return sorted(self.at[side].get(rva, ()))

    def match(self, row):
        """{'at': ids, 'calls': ids, 'in': ids} for the addresses of an audit row, both builds together, and 'named': whether
        the row gives calls and Kiln names each of them."""
        game = row.get("game") or {}
        texts = {"client": str(game.get("rva") or ""), "server": str(game.get("serverRva") or "")}
        found = {"at": set(), "calls": set(), "in": set()}
        named = []
        for field, text in list(texts.items()):
            for label, part in addresses(text, field):
                if label not in self.exes:
                    continue
                exe, rva = self.exes[label], part
                found["at"].update(self.name(label, rva))
                target = exe.call_at(rva)
                if target is not None:
                    found["calls"].update(self.name(label, target))
                    named.append(rva in self.calls[label])
                start = exe.function_of(rva)
                if start is not None and start != rva:
                    found["in"].update(self.name(label, start))
        return {**{k: sorted(v) for k, v in found.items()}, "named": bool(named) and all(named)}


def addresses(text, field):
    """(side, rva) for the addresses of an audit rva text: '0x..', 'client 0x.. / server 0x..', lists with notes. An
    address without a side's name belongs to the build of the field it is in; notes in parentheses are not addresses."""
    side = field
    for token in re.findall(r"\([^)]*\)|client|server|0x[0-9A-Fa-f]+", text):
        if token.startswith("("):
            continue
        if token in ("client", "server"):
            side = token
        else:
            yield side, int(token, 16)
