#!/usr/bin/env python3
"""List catalog entries that decode data (strings, tables) as code.

  junk_excludes.py <gen_dir> <prefix> <out.json>

Scans a lifted output directory for functions that contain instructions no
user-mode Win32 program executes (privileged, I/O-port, BCD, far control
transfers, ...). Such a "function" is ASCII text or a table that a pointer-
shaped value led the catalog into; the lift driver turns each listed VA into
an EXCLUDED stub (run_lift.py --exclude) so it costs no code and fails loudly
if ever reached. 3DNow!, SSE3 and x87 forms the lifter lacks are NOT treated
as junk: those are real code paths (CPU dispatch) and stay visible.
"""
import json, os, re, sys

JUNK = {"insb", "insw", "insd", "outsb", "outsw", "outsd", "in", "out", "arpl", "bound",
        "aaa", "aas", "aad", "aam", "daa", "das", "iretd", "iret", "hlt", "sti", "cli",
        "into", "sldt", "str", "lsl", "lar", "salc", "int1", "lcall", "ljmp", "popaw",
        "pushaw", "lgdt", "lidt", "sgdt", "sidt", "lldt", "ltr", "verr", "verw", "les", "lds",
        "retf", "retfd", "icebp", "wait", "lock", "xlatb", "int"}

FUNC = re.compile(r"^void (\w*?)sub_([0-9A-F]{8})\(void\)")
GOTO = re.compile(r"goto (L_[0-9A-F]{8});")
LABEL = re.compile(r"^\s*(L_[0-9A-F]{8}):", re.M)
UNIMPL = re.compile(r'RECOMP_UNIMPL\(0x[0-9A-F]+u, "([a-z0-9]+)')


def main(gen, prefix, out):
    junk = {}
    for name in sorted(os.listdir(gen)):
        if not (name.startswith(prefix + "recomp_") and name.endswith(".c")) or "dispatch" in name or "imports" in name:
            continue
        current = None
        gotos, labels = set(), set()

        def close():
            # A branch into the middle of its own instruction (`loopne $+1`)
            # leaves a goto with no label: only data decodes that way.
            if current is not None and gotos - labels:
                junk.setdefault(current, "branch into an instruction")
        with open(os.path.join(gen, name), encoding="utf-8", errors="replace") as fh:
            for line in fh:
                m = FUNC.match(line)
                if m:
                    close()
                    current = int(m.group(2), 16)
                    gotos, labels = set(), set()
                    continue
                gotos.update(GOTO.findall(line))
                labels.update(LABEL.findall(line))
                u = UNIMPL.search(line)
                if u and current is not None and u.group(1) in JUNK:
                    junk.setdefault(current, u.group(1))
            close()
    json.dump(sorted(junk), open(out, "w"))
    print(f"[*] {len(junk)} entries decode data -> {out}")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(*sys.argv[1:])
