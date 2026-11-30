"""Blur lifter: pcrecomp lift32 plus project-local corrections.

1. x87 compare flags (from codepdbh/nfsmwpc-recompiled mw_lifter.py):
   FCOM/FUCOM/FTST update the x87 status word, not integer EFLAGS. Keep the
   integer lazy flags until TEST/SAHF explicitly transfers the status.

2. Guest setjmp (Blur-specific). Lua 5.1 (lua_pcall, coroutines) protects
   calls with MSVCR90 `_setjmp3` and unwinds with `longjmp`. A setjmp has to
   return twice *in the frame of the lifted function that called it*, so a
   call to the `_setjmp3` thunk is lifted in place as a host setjmp:

     record guest ebx/esi/edi/ebp/esp/fs:[0] under the guest jmp_buf address
     setjmp(host buffer) == 0  -> eax = 0 (the real first return)
     otherwise (guest longjmp) -> registers already restored by the runtime,
                                  eax = the longjmp value

   The `longjmp` import is answered by blur_guest_longjmp (runtime/common/
   blur_setjmp.c), which restores the recorded guest registers and calls the
   host longjmp. Lifted functions between the two frames hold no host
   resources, so skipping them is what the x86 longjmp did too.
"""
from lift32 import Lifter as BaseLifter

# `jmp dword [MSVCR90!_setjmp3]` thunk in the reference Blur.exe (3 callers).
SETJMP_THUNKS = {0x00D449CE}
# Crack loader + SecuROM-VM dispatcher and handlers (to the end of .8thSin).
VM_REGION_LO = 0x01FC9000

import os as _os
import re as _re
import struct as _struct

_ITAIL_RE = _re.compile(r'RECOMP_ITAIL\(0x([0-9A-F]{8})u\); RECOMP_RETURN\(\);')
_IMG = None


def _image():
    global _IMG
    if _IMG is None:
        import pefile
        path = _os.environ.get("BLUR_ANALYSIS_EXE",
                               _os.path.join(_os.path.dirname(__file__), "..", "work", "blur.analysis.exe"))
        pe = pefile.PE(path, fast_load=True)
        _IMG = (pe.OPTIONAL_HEADER.ImageBase, pe.get_memory_mapped_image())
    return _IMG


def _store_chunk(va):
    """(m, imm, back) if va holds `C7 05 m imm32; E9 rel32`, else None."""
    ib, img = _image()
    o = va - ib
    if not (0 <= o < len(img) - 15) or img[o] != 0xC7 or img[o + 1] != 0x05 or img[o + 10] != 0xE9:
        return None
    m, imm = _struct.unpack_from("<II", img, o + 2)
    rel = _struct.unpack_from("<i", img, o + 11)[0]
    return m, imm, va + 15 + rel


class Lifter(BaseLifter):
    def lift_function(self, func):
        # Intra-function `call $+N` (get-EIP and skip-data tricks of the
        # SecuROM-VM dispatcher added by the unwrapped image): the target is
        # an instruction of this very function, usually not a block start.
        self._insn_addrs = {i.address for b in func.blocks.values() for i in b.instructions}
        self._extra_labels = set()
        text = super().lift_function(func)
        text = self._inline_store_chunks(text)
        for t in sorted(self._extra_labels):
            if t in self._labels:
                continue
            marker = f"/* 0x{t:08X}:"
            lines = text.split("\n")
            for k, line in enumerate(lines):
                if marker in line:
                    lines.insert(k, f"L_{t:08X}:")
                    break
            text = "\n".join(lines)
        return text

    def _inline_store_chunks(self, text):
        # SecuROM moved single `mov dword [m], imm32` instructions of game
        # functions into .text padding as chunks `mov dword [m], imm32; jmp
        # back`, reached by a jmp/jcc from the function. The catalog sees the
        # jump as a tail call to an address that is no function. When `back`
        # is an instruction of this function, the chunk is inlined:
        #   MEM32(m) = imm; goto L_back;      (mov does not touch flags)
        def repl(mo):
            t = int(mo.group(1), 16)
            chunk = _store_chunk(t)
            if chunk is None:
                return mo.group(0)
            m, imm, back = chunk
            if back not in self._insn_addrs:
                return mo.group(0)
            self._extra_labels.add(back)
            return (f"MEM32(0x{m:08X}u) = 0x{imm:08X}u; goto L_{back:08X}; "
                    f"/* store chunk 0x{t:08X} inlined */")
        return _ITAIL_RE.sub(repl, text)

    def _lift_instruction(self, insn):
        if insn.mnemonic == 'call':
            target = insn.get_branch_target()
            nxt = insn.address + insn.size
            if target is not None and nxt <= target <= nxt + 16 and target in getattr(self, '_insn_addrs', ()):
                self._flag_state = None
                cmt = f"/* 0x{insn.address:08X}: {insn.mnemonic} {insn.op_str} (intra-function) */"
                if target == nxt:
                    return [f"PUSH32(esp, 0x{nxt:08X}u); {cmt}"]
                self._extra_labels.add(target)
                return [f"PUSH32(esp, 0x{nxt:08X}u); goto L_{target:08X}; {cmt}"]
            if target in SETJMP_THUNKS:
                self._flag_state = None
                return [
                    f"/* call _setjmp3 (guest setjmp, lifted in place) @0x{insn.address:08X} */",
                    "{ extern void *blur_setjmp_prepare(uint32_t guest_jb, uint32_t guest_esp);",
                    "  extern uint32_t blur_setjmp_value(void);",
                    "  RECOMP_FLAGS_OUT(); RECOMP_REGS_OUT();",
                    "  void *_hjb = blur_setjmp_prepare(MEM32(esp), esp);",
                    "  if (RECOMP_HOST_SETJMP(_hjb) == 0) { RECOMP_REGS_IN(); eax = 0; }",
                    "  else { RECOMP_REGS_IN(); eax = blur_setjmp_value(); }",
                    "  RECOMP_FLAGS_IN(); }",
                ]
        m = insn.mnemonic
        ops = insn.operands or []
        cmt = f"/* 0x{insn.address:08X}: {insn.mnemonic} {insn.op_str} */"
        if m.startswith('lock '):
            m = m[5:]
        if m in ('fcomi', 'fucomi', 'fcompi', 'fucompi', 'fcomip', 'fucomip'):
            # x87 compare straight into ZF/PF/CF (P6+). Capstone spells the
            # popping forms fcompi/fucompi, which lift32 (expecting fcomip)
            # never matched: 1,182 sites in Blur. Unordered sets all three.
            src = self._fmt_fpu_src(ops) if ops else "_st[1]"
            pop = " fp_pop();" if m in ('fcompi', 'fucompi', 'fcomip', 'fucomip') else ""
            self._flag_state = None
            self._flag_seq += 1
            return [f"{{ int _c = FPU_CMP(_st[0], {src}); _fpu_cmp = _c; "
                    f"_flag_a = _c == 2 ? 0x45u : _c < 0 ? 0x01u : _c == 0 ? 0x40u : 0u; "
                    f"_flag_b = 0; _cf = _flag_a & 1u; _flag_k = FK_EFLAGS;{pop} }} {cmt}"]
        if m == 'xadd' and len(ops) == 2:
            # dst <- dst + src, src <- old dst; flags as ADD. (Atomicity: the
            # lifted machine runs one guest thread at a time.)
            from lift32 import op_bits
            d, s = self._fmt_read(ops[0]), self._fmt_read(ops[1])
            cap = self._flag_capture("_d", "_s", op_bits(ops[0]))
            self._flag_state = ('add', "_flag_a, _flag_b")
            return [f"{{ uint32_t _d = {d}, _s = {s}; {cap} "
                    f"_cf = (uint32_t)((uint32_t)(_flag_a + _flag_b) < (uint32_t)_flag_a); "
                    f"{self._fmt_write(ops[1], '_d')}; {self._fmt_write(ops[0], '_d + _s')}; }} {cmt}"]
        if m == 'cmpxchg' and len(ops) == 2 and ops[0].size == 4:
            # Compare EAX with dst: equal -> dst <- src, else EAX <- dst. Flags as CMP eax, dst.
            d, s = self._fmt_read(ops[0]), self._fmt_read(ops[1])
            cap = self._flag_capture("eax", "_d", 32)
            self._flag_state = ('cmp', "_flag_a, _flag_b")
            return [f"{{ uint32_t _d = {d}; {cap} _cf = (uint32_t)(_flag_a < _flag_b); "
                    f"if (eax == _d) {{ {self._fmt_write(ops[0], s)}; }} else {{ eax = _d; }} }} {cmt}"]
        if m == 'cmpxchg8b' and ops:
            # EDX:EAX == m64 ? (ZF=1, m64 = ECX:EBX) : (ZF=0, EDX:EAX = m64).
            # Only ZF changes; CF is carried over. (One guest thread at a time
            # runs lifted code, as for xadd/cmpxchg.)
            a = self._fmt_mem_addr(ops[0].mem)
            self._flag_state = None
            return [f"{{ uint32_t _p = {a}; uint32_t _lo = MEM32(_p), _hi = MEM32(_p + 4u); "
                    f"uint32_t _keep_cf = recomp_cond(_flag_k, _flag_a, _flag_b, CC_B) ? 1u : 0u; "
                    f"if (_lo == eax && _hi == edx) {{ MEM32(_p) = ebx; MEM32(_p + 4u) = ecx; _flag_a = 0x40u | _keep_cf; }} "
                    f"else {{ eax = _lo; edx = _hi; _flag_a = _keep_cf; }} "
                    f"_flag_b = 0; _cf = _keep_cf; _flag_k = FK_EFLAGS; }} {cmt}"]
        if m == 'pause':
            return [f"/* pause */ {cmt}"]
        if m.startswith('fcmov') and ops:
            # FCMOVcc st(0), st(i): conditions read CF/ZF/PF from the lazy flags.
            cond = {'fcmovb': 'CC_B', 'fcmovnb': 'CC_AE', 'fcmove': 'CC_E', 'fcmovne': 'CC_NE',
                    'fcmovbe': 'CC_BE', 'fcmovnbe': 'CC_A', 'fcmovu': 'CC_P', 'fcmovnu': 'CC_NP'}.get(m)
            if cond:
                src = self._fmt_fpu_src(ops)
                return [f"if (recomp_cond(_flag_k, _flag_a, _flag_b, {cond})) _st[0] = {src}; {cmt}"]
        if m in ('repz ret', 'rep ret'):
            # AMD's two-byte return: the prefix has no effect.
            insn.mnemonic = 'ret'
            return super()._lift_instruction(insn)
        if m == 'ret' and insn.address >= VM_REGION_LO:
            # SecuROM-VM handlers leave the VM with `popfd; popal; ret`, the
            # ret jumping to an address the VM pushed (e.g. the API a
            # virtualized call targets, its return address underneath). A
            # lifted call always pushes RECOMP_RETADDR, so any other value on
            # top of the stack is such a jump: pop it, release the immediate,
            # and dispatch to it; it then returns to our caller as the x86 did.
            n = 4 + (ops[0].imm if ops else 0)
            self._flag_state = None
            return [f"{{ uint32_t _rt = MEM32(esp); if (_rt != RECOMP_RETADDR) {{ esp += {n}u; "
                    f"RECOMP_ITAIL(_rt); RECOMP_RETURN(); }} }} /* ret-as-jump check */"] \
                + super()._lift_instruction(insn)
        if insn.mnemonic in ('bsf', 'bsr') and insn.operands and len(insn.operands) == 2 \
                and insn.operands[0].size == 4:
            # Bit scans (absent from lift32). ZF=1 and the destination is left
            # unchanged when the source is zero (what every x86 we target does);
            # otherwise ZF=0 and the destination is the lowest/highest set bit.
            ops = insn.operands
            src = self._fmt_read(ops[1])
            if insn.mnemonic == 'bsf':
                scan = "uint32_t _i = 0; while (!((_s >> _i) & 1u)) _i++;"
            else:
                scan = "uint32_t _i = 31; while (!(_s >> _i)) _i--;"
            self._flag_state = None
            return [f"{{ uint32_t _s = {src}; if (_s) {{ {scan} {self._fmt_write(ops[0], '_i')}; _flag_a = 0u; }} "
                    f"else {{ _flag_a = 0x40u; }} _flag_b = 0; _cf = 0; _flag_k = FK_EFLAGS; }} "
                    f"/* 0x{insn.address:08X}: {insn.mnemonic} {insn.op_str} */"]
        if insn.mnemonic not in {'fcom', 'fcomp', 'fcompp',
                                 'fucom', 'fucomp', 'fucompp', 'ftst'}:
            return super()._lift_instruction(insn)
        state, seq = self._flag_state, self._flag_seq
        lines = super()._lift_instruction(insn)
        self._flag_state, self._flag_seq = state, seq
        return [line for line in lines
                if line != '_flag_a = (uint32_t)_fpu_cmp; _flag_b = 0;']
