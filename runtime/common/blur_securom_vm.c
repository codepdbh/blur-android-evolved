/*
 * blur_securom_vm.c - the start-up work of the loader stub that the supplied
 * (unwrapped) Blur.exe runs before its real entry point, reproduced in C.
 *
 * The image carries a SecuROM-VM dispatcher (0x01FC9100) that some game
 * functions still enter through `jmp [0x01C44A70]` (14 callers, one during
 * the static initialisers). Its handler table at 0x01FCA100 is stored as raw
 * handler addresses and re-encoded by the loader at 0x01FC9000:
 *
 *   cl = low byte of (CPUID(1).eax & ~0x20)
 *   for each non-zero entry v:  v = rol(v - 0x01FC9100, cl)
 *   [0x01FCDCF8] = process id ^ 0x3EA19F42     (read back by 0x01FC90BE)
 *   [0x01FCDCE8] = (CPUID(1).eax & ~0x20) + 0x0038271E
 *
 * The dispatcher reverses the rotation with the same CPUID value, so the
 * encoding only has to be consistent with the CPUID the lifted code sees:
 * this file is compiled with the generated code and uses the same CPUID
 * macro (the host's real CPUID on Windows, the fixed guest CPU on Android).
 * The loader's other work, a named event "v7_<pid>" (CreateEventA) that only
 * SecuROM tooling looks for, is not reproduced.
 *
 * The port never executes the loader stub itself: it is entered through the
 * OEP, and this function runs once, before it.
 */
#define RECOMP_GENERATED_CODE
#include "recomp_types.h"

#define VM_TABLE   0x01FCA100u
#define VM_BASE    0x01FC9100u

static uint32_t rol32(uint32_t v, unsigned n) {
    n &= 31;
    return n ? (v << n) | (v >> (32 - n)) : v;
}

/*
 * Code the dispatcher writes into each of its 10 contexts (0x460 bytes each,
 * listed at 0x01FCDCC0) at offset 0x2C and then calls:
 *
 *   0F A2        cpuid
 *   83 E0 DF     and eax, 0xFFFFFFDF
 *   C3           ret
 *
 * Generated at run time, so the static lift cannot contain it. It is answered
 * natively here, only after checking that the context really holds these
 * bytes (anything else stays a loud "ICALL to unlifted" failure).
 */
#define VM_CTX_LIST 0x01FCDCC0u
#define VM_CTX_N    10u
#define VM_STUB_OFF 0x2Cu

static void vm_cpuid_stub(void) {
    RECOMP_REGS_LOCALS
    uint32_t _flag_a, _flag_b = 0, _cf = 0, _flag_k = FK_EFLAGS;
    CPUID(eax, ebx, ecx, edx);
    eax &= 0xFFFFFFDFu;
    /* AND: CF = OF = 0, ZF/SF/PF from the result. */
    _flag_a = (eax == 0 ? 0x40u : 0u) | ((eax >> 24) & 0x80u) |
              (recomp_parity8((uint8_t)eax) ? 0x04u : 0u);
    RECOMP_FLAGS_OUT();
    esp += 4;
    RECOMP_RETURN();
}

typedef void (*vm_fn)(void);

vm_fn blur_securom_vm_lookup(uint32_t va) {
    static const uint8_t stub[6] = {0x0F, 0xA2, 0x83, 0xE0, 0xDF, 0xC3};
    for (uint32_t i = 0; i < VM_CTX_N; i++) {
        uint32_t ctx = MEM32(VM_CTX_LIST + 4 * i);
        if (va != ctx + VM_STUB_OFF)
            continue;
        for (unsigned k = 0; k < sizeof stub; k++)
            if (MEM8(va + k) != stub[k])
                return 0;
        return vm_cpuid_stub;
    }
    return 0;
}

void blur_securom_vm_init(uint32_t process_id) {
    RECOMP_REGS_LOCALS
    uint32_t keep_a = eax, keep_b = ebx, keep_c = ecx, keep_d = edx;
    eax = 1;
    CPUID(eax, ebx, ecx, edx);
    uint32_t sig = eax & 0xFFFFFFDFu;
    unsigned cl = sig & 0xFFu;
    for (uint32_t p = VM_TABLE; MEM32(p); p += 4)
        MEM32(p) = rol32(MEM32(p) - VM_BASE, cl);
    MEM32(0x01FCDCF8u) = process_id ^ 0x3EA19F42u;
    MEM32(0x01FCDCE8u) = sig + 0x0038271Eu;
    eax = keep_a; ebx = keep_b; ecx = keep_c; edx = keep_d;
    RECOMP_REGS_OUT();
}
