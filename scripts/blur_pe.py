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


def compact_instructions():
    """Catalog-only memory diet: Blur decodes millions of instructions and the
    stock dataclass (per-object __dict__, a bytes copy each) paged a 23 GB host.
    A slotted subclass keeps every field the catalog reads (op_str is used by
    the switch-table scans) and drops the raw bytes, which only the lifter's
    own re-decode needs. Mnemonics are interned."""
    import sys as _sys
    import disasm32
    base = disasm32.Instruction

    fields = ("address", "size", "mnemonic", "op_str", "bytes", "operands")

    # Capstone operands pin a whole cs_detail each (~1.5 KB per instruction);
    # the catalog reads only these fields (get_branch_target, get_mem_operand,
    # immediate harvest), so copy them out.
    class _Mem:
        __slots__ = ("base", "index", "scale", "disp", "segment")

    class _Op:
        __slots__ = ("type", "imm", "reg", "mem", "size")

    from capstone.x86 import X86_OP_IMM, X86_OP_MEM, X86_OP_REG

    def _light(op):
        o = _Op()
        o.type = op.type
        o.size = op.size
        o.imm = op.imm if op.type == X86_OP_IMM else 0
        o.reg = op.reg if op.type == X86_OP_REG else 0
        if op.type == X86_OP_MEM:
            m = _Mem()
            m.base, m.index, m.scale, m.disp, m.segment = op.mem.base, op.mem.index, op.mem.scale, op.mem.disp, op.mem.segment
            o.mem = m
        else:
            o.mem = None
        return o

    def __init__(self, address, size, mnemonic, op_str, bytes=b"", operands=None):
        self.address = address
        self.size = size
        self.mnemonic = _sys.intern(mnemonic)
        self.bytes = b""
        # Only control transfers and immediates are read by the catalog
        # (branch targets, switch tables, code-address immediates).
        keep = mnemonic[0] == "j" or mnemonic.startswith(("call", "loop")) or             (operands is not None and any(op.type == X86_OP_IMM for op in operands))
        if keep:
            self.op_str = op_str
            self.operands = [_light(op) for op in operands] if operands else operands
        else:
            self.op_str = ""
            self.operands = ()

    ns = {k: v for k, v in vars(base).items()
          if k not in ("__dict__", "__weakref__", "__init__", "__dataclass_fields__",
                       "__dataclass_params__", "__match_args__", "__annotations__", "__eq__", "__hash__")
          and k not in fields}
    ns["__slots__"] = fields
    ns["__init__"] = __init__
    SlimInstruction = type("Instruction", (object,), ns)
    disasm32.Instruction = SlimInstruction


def memory_guard(limit_gb=None, period=10):
    """Abort the process before it pages the user's machine (Windows only).
    BLUR_MEM_LIMIT_GB (default 6) caps the private working set."""
    import ctypes, threading, time
    if os.name != "nt":
        return
    limit = float(limit_gb or os.environ.get("BLUR_MEM_LIMIT_GB", "6")) * (1 << 30)

    class PMC(ctypes.Structure):
        _fields_ = [("cb", ctypes.c_ulong), ("PageFaultCount", ctypes.c_ulong),
                    ("PeakWorkingSetSize", ctypes.c_size_t), ("WorkingSetSize", ctypes.c_size_t),
                    ("QuotaPeakPagedPoolUsage", ctypes.c_size_t), ("QuotaPagedPoolUsage", ctypes.c_size_t),
                    ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t), ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                    ("PagefileUsage", ctypes.c_size_t), ("PeakPagefileUsage", ctypes.c_size_t)]

    def watch():
        k32 = ctypes.windll.kernel32
        psapi = ctypes.windll.psapi
        h = k32.GetCurrentProcess()
        while True:
            pmc = PMC(); pmc.cb = ctypes.sizeof(PMC)
            psapi.GetProcessMemoryInfo(h, ctypes.byref(pmc), pmc.cb)
            if pmc.PagefileUsage > limit:
                print(f"[!] memory guard: {pmc.PagefileUsage / (1 << 30):.1f} GB committed > limit; aborting", flush=True)
                os._exit(9)
            time.sleep(period)

    threading.Thread(target=watch, daemon=True).start()


def guard_postprocessing():
    """A failure in a catalog clean-up pass must not throw away hours of
    discovery: log it loudly (with traceback) and keep the pass's input."""
    import traceback
    import disasm32

    def wrap(name, fallback):
        orig = getattr(disasm32, name)

        def safe(*a, **k):
            try:
                return orig(*a, **k)
            except Exception:
                print(f"[!] CATALOG PASS FAILED: {name} -- result kept without it", flush=True)
                traceback.print_exc()
                return fallback(*a, **k)
        setattr(disasm32, name, safe)

    wrap("drop_mid_instruction_entries", lambda *a, **k: set())
    wrap("interior_starts", lambda *a, **k: set())
    wrap("eh_entries", lambda *a, **k: set())
    wrap("clamp_extents", lambda *a, **k: 0)
    wrap("close_dispatch_targets", lambda *a, **k: 0)
