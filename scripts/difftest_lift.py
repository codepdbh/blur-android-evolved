"""Differential test of the lifter's rewriting passes on the game's own code, run on the phone.

    difftest_lift.py <before dir> <after dir> <workdir> <ndk> <adb> [runs]

<before> holds a module as lift32 writes it, <after> the same files once
local_x87, state_flow and addressing have been over them. Both are cut at
every label, jump and call; matching straight-line runs are built with the
game's flags and executed from the same random registers, memory, x87 stack and
control word, with guest space mapped at its real address. Any difference in
registers, flags, memory, live x87 slots or TOP is reported. What crosses calls
(state_flow's masks) is not covered here.
"""
import os, random, re, subprocess, sys, time
from multiprocessing import Pool
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..')
sys.path.insert(0, os.path.join(ROOT, 'work', 'pcrecomp', 'tools', 'lift'))
import local_x87 as L

HEAD = '''#define RECOMP_GENERATED_CODE
#include "recomp_types.h"
#include <math.h>
#include <string.h>
/* Without the barrier the compiler may fold float -> double -> float into a
 * plain copy on one side only, which keeps a signalling NaN the other quiets. */
static inline double widen(float f) { double d = f; __asm__("" : "+w"(d)); return d; }
/* Which NaN an operation yields depends on the operand order the compiler picks. */
static inline float canonf(float f) { return f != f ? 1234.5f : f; }
static inline double canond(double d) { return d != d ? 1234.5 : d; }
'''
PRE = '''    int _fpu_cmp = (int)recomp_cpu->h_import; uint32_t _cf = 0; int _df = 1; uint32_t _flag_a = 0, _flag_b = 0, _flag_k = FK_NONE;
    RECOMP_REGS_LOCALS
    V128 l_xmm[8]; memcpy(l_xmm, g_xmm, sizeof l_xmm);
    double ''' + ', '.join(f'_x{i}' for i in range(2179)) + ''';
    int64_t ''' + ', '.join(f'_i{i}' for i in range(2179)) + ''';
    RECOMP_FLAGS_IN();
'''
POST = '''    memcpy(g_xmm, l_xmm, sizeof l_xmm); recomp_cpu->h_import = (uint32_t)_fpu_cmp;
    RECOMP_FLAGS_OUT(); RECOMP_RETURN();
}
'''
MAIN = r'''
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/syscall.h>
volatile int g_recomp_stripes[64 << 4];
static volatile int cur, side;
static void crashed(int n) { char b[64]; write(1, b, snprintf(b, sizeof b, "signal %d in run %d (%s)\n", n, cur, side ? "after" : "before")); _exit(2); }
/* All 4 GB of guest space, and a margin on both sides, show the same 128 KB. */
#define WIN 0x20000u
#define arena ((uint8_t *)RECOMP_MEM_BASE)
static uint8_t mem0[WIN], memA[WIN];
typedef void (*fn)(void);
extern const fn before[], after[]; extern const int count;
static uint64_t s = 88172645463325252ull;
static uint32_t rnd(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return (uint32_t)(s >> 16); }
/* No NaN bit patterns: a float copied by fld/fstp keeps a signalling NaN's bits
 * after the rewrite and was quieted before it (x87 quiets it too, the game does not care). */
static uint32_t word1(void);
static uint32_t word(void) { uint32_t w = word1(); return (w & 0x7F800000u) == 0x7F800000u ? w & ~0x40000000u : w; }
static uint32_t word1(void) { union { float f; uint32_t u; } v; switch (rnd() % 8) {
    case 0: return rnd(); case 1: return rnd() % 200; case 2: return 0; case 3: return (uint32_t)-(int)(rnd() % 99);
    default: v.f = (float)((int)(rnd() % 20001) - 10000) / (float)(1 + rnd() % 64); return v.u; } }
static int same32(uint32_t a, uint32_t b) { float x, y; if (a == b) return 1; memcpy(&x, &a, 4); memcpy(&y, &b, 4); return x != x && y != y; }
static int sameD(double a, double b) { return !memcmp(&a, &b, 8) || (a != a && b != b); }
int main(int argc, char **argv) {
    static recomp_cpu_t c0, cA, cB; int bad = 0; long cases = 0; int rounds = argc > 1 ? atoi(argv[1]) : 40;
    signal(SIGSEGV, crashed); signal(SIGABRT, crashed); signal(SIGTRAP, crashed); signal(SIGBUS, crashed);
    int fd = (int)syscall(__NR_memfd_create, "guest", 0); if (fd < 0 || ftruncate(fd, WIN)) return 3;
    for (uint64_t a = RECOMP_MEM_BASE - WIN; a < RECOMP_MEM_BASE + 0x100000000ull + WIN; a += WIN)
        if (mmap((void *)a, WIN, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED) { perror("mmap"); return 3; }
    for (int f = 0; f < count; f++) for (int r = 0; r < rounds; r++) {
        memset(&c0, 0, sizeof c0);
        for (int i = 0; i < 8; i++) ((uint32_t *)&c0)[i] = rnd() & 0xFFFFFFFCu;
        for (int i = 0; i < 8; i++) if (i != 4 && rnd() % 3 == 0) ((uint32_t *)&c0)[i] = (uint32_t)((int)(rnd() % 400) - 100);
        if (r & 1) ((uint32_t *)&c0)[rnd() & 7] = word();
        for (int i = 0; i < 8; i++) for (int k = 0; k < 4; k++) c0.v_xmm[i].u32[k] = word();
        if (r % 8 == 0) for (size_t i = 0; i < sizeof mem0 / 4; i++) ((uint32_t *)mem0)[i] = word();
        for (int i = 0; i < RECOMP_X87_SLOTS; i++) {
            int sh = rnd() % 4 == 0; c0.x_i64[i] = sh ? (int64_t)(((uint64_t)rnd() << 32) | rnd()) : 0;
            c0.x_st[i] = sh ? (double)c0.x_i64[i] : rnd() % 9 ? ((int)rnd() / 65536.0) : 0.0; }
        static const uint16_t cws[] = {0x27f, 0x67f, 0xa7f, 0xe7f, 0xc7f};
        c0.x_cw = cws[rnd() % 5]; c0.f_k = rnd() % 4; c0.f_a = word(); c0.f_b = word(); c0.f_cf = rnd() & 1;
        c0.h_import = (uint32_t)((int)(rnd() % 4) - 1); c0.m_fs = 0x7FFDF000u;
        c0.x_sp = r % 5 ? 20 + rnd() % 200 : (rnd() & 1 ? 8 + rnd() % 4 : 244 + rnd() % 4);
        memcpy(&cA, &c0, sizeof c0); memcpy(arena, mem0, WIN); recomp_cpu = &cA; cur = f; side = 0; before[f](); memcpy(memA, arena, WIN);
        memcpy(&cB, &c0, sizeof c0); memcpy(arena, mem0, WIN); recomp_cpu = &cB; side = 1; after[f](); cases++;
        const char *why = 0;
        for (int i = 0; i < 16 && !why; i++) if (((uint32_t *)&cA)[i] != ((uint32_t *)&cB)[i] && !(i >= 8 && same32(((uint32_t *)&cA)[i], ((uint32_t *)&cB)[i]))) why = "register or flag";
        for (int i = 0; i < 32 && !why; i++) if (!same32(cA.v_xmm[i / 4].u32[i & 3], cB.v_xmm[i / 4].u32[i & 3])) why = "xmm";
        if (!why && cA.h_import != cB.h_import) why = "fpu_cmp";
        if (!why && ((cA.x_sp ^ cB.x_sp) & 7)) why = "TOP";
        /* At the ends of the buffer the two may recentre at different moments:
         * only what neither popped past is comparable there. */
        int live = r % 5 ? 8 : 0;
        for (int i = 0; i < live && !why; i++) { if (!sameD(cA.x_st[cA.x_sp + i], cB.x_st[cB.x_sp + i])) why = "st";
            else if (cA.x_i64[cA.x_sp + i] != cB.x_i64[cB.x_sp + i]) why = "shadow"; }
        for (size_t i = 0; i < WIN / 4 && !why; i++) if (!same32(((uint32_t *)memA)[i], ((uint32_t *)arena)[i])) {
            double x, y; memcpy(&x, memA + (i & ~1u) * 4, 8); memcpy(&y, arena + (i & ~1u) * 4, 8); if (!(x != x && y != y)) { why = "memory"; if (bad < 20) printf("  at %zx: %08x / %08x, was %08x\n", i * 4, ((uint32_t *)memA)[i], ((uint32_t *)arena)[i], ((uint32_t *)mem0)[i]); } }
        if (!why && cB.x_sp < 8) why = "window low"; if (!why && cB.x_sp > 247) why = "window high";
        if (why) { if (bad++ < 20) printf("run %d round %d: %s differs (sp %d: %d / %d)\n", f, r, why, c0.x_sp, cA.x_sp, cB.x_sp); break; }
    }
    printf("%d runs, %ld cases, %d differ\n", count, cases, bad); return bad != 0;
}
void recomp_unresolved(const char *k, uint32_t a, uint32_t b) { abort(); }
void recomp_unimpl(uint32_t a, const char *b) { abort(); }
'''

# The code before the rewrite expects an esp that wraps at 32 bits.
ESP32 = '#undef RECOMP_ESP_T\n#define RECOMP_ESP_T uint32_t\n'
ESP64 = '#undef RECOMP_ESP_T\n#define RECOMP_ESP_T uint64_t\n'
SKIP = re.compile(r'_mm\[|g_mm|__rdtsc|CPUID|\bfor\b|recomp_rep|MEMSET|memset|PUSHAD.*PUSHAD')


def clean(t):
    t = t.replace('float _v = (float)fp_pop();', 'float _v = canonf((float)fp_pop());')
    t = re.sub(r'float _v = \(float\)(_x\d+|_st\[\d\]);', r'float _v = canonf((float)\1);', t)
    t = re.sub(r'\{ double _v = (fp_pop\(\)|_x\d+|_st\[\d\]); \*\(double\*\)', r'{ double _v = canond(\1); *(double*)', t)
    t = re.sub(r'fp_push\((\*\(float\*\)&MEM32\(.*\))\);', r'fp_push(widen(\1));', t)
    t = re.sub(r'\(double\)\((\*\(float\*\)&MEM32[OS]?\(.*?\))\);', r'widen(\1);', t)
    return re.sub(r'(l_xmm\[\d\]\.f32\[0\]) = (\(float\)\(.*\));', r'\1 = canonf(\2);', t)


def runs_of(text):
    """Straight-line runs of one function body, in order."""
    lines, i, cur = text.split('\n'), 0, []
    while i < len(lines):
        j, depth = i, 0
        while True:
            code = L._COMMENT.sub('', lines[j])
            depth += code.count('{') - code.count('}')
            j += 1
            if depth <= 0 or j >= len(lines):
                break
        code = L._COMMENT.sub('', '\n'.join(lines[i:j]))
        i = j
        if L._LEAVES.search(code.replace('RECOMP_X87_COMMIT', 'X87')) or code.startswith('}'):
            yield '\n'.join(cur)
            cur = []
        elif code.strip():
            cur.append(code)
    yield '\n'.join(cur)


def functions(path):
    src = open(path, encoding='utf-8').read()
    for m in L._START.finditer(src):
        body = src[m.end():src.find('\n}\n', m.end())]
        if 'RECOMP_ENTER' in body:
            yield m.group(1), body.split('RECOMP_ENTER', 1)[1].split('\n', 1)[1]


def collect(pair):
    out = {}
    for (na, a), (nb, b) in zip(functions(pair[0]), functions(pair[1]), strict=True):
        assert na == nb
        for x, y in zip(runs_of(a), runs_of(b), strict=True):
            if x == y or SKIP.search(x):
                continue
            key = re.sub(r'0x[0-9A-Fa-f]+u?', 'N', re.sub(r'\b(e[a-d]x|e[sd]i|ebp)\b', 'R', x))
            out.setdefault(hash(key), (na, x, y))
    return out


def main():
    before, after, work, ndk, adb = sys.argv[1:6]
    want = int(sys.argv[6]) if len(sys.argv) > 6 else 9000
    t = time.time()
    names = [n for n in sorted(os.listdir(before)) if re.search(r'recomp_\d+\.c$', n)]
    seen = {}
    with Pool(6) as pool:
        for part in pool.imap_unordered(collect, [(os.path.join(before, n), os.path.join(after, n)) for n in names]):
            for k, v in part.items():
                seen.setdefault(k, v)
    runs = sorted(seen.values())
    random.Random(1).shuffle(runs)
    rare = [r for r in runs if re.search(r'fp_xch|_i64|_fp_top|POP16|PUSH16|xchg|POPAD', r[1])]
    odd = [r for r in runs if 'esp32' in re.sub(r'_flag_a = \(uint32_t\)\(esp32\)', '', r[2])]
    x87 = [r for r in runs if L._TOUCH.search(r[1])]
    pick = dict.fromkeys(rare[:want // 5] + odd[:want // 4] + x87[:want // 4] + runs)
    chosen = list(pick)[:want]
    print(f'{len(runs)} distinct runs changed; testing {len(chosen)} ({time.time() - t:.0f} s)', flush=True)
    os.makedirs(work, exist_ok=True)
    files, per = [], 300
    for k in range(0, len(chosen), per):
        out = [HEAD]
        for n, (_, x, y) in enumerate(chosen[k:k + per], k):
            out += [ESP32 + f'void a{n}(void) {{\n{PRE}{clean(x)}\n{POST}', ESP64 + f'void b{n}(void) {{\n{PRE}{clean(y)}\n{POST}']
        files.append(os.path.join(work, f'runs_{k // per:03d}.c'))
        open(files[-1], 'w', encoding='utf-8', newline='\n').write(''.join(out))
    with open(os.path.join(work, 'names.txt'), 'w') as fh:
        fh.writelines(f'{n} {r[0]}\n' for n, r in enumerate(chosen))
    files.append(os.path.join(work, 'main.c'))
    n = range(len(chosen))
    open(files[-1], 'w', newline='\n').write('#include "recomp_types.h"\n' + ''.join(f'void a{i}(void), b{i}(void);\n' for i in n) + MAIN
        + f'const int count = {len(chosen)};\nconst fn before[] = {{{",".join(f"a{i}" for i in n)}}};\nconst fn after[] = {{{",".join(f"b{i}" for i in n)}}};\n')
    cc = os.path.join(ndk, 'toolchains', 'llvm', 'prebuilt', 'windows-x86_64', 'bin', 'clang.exe')
    flags = ['--target=aarch64-linux-android29', '-O2', '-w', '-fwrapv', '-fno-strict-aliasing', '-ffp-contract=off', '-ffixed-x28',
             '-DRECOMP_STRICT_ICALL', '-DRECOMP_X87_WINDOW', '-DRECOMP_THREADED', '-DRECOMP_CPU_REG="x28"', '-DRECOMP_MEM_BASE=0x2000000000',
             '-DRECOMP_NO_ICALL_TRACE', '-DRECOMP_LOCAL_REGS', '-DRECOMP_MEM_QUAL=',
             '-I' + os.path.join(ROOT, 'work', 'pcrecomp', 'runtime', 'recomp32'), '-I' + os.path.join(ROOT, 'runtime', 'common')]
    objs, jobs = [], []
    def reap(limit):
        while len(jobs) > limit:
            if jobs.pop(0).wait():
                sys.exit('compile failed')
    for p in files:
        objs.append(p[:-2] + '.o')
        jobs.append(subprocess.Popen([cc, *flags, '-c', p, '-o', objs[-1]], creationflags=subprocess.BELOW_NORMAL_PRIORITY_CLASS))
        reap(int(os.environ.get('JOBS', 6)) - 1)
    reap(0)
    exe = os.path.join(work, 'lifttest')
    subprocess.check_call([cc, '--target=aarch64-linux-android29', *objs, '-lm', '-o', exe])
    dev = '/data/local/tmp/blur_lifttest'
    subprocess.check_call([adb, 'push', exe, dev], stdout=subprocess.DEVNULL)
    print(f'built ({time.time() - t:.0f} s)', flush=True)
    sys.exit(subprocess.call([adb, 'shell', f'chmod 755 {dev} && {dev} 40; e=$?; rm -f {dev}; exit $e']))


if __name__ == '__main__':
    main()
