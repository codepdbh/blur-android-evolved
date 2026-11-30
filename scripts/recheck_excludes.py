#!/usr/bin/env python3
"""Re-test an exclusion list after lifter/JUNK-set changes.

  recheck_excludes.py <analysis.exe> <catalog.json> <exclude.json>

Lifts every excluded entry on its own and keeps it excluded only if it still
contains an impossible instruction (junk_excludes.JUNK) or a branch to an
undefined label. Rewrites <exclude.json> in place and prints what was released.
"""
import json, re, sys, os
sys.path.insert(0, os.path.dirname(__file__))
import run_lift  # noqa: F401  (sets up the pcrecomp import path)
from run_lift import analyze_pe, build_iat_map, rebuild
from blur_lifter import Lifter
from junk_excludes import JUNK, GOTO, LABEL, UNIMPL
import pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_32


def main(exe, catalog, excl):
    info = analyze_pe(exe)
    pe = pefile.PE(exe, fast_load=True)
    base, img = pe.OPTIONAL_HEADER.ImageBase, pe.get_memory_mapped_image()
    cat = json.load(open(catalog))
    fds = {f["address"]: f for f in cat["functions"]}
    md = Cs(CS_ARCH_X86, CS_MODE_32); md.detail = True
    L = Lifter(iat_map=build_iat_map(info), func_names={}, lifted=set(fds), precise_carry=True, hook_sites=set())
    keep, released = [], []
    for va in json.load(open(excl)):
        fd = fds.get(va)
        if fd is None:
            keep.append(va); continue
        try:
            code = L.lift_function(rebuild(md, img, base, fd))
        except Exception:  # noqa: BLE001
            keep.append(va); continue
        bad = set(GOTO.findall(code)) - set(LABEL.findall(code))
        bad |= {u for u in UNIMPL.findall(code) if u in JUNK}
        (keep if bad else released).append(va)
    json.dump(sorted(keep), open(excl, "w"))
    print(f"[*] kept {len(keep)} excluded, released {len(released)}")
    print(" ".join(f"{v:08X}" for v in released[:60]))


if __name__ == "__main__":
    main(*sys.argv[1:4])
