"""Blur-specific view of the analysis image for pcrecomp tools.

Code lives in .text and in the SecuROM section .8thSin (moved game functions).
pcrecomp's analyze_pe keeps only the executable run holding the entry point,
so the range is widened to .text..end of .8thSin. Heuristic byte scans
(call targets, prologues) stay inside .text: .8thSin also holds megabytes of
wrapper code that the game never runs, and it is reached only by descent from
.text and by the slot-table seeds that analyze_binary.py writes.
"""
import os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
PCRECOMP = os.environ.get("PCRECOMP", os.path.normpath(os.path.join(HERE, "..", "work", "pcrecomp")))
for sub in ("pe", "disasm", "lift"):
    p = os.path.join(PCRECOMP, "tools", sub)
    if p not in sys.path:
        sys.path.insert(0, p)
from pe_analyze import analyze_pe as _analyze_pe  # noqa: E402

TEXT = None


def analyze_pe(path):
    global TEXT
    info = _analyze_pe(path)
    text = next(s for s in info.sections if s.name == ".text")
    wrap = next((s for s in info.sections if s.name == ".8thSin"), None)
    TEXT = (info.image_base + text.virtual_address, info.image_base + text.virtual_address + text.virtual_size)
    info.code_start = TEXT[0]
    if wrap is not None:
        info.code_end = info.image_base + wrap.virtual_address + wrap.virtual_size
    return info


def limit_scans_to_text(dis):
    """Restrict byte-pattern discovery to .text (descent still follows .8thSin)."""
    import disasm32
    orig_bt = dis.find_branch_targets
    dis.find_branch_targets = lambda s, e, *a, **k: orig_bt(TEXT[0], TEXT[1], *a, **k)
    orig_pro = disasm32.prologue_starts
    def pro(data, code_start):
        n = TEXT[1] - code_start
        return orig_pro(data[:max(0, n)], code_start)
    disasm32.prologue_starts = pro
