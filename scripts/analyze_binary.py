#!/usr/bin/env python3
"""Inspect the owner's Blur.exe and write a deobfuscated ANALYSIS copy.

  analyze_binary.py <Blur.exe> [workdir]

Writes (all derived from the game binary, never committed):
  <workdir>/blur.analysis.exe   lifting input
  <workdir>/binary.json         headers, sections, imports, patch summary
  <workdir>/wrapper_seeds.json  code reached only through the SecuROM slot table

The supplied Blur.exe (SHA-256 6832d823...4594) is a post-unwrap memory image
of the retail SecuROM 7.42 executable: .text/.rdata/.data are plaintext, the
original IAT at 0xE53000 is named by the import directory, and a 14 MB
executable section `.8thSin` holds the wrapper plus game functions that the
protection moved out of .text. Three mechanical transformations make it
liftable; every one is a byte-for-byte equivalent control transfer:

 1. Entry point -> the MSVC9 mainCRTStartup at 0xD44515 (call
    __security_init_cookie; jmp __tmainCRTStartup). The wrapper entry stub is
    never executed by the port.

 2. `push A; push B; ret` (11 bytes, followed by 4..16 junk bytes and then A)
    is an obfuscated `call B` returning to A. It becomes `call B; jmp A; nop`.
    The return address the callee sees is the jmp, which then reaches A: the
    same observable control flow.

 3. `jmp dword [slot]` stubs whose slot lies in the wrapper's pointer table
    (0x1EF5BEC..0x1EF9A34) become `jmp rel32` to the slot's value, so the
    catalog follows moved functions by direct descent.

The original file is only read.
"""
import hashlib, json, re, struct, sys
from pathlib import Path
import pefile

OEP = 0x00D44515
SLOT_LO, SLOT_HI = 0x01EF5BEC, 0x01EF9A34


def main(src, workdir="work"):
    src = Path(src).resolve()
    out = Path(workdir)
    out.mkdir(parents=True, exist_ok=True)
    raw = src.read_bytes()
    pe = pefile.PE(data=raw)
    if pe.FILE_HEADER.Machine != 0x14C or pe.OPTIONAL_HEADER.Magic != 0x10B:
        raise SystemExit("Blur.exe must be an x86 PE32 executable")
    ib = pe.OPTIONAL_HEADER.ImageBase
    data = bytearray(raw)
    secs = {s.Name.rstrip(b"\0").decode(errors="replace"): s for s in pe.sections}
    text, wrap = secs[".text"], secs.get(".8thSin")
    if wrap is None:
        raise SystemExit("No .8thSin section: this is not the reference image this script handles")

    def sec_of(va):
        for n, s in secs.items():
            if ib + s.VirtualAddress <= va < ib + s.VirtualAddress + max(s.Misc_VirtualSize, s.SizeOfRawData):
                return n
        return None

    def foff(va):
        return pe.get_offset_from_rva(va - ib)

    img = pe.get_memory_mapped_image()
    # Sanity: the OEP really is `call ...; jmp __tmainCRTStartup`.
    o = OEP - ib
    if img[o] != 0xE8 or img[o + 5] != 0xE9:
        raise SystemExit(f"Unexpected bytes at OEP {OEP:#x}")

    # 2. push A; push B; ret
    pushret = []
    for s in (text, wrap):
        sdata = s.get_data()
        base = ib + s.VirtualAddress
        for m in re.finditer(rb"\x68(....)\x68(....)\xc3", sdata, re.S):
            site = base + m.start()
            a = struct.unpack("<I", m.group(1))[0]
            b = struct.unpack("<I", m.group(2))[0]
            if not (site + 11 < a <= site + 11 + 32):
                continue
            if sec_of(b) not in (".text", ".8thSin"):
                continue
            fo = foff(site)
            data[fo] = 0xE8
            struct.pack_into("<i", data, fo + 1, b - (site + 5))
            data[fo + 5] = 0xE9
            struct.pack_into("<i", data, fo + 6, a - (site + 10))
            data[fo + 10] = 0x90
            pushret.append([site, a, b])

    # 3. jmp [slot] stubs in .text
    stubs, wrapper_seeds = [], set()
    tdata = text.get_data()
    tbase = ib + text.VirtualAddress
    for m in re.finditer(rb"\xff\x25(....)", tdata, re.S):
        slot = struct.unpack("<I", m.group(1))[0]
        if not SLOT_LO <= slot < SLOT_HI:
            continue
        site = tbase + m.start()
        tgt = struct.unpack_from("<I", img, slot - ib)[0]
        if sec_of(tgt) not in (".text", ".8thSin"):
            continue
        fo = foff(site)
        data[fo] = 0xE9
        struct.pack_into("<i", data, fo + 1, tgt - (site + 5))
        data[fo + 5] = 0x90
        stubs.append([site, slot, tgt])
        wrapper_seeds.add(tgt)
    # Every code pointer in the slot table is a function entry too.
    for slot in range(SLOT_LO, SLOT_HI, 4):
        v = struct.unpack_from("<I", img, slot - ib)[0]
        if sec_of(v) in (".text", ".8thSin"):
            wrapper_seeds.add(v)

    # 4. push A; jmp B   and   push A; jmp [M]  (after step 3, on the rewritten
    #    bytes): the same obfuscated call with the callee reached by a jump.
    #    A lies 4..16 junk bytes after the sequence. Rewritten in place as
    #    call B; jmp A  (5+5 bytes)  and  call [M]; jmp A  (6+5 bytes).
    pushjmp, pushjmpi = [], []
    for s in (text, wrap):
        lo = s.PointerToRawData
        hi = lo + s.SizeOfRawData
        base = ib + s.VirtualAddress
        seg = bytes(data[lo:hi])
        for m in re.finditer(rb"\x68(....)\xe9(....)", seg, re.S):
            site = base + m.start()
            a = struct.unpack("<I", m.group(1))[0]
            b = site + 10 + struct.unpack("<i", m.group(2))[0]
            if not (site + 10 < a <= site + 10 + 40) or sec_of(b) not in (".text", ".8thSin"):
                continue
            fo = lo + m.start()
            data[fo] = 0xE8
            struct.pack_into("<i", data, fo + 1, b - (site + 5))
            data[fo + 5] = 0xE9
            struct.pack_into("<i", data, fo + 6, a - (site + 10))
            pushjmp.append([site, a, b])
        seg = bytes(data[lo:hi])
        for m in re.finditer(rb"\x68(....)\xff\x25(....)", seg, re.S):
            site = base + m.start()
            a = struct.unpack("<I", m.group(1))[0]
            if not (site + 11 < a <= site + 11 + 40):
                continue
            fo = lo + m.start()
            mem = m.group(2)
            data[fo:fo + 6] = b"\xff\x15" + mem
            data[fo + 6] = 0xE9
            struct.pack_into("<i", data, fo + 7, a - (site + 11))
            pushjmpi.append([site, a, struct.unpack("<I", mem)[0]])
        # push A; push dword [M]; ret  ->  call [M]; jmp A; nop   (12 bytes)
        seg = bytes(data[lo:hi])
        for m in re.finditer(rb"\x68(....)\xff\x35(....)\xc3", seg, re.S):
            site = base + m.start()
            a = struct.unpack("<I", m.group(1))[0]
            if not (site + 12 < a <= site + 12 + 40):
                continue
            fo = lo + m.start()
            mem = m.group(2)
            data[fo:fo + 6] = b"\xff\x15" + mem
            data[fo + 6] = 0xE9
            struct.pack_into("<i", data, fo + 7, a - (site + 11))
            data[fo + 11] = 0x90
            pushjmpi.append([site, a, struct.unpack("<I", mem)[0]])

    # 5. The SecuROM-VM dispatcher that the unwrapped image carries (entered
    #    from game code through `jmp [0x01C44A70]` stubs at 0x0134EE00/13)
    #    dispatches `jmp eax` to handlers listed, zero-terminated, at
    #    0x01FCA100 (raw handler VAs in the file; the loader re-encodes them at
    #    start, see runtime/common/blur_securom_vm.c). All are code seeds.
    VM_TABLE = 0x01FCA100
    t = VM_TABLE
    while True:
        v = struct.unpack_from("<I", img, t - ib)[0]
        if not v:
            break
        if sec_of(v) in (".text", ".8thSin"):
            wrapper_seeds.add(v)
        t += 4
    for v in (0x01FC9100, 0x01FC90B0, 0x01FC90BE, 0x01FC90C9, 0x01FC90D1):
        wrapper_seeds.add(v)

    # 1. entry point
    ep_off = pe.OPTIONAL_HEADER.get_file_offset() + 16  # AddressOfEntryPoint
    struct.pack_into("<I", data, ep_off, OEP - ib)

    analysis = out / "blur.analysis.exe"
    analysis.write_bytes(bytes(data))

    imports = {}
    for e in getattr(pe, "DIRECTORY_ENTRY_IMPORT", []):
        imports.setdefault(e.dll.decode(), []).extend(
            (i.name.decode() if i.name else f"#{i.ordinal}") for i in e.imports)
    versions = []
    for group in getattr(pe, "FileInfo", []) or []:
        for entry in group:
            for table in getattr(entry, "StringTable", []):
                versions.append({k.decode(errors="replace"): v.decode(errors="replace") for k, v in table.entries.items()})
    report = dict(
        source=str(src), sha256=hashlib.sha256(raw).hexdigest(), bytes=len(raw),
        image_base=ib, wrapper_entry=ib + pe.OPTIONAL_HEADER.AddressOfEntryPoint, oep=OEP,
        timestamp=pe.FILE_HEADER.TimeDateStamp, image_size=pe.OPTIONAL_HEADER.SizeOfImage,
        sections=[dict(name=n, va=ib + s.VirtualAddress, vsize=s.Misc_VirtualSize, raw=s.SizeOfRawData,
                       characteristics=s.Characteristics, entropy=round(s.get_entropy(), 3)) for n, s in secs.items()],
        imports={k: sorted(set(v)) for k, v in imports.items()},
        version_resources=versions,
        deobfuscation=dict(push_push_ret=len(pushret), slot_stubs=len(stubs), push_jmp=len(pushjmp), push_jmp_mem=len(pushjmpi), wrapper_seeds=len(wrapper_seeds)),
        analysis_sha256=hashlib.sha256(bytes(data)).hexdigest())
    (out / "binary.json").write_text(json.dumps(report, indent=1), encoding="utf-8")
    (out / "deobfuscation.json").write_text(json.dumps(dict(push_push_ret=pushret, slot_stubs=stubs, push_jmp=pushjmp, push_jmp_mem=pushjmpi)), encoding="utf-8")
    (out / "wrapper_seeds.json").write_text(json.dumps(
        [{"address": v, "note": "SecuROM slot table target"} for v in sorted(wrapper_seeds)], indent=0), encoding="utf-8")
    print(json.dumps({k: v for k, v in report.items() if k not in ("sections", "imports")}, indent=1))


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    main(*sys.argv[1:])
