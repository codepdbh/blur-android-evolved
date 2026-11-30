/*
 * blur_calltrace.h - DIAGNOSTIC build of selected generated files.
 *
 * The CMake option BLUR_CALLTRACE_GEN compiles the named recomp/gen files
 * through a wrapper that includes this header first. It replaces RECOMP_CALL
 * with the same sequence plus one call to blur_calltrace() after the callee
 * returns (runtime/host/blur_runtime.c), so the callee name, its stack
 * arguments and the returned eax can be logged. Off by default; the normal
 * build never includes this file.
 */
#ifndef BLUR_CALLTRACE_H
#define BLUR_CALLTRACE_H
#define RECOMP_GENERATED_CODE
#include "recomp_types.h"

void blur_calltrace(uint32_t caller, const char *callee, uint32_t sp_before);

#undef RECOMP_CALL
#define RECOMP_CALL(func) do { \
    uint32_t _caller = g_cur_func; \
    uint32_t _sp_before = esp; \
    PUSH32(esp, RECOMP_RETADDR); \
    RECOMP_FLAGS_OUT(); \
    RECOMP_REGS_OUT(); \
    func(); \
    RECOMP_REGS_IN(); \
    g_cur_func = _caller; \
    blur_calltrace(_caller, #func, _sp_before); \
} while (0)

/* Indirect calls: the same dispatch as recomp_types.h, logged afterwards. */
void blur_calltrace_va(uint32_t caller, uint32_t va, uint32_t sp_before);
#undef RECOMP_ICALL
#define RECOMP_ICALL(target_va) do { \
    uint32_t _va = (uint32_t)(target_va); \
    g_icall_trace[g_icall_trace_idx & (ICALL_TRACE_SIZE-1)] = _va; \
    g_icall_from[g_icall_trace_idx & (ICALL_TRACE_SIZE-1)] = g_cur_func; \
    g_icall_trace_idx++; \
    g_icall_count++; \
    recomp_func_t _fn = recomp_lookup_manual(_va); \
    if (!_fn) _fn = recomp_lookup(_va); \
    if (!_fn) _fn = recomp_lookup_import(_va); \
    if (_fn) { \
        uint32_t _caller = g_cur_func; \
        uint32_t _sp_before = esp; \
        PUSH32(esp, RECOMP_RETADDR); \
        RECOMP_FLAGS_OUT(); \
        RECOMP_REGS_OUT(); \
        _fn(); \
        RECOMP_REGS_IN(); \
        g_cur_func = _caller; \
        blur_calltrace_va(_caller, _va, _sp_before); \
    } else { \
        RECOMP_MISS("ICALL", _va); \
        eax = 0; \
    } \
} while (0)
#endif
