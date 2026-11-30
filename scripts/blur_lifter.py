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


class Lifter(BaseLifter):
    def _lift_instruction(self, insn):
        if insn.mnemonic == 'call':
            target = insn.get_branch_target()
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
        if insn.mnemonic not in {'fcom', 'fcomp', 'fcompp',
                                 'fucom', 'fucomp', 'fucompp', 'ftst'}:
            return super()._lift_instruction(insn)
        state, seq = self._flag_state, self._flag_seq
        lines = super()._lift_instruction(insn)
        self._flag_state, self._flag_seq = state, seq
        return [line for line in lines
                if line != '_flag_a = (uint32_t)_fpu_cmp; _flag_b = 0;']
