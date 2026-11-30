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
