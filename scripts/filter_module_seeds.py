#!/usr/bin/env python3
"""Keep only the relocated-pointer seeds of a module that can be code entries.

  filter_module_seeds.py <analysis.dll> <seeds.json> <out.json> [<data.json> [<code start VA> <code end VA>]]

<code start VA>..<code end VA>: the code inside .text, between the merged
read-only data before it and after it (D3DCompiler_42: 0x2560180..0x26ce8d8:
IAT, constants, strings before; SEH scope tables and EH data after). A code
pointer stored outside that range is a vtable, initializer-table or scope-table
entry, kept even when it is its table's only entry.

prepare_module.py seeds every relocated pointer that lands in code. In a DLL
made of large switch-heavy functions (D3DCompiler_42.dll, the HLSL compiler)
most of them are entries of `jmp dword ptr [reg*4 + table]` tables: case
labels inside a function, not function starts. Seeded as functions, each one
re-decodes the rest of its enclosing function and the catalog ran out of
memory. The lifter finds those tables itself when it decodes the function
that owns them, so their entries are removed here. The DLL also merges its
import table, strings and constants into .text: pointers to strings, to the
IAT, and pointers used only as memory operands (fld [x], mov eax, [x]) are
data and are removed too. Kept: pointers pushed or moved as immediates
(callbacks), stored in tables (vtables) or outside .text, and the exports.
Both files are derived from the player's DLL: keep them under work/.
"""
import json, struct, sys, pefile


def main(dll, seeds_path, out_path, data_path=None, code_from=None, code_to=None):
    pe = pefile.PE(dll)
    base = pe.OPTIONAL_HEADER.ImageBase
    image = pe.get_memory_mapped_image()
    relocated = set()
    for block in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", []):
        for entry in block.entries:
            if entry.type == 3:
                relocated.add(entry.rva)
    code = [s for s in pe.sections if s.Characteristics & 0x20000000]

    def in_code(va):
        return any(base + s.VirtualAddress <= va < base + s.VirtualAddress + s.Misc_VirtualSize for s in code)

    # jmp dword ptr [index*4 + disp32]: FF /4 with mod=00 r/m=100 (SIB), SIB scale=4, base=101 (disp32).
    tables = set()
    for s in code:
        start, size = s.VirtualAddress, s.Misc_VirtualSize
        blob = image[start:start + size]
        at = blob.find(b"\xff\x24")
        while at >= 0:
            sib = blob[at + 2] if at + 2 < len(blob) else 0
            if sib >> 6 == 2 and sib & 7 == 5 and at + 7 <= len(blob):
                table = struct.unpack_from("<I", blob, at + 3)[0]
                if table - base in relocated or (start + at + 3) in relocated:
                    tables.add(table)
            at = blob.find(b"\xff\x24", at + 1)
    entries = set()
    for table in tables:
        rva = table - base
        while rva in relocated:
            target = struct.unpack_from("<I", image, rva)[0]
            if not in_code(target):
                break
            entries.add(target)
            rva += 4
    import collections, re
    refs = collections.defaultdict(list)
    for rva in relocated:
        refs[struct.unpack_from("<I", image, rva)[0]].append(rva)
    text = code[0]
    iat = pe.OPTIONAL_HEADER.DATA_DIRECTORY[12]

    def is_string(rva):
        return bool(re.match(rb"[\x09\x0a\x0d\x20-\x7e]{3,}\x00", image[rva:rva + 256]) or
                    re.match(rb"(?:[\x09\x0a\x20-\x7e]\x00){3,}\x00\x00", image[rva:rva + 512]))

    def operand_only(site):   # a memory operand displacement, not an immediate or a table entry
        if not text.VirtualAddress <= site < text.VirtualAddress + text.Misc_VirtualSize:
            return False
        if code_from and not code_from - base <= site < code_to - base:   # stored in merged read-only data: a function pointer
            return False
        if image[site - 1] == 0x68 or 0xB8 <= image[site - 1] <= 0xBF or image[site - 2] in (0xC7, 0x8D):
            return False
        return site - 4 not in relocated and site + 4 not in relocated

    def data(va):
        rva = va - base
        if iat.Size and iat.VirtualAddress <= rva < iat.VirtualAddress + iat.Size:
            return True
        return va in entries or is_string(rva) or all(operand_only(site) for site in refs[va])

    seeds = json.load(open(seeds_path))
    kept = [e for e in seeds if not (e.get("note", "").startswith("relocated") and data(e["address"]))]
    json.dump(kept, open(out_path, "w"), indent=1)
    if data_path:   # the data addresses, for run_lift.py catalog --data
        json.dump(sorted(e["address"] for e in seeds if e.get("note", "").startswith("relocated") and data(e["address"])
                         and e["address"] not in entries), open(data_path, "w"))
    print(f"[*] {len(tables)} jump tables, {len(entries)} case targets; seeds {len(seeds)} -> {len(kept)}")


if __name__ == "__main__":
    if len(sys.argv) not in (4, 5, 7):
        sys.exit(__doc__)
    args = sys.argv[1:]
    main(*args[:4], *(int(a, 0) for a in args[4:6]))
