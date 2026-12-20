# STATUS — Blur Android Evolved

Last update: 2026-12-19. Only facts backed by evidence are listed.

## Milestones

| Milestone | State | Evidence |
|---|---|---|
| M0 Audit | done | `docs/BLUR_BINARY_REPORT.md`, `docs/SOURCE_PROVENANCE.md`, `docs/LICENSE_AUDIT.md`, `docs/NFS_REUSE_AUDIT.md` |
| M1 Recompilation | in progress | 103,001 functions lifted (catalog reseeded from code immediates: 31,158 seeds), 0 lift failures, 3,050 data-decoding entries excluded, 4,411 SecuROM store chunks inlined, ~64 sites with unimplemented rare opcodes (pmuludq, fisttp, ficom, fbld...) |
| M2 Windows host | in progress | builds and links (MSVC x86, image base 0x30000000); boots from OEP through the CRT initializers and the SecuROM-VM (real VirtualAlloc), guest static TLS per thread, worker threads, DirectInput, Bink, opens the .pak archives (root, root_streaming, shaders-speed, gamedata, boot), creates the D3D9 device, verifies the RSA signature of `gamedata.pak` and mounts it, and keeps presenting frames (145 frames in a 120 s run) until it reaches an excluded function (see blockers) |
| M3–M5 First frame, menus, race on host | **done (host)** | 2026-12-01, threaded build, driven only by the virtual pad: front end -> Barcelona Oval -> three full laps (lap 3/3, ~97 mph, power-ups, fans) -> results screen ("Terminado 20º", "60 fans obtenidos", "Evento fallado" - the pad only holds the throttle) -> car selection (Ford Focus RS / Camaro / Defender) -> the event restarts. 15 min without a crash; 16-36 frames/s in the race |
| M6 Android build | **races on the device** | Redmi Note 8 (Snapdragon 665, Adreno 610): boot, menus and full races with sound; see "Race performance" |
| M7–M12 | in progress | performance and compatibility on low and mid range phones |

## Race performance (2026-12-19)

Redmi Note 8, 20 cars, Barcelona, 1170x540, graphical detail 1, build without
link-time optimization except in the last row. FPS over 120-frame windows.

| Change | FPS in the race |
|---|---|
| start of the day | 12.8–15.6 |
| x87 stack in locals, flags on demand (patch 0017) | 15.5–18.1 |
| DXVK reuses framebuffers: 128 target sets, clears included (DXVK 0010) | 24–29 |
| unchanged D3D9 state skipped before the lock, cheaper import look-ups | 28.4–28.7 mean, 21–32 |
| ThinLTO build (`-PguestLto=ON`), render pass wait names the attachments (DXVK 0013) | 30.8–30.9 mean, 26–35 |
| profile guided build of the lifted code (`-PguestPgo=`), six interleaved races each | 31.0 mean (30.2 without), lowest 26.0 (24.2) |

What was found on the way:

* The Adreno driver allocated kernel memory for every new framebuffer, ~2000
  times a second. simpleperf shows user time only; the flag `driver_syscalls`
  times the driver's own calls.
* The resolution does not limit the frame rate here: 270 and 540 lines gave the
  same. The game's main thread does (~90% of a fast core).
* Main thread, lifted code: 24% of the samples are loads and stores of the
  guest register file around calls. `clean_regs.py` (patch 0018) leaves out 56%
  of the general register stores. A build with RECOMP_CHECK_CLEAN compared
  each one left out through boot, menus and a race: no difference.
* Sleeping in the job queue's wait instead of polling made the waits longer
  (2.7 against 1.9 ms a frame): not used.
* GPU hangs ("GPU hang detected" in the kernel log, VK_ERROR_DEVICE_LOST in the
  game) came from compiling pipelines on several threads. The state cache uses
  five as the game starts, and with the 2020 Adreno driver one pipeline now and
  then comes out so that the GPU hangs nearly every time it is drawn, for as
  long as the process lives. Evidence:
  - A hung submission hung again when the same commands were submitted 100 ms
    later, and one process hung 13 times, nearly always at the same draw.
  - Interleaved cold starts: one thread at a time 0 of 100 hung, in parallel 9 of
    80. Race starts: none of 12 hung one at a time, 1 of 10 in parallel (a lost
    device as the race began, as once before).
  - In the two processes that lived past their second hang, compiling every
    pipeline anew ended the hangs.
  DXVK 0014 compiles one pipeline at a time on Adreno (flag `parallel_pipes`
  goes back). Loading takes the same: 17.5 s to the title either way.
* If the GPU hangs all the same, DXVK 0014 notices (kgsl skips the submission and
  signals its fence, so an event at its end stays unset), pauses before the
  kernel's limit of three hangs in three seconds, compiles the pipelines anew
  and runs the skipped commands again. It does not always save the game: several
  hung submissions can already be queued. Flags `hang_log_only`,
  `hang_pause_only`, `no_hang_rebuild`; `gpu_markers` logs the pass and its draws.
* Two earlier measures stay, though 20 starts and two races without them were
  fine too (30.4 against 30.0 FPS): the movies' full screen quad without the
  depth buffer (flag `movie_depth`) and the render pass wait that names the
  attachment accesses (DXVK 0013, flags `rp_wait_only`, `no_rp_barrier`). The
  150 clean starts reported for them covered only the first ~8 s of a start;
  later starts with both did hang. Not the cause: LRZ, render target memory,
  the stencil clear, GPU warm-up.

* Slow moments in a race: over 222 FPS reports the frame time follows the waits
  for the game's job threads (correlation 0.92), not the draw calls (0.09). A
  profile split into slow and fast reports shows every thread a little dearer and
  no single function. Six busy threads share four fast cores; the game's sound
  thread alone takes about two thirds of one.
* Profile guided build: `-PguestLto=ON -PguestPgo=generate` counts in the
  functions of `symbol_order.txt`; in a race, creating files/pgo_now writes
  files/guest.profraw, which `llvm-profdata merge` turns into the
  `android/profiles/guest.profdata` kept here. Build with
  `-PguestPgo=<absolute path to it>`. A full build takes ~30 minutes.
* The phone's heat costs about 1 FPS: both builds lost it between 27 and 38 C
  (battery) over twelve races in a row.

Open:

* In some races the loose plants on the track are drawn bright orange. Their
  colour comes from a light probe the game sets per plant (`g_SHNode`, vertex
  constants c37-c39). Not captured yet; the flag `draw_dump` records a frame's
  draws for that. In the good races dumped, the state filter matched the device.
  A badly compiled pipeline (above) would explain it, but that is not shown: 20
  race starts watched on screen had no orange, 12 of them compiling in parallel.

## Environment

* Host: Windows 11, 12 threads, 23 GB RAM, MSVC 17.14 (VS 2022 Community),
  CMake, Android SDK (build-tools 35–37, platforms 34–36.1), NDK 28.2 / 29.0,
  JDK 25, Python 3.14 (pefile, capstone, lief).
* Device: Redmi Note 8 (ginkgo, Snapdragon 665, Adreno 610), Android 17 /
  SDK 37 custom ROM, 3.7 GB RAM, 1080x2340, arm64-v8a. USB debugging
  authorized. Game data copied to `/sdcard/blur` (7.3 GB).

## Key findings

* Blur.exe is a post-unwrap SecuROM 7.42 memory image. Game code lives in
  `.text` and in the wrapper section `.8thSin`; 2,208 obfuscated
  `push/push/ret` calls and 1,607 slot stubs are rewritten in the local
  analysis copy. OEP `0x00D44515`.
* BlurRebuilt and blur-macos are built on leaked Bizarre source: excluded.
* Blur needs features the NFS ports did not: guest `setjmp/longjmp` (Lua),
  guest C++ exceptions (`_CxxThrowException`, 8 throw sites via one thunk),
  MSVCR90 as an import DLL (204 functions), XInput, `d3dx9_42`
  (incl. `D3DXCompileShader`), Bink as a DLL.

## SecuROM-VM (found 2026-11-30)

* 675 distinct VM bytecode programs (`push <bytecode>; call 0x0134EE00`),
  at least some of them virtualized API calls (e.g. 0x00401496 =
  `VirtualAlloc(NULL, size, MEM_COMMIT, PAGE_READWRITE)`).
* The dispatcher (crack-supplied, 0x01FC9100) writes a 6-byte CPUID stub
  into each of its 10 contexts and calls it; answered natively after a byte
  check (`runtime/common/blur_securom_vm.c`).
* VM exit is `popfd; popal; ret` to a pushed target: lifted as a checked
  ret-as-jump for code >= 0x01FC9000 (`scripts/blur_lifter.py`).
* Diagnostic oracle: `BLUR_NATIVE=1 BLUR_VM_TRACE=<dir>` logs the native
  handler sequence; the same variable without BLUR_NATIVE logs the lifted one
  (`runtime/host/blur_vm_trace.c`, Windows only).

## Host diagnostics (Windows, all opt-in)

* `BLUR_WATCH_ICALL=<va>[,..]` — log indirect calls to up to 4 guest
  addresses with current ecx and arguments.
* `BLUR_CRASH_DUMP=<va>:<len>[,..]` — add guest memory to the crash report.
* `BLUR_NATIVE_RANGE=<lo>-<hi>` — bisection: run that guest range as the
  original code; unlifted targets reached from it run natively too (logged).
* `BLUR_INSTANCE_TAG=<x>` — test runs use mutex `BlurMutex.<x>`: a test
  process stuck in kernel teardown keeps `BlurMutex` alive, and Blur then
  exits from WinMain at once (seen 2026-11-30; it also made the native
  oracle look like it "exits 0").
* FILE log now includes ReadFile / CreateFileMappingA / MapViewOfFile;
  BOOT log records exit/ExitProcess/TerminateProcess with the caller.
* `BLUR_PAD=<script>` - virtual XInput pad 0, e.g.
  `A@45000,START@55000:300,LT=255@70000:2000` (ms since start).
* `BLUR_SHOT_DIR=<abs dir> BLUR_SHOT_FRAMES=600,1200` - BMP of the render
  target right before those frames' Present.
* Direct/indirect call tracer: configure with
  `-DBLUR_CALLTRACE_GEN="recomp_0139;recomp_0140"` (those generated files
  are rebuilt with a logging `RECOMP_CALL`/`RECOMP_ICALL`), run with
  `BLUR_CALLTRACE=<lo>-<hi>`: every call made by a function in that range is
  logged with its arguments and returned eax. This found the RSA bug below.

## Fixed lifter bugs found on the host (2026-11-30)

* `rep movs` was lifted as `memmove`. With an overlapping forward copy
  (destination starting inside the source) the CPU spreads the first element;
  MSVC uses that as a zero-fill. libtommath's Montgomery reduction zeroes its
  work array that way, so RSA results came out unreduced
  (`mp_unsigned_bin_size(result)` 0x84 > 0x80), the signature of
  `gamedata.pak` failed, the archive was not mounted, no XT data loaded and
  the game crashed in the empty `RLDatabase`. Fixed in pcrecomp
  (`recomp_rep_movs`, element-wise on harmful overlap); 2,468 sites.
* Jump tables were read past their end: the reader skipped one non-code
  slot and took the next one, so `0x005CE690` got foreign code (with `aad`)
  and was excluded as junk. The reader now uses the `cmp idx, N / ja`
  range check in front of the `jmp` (exactly N+1 entries).

* Instruction-form differential test (`formfuzz`, scratch tool on top of
  pcrecomp `difftest.py`): every distinct instruction form in the lifted
  code (696 forms, 556 testable in isolation) against Unicorn with random
  GPR/XMM/x87 state. Found and fixed: `fsincos` order, `fprem1` rounding,
  `sar` of bytes/words without sign extension, `cwd` clearing the high half
  of edx, byte/word `adc`/`sbb` flags, PF after byte/word shifts.
  Known remaining: imul CF/OF, bt ZF, x87 precision control (Blur creates
  its device without D3DCREATE_FPU_PRESERVE, so the original runs x87 at
  24-bit precision; the model always computes at 53).

## Open blockers / risks

0. **Current stop (host):** a full race runs end to end in the threaded
   build. Open items:
   - shutdown: when a test is stopped with a polite signal, the CRT runs the
     guest's static destructors (atexit) while guest threads still run and
     one of them touches a live list (sub_00825EA0 via the 0x00E4CAC0
     thunk). Tests are stopped with `timeout -s KILL`; an orderly game
     exit (menu -> Salir) is still to be checked.
   - the single-machine build stays for diagnostics; the threaded build is
     the one to use (2.5 h full build; Ninja does not see header changes
     with the Spanish cl output, rebuild with --clean-first after editing
     a runtime header).
   - known lifter gaps from the differential run: imul CF/OF, bt ZF,
     cmpxchg8b PF, x87 precision control.
   Earlier the same night: one machine lock serialised all guest threads
   (fair ticket lock, handed over at every import call); fixed by
   non-releasing fast imports and then RECOMP_THREADED (per-thread
   registers, atomic xchg/lock-prefixed ops).
   Fixed 2026-11-30 (night): byte-table switches (`cmp; ja; movzx idx, byte
   [src+bytes]; jmp [idx*4+table]`) were read past their table; 0x00B85A90
   got a 9th target in another section and was excluded as junk (crash after
   "Omitir"). Catalog rebuilt: 102,551 functions, 6 exclusions released.
   Fixed 2026-11-30 (evening): the UI zoom-in animation never progressed and
   every element stayed at 2x. Cause: MSVC's register-ABI math helpers
   (`__libm_sse2_*` take xmm0/xmm1, `_CI*` take the x87 stack) went through
   the native bridge, which only moves stack arguments: `exp(x)` returned
   `x` and `_CIpow` left its operands on the lifted x87 stack. They are now
   answered on the lifted registers (pcrecomp native32 built-in shims).
   Earlier the same day: empty `RLDatabase` (`rep movs`), excluded
   `0x005CE690` (jump-table overrun), missing `0x00B69400`.
   Native-range bisection stays unusable: native ranges hang, and every
   hung test process stays stuck in kernel teardown (3 such processes,
   ~45 MB each, until the next reboot).
1. Catalog memory: the first run paged the host (8.8 GB). Rerun with a
   slotted instruction model and a 6 GB guard.
2. Guest C++ exception dispatch is not implemented (fatal report if thrown).
3. Redmi Note 8 has 3.7 GB RAM; Blur's PC footprint is large — memory
   budget must be measured on device.

## Next steps

1. Make the threaded build the default; check the game's own exit from the menu.
2. Android: from the title screen into the menus and a race (touch / pad input), the missing title icon, the game language from the launcher.
3. Android threading: per-thread registers + thread-safe HLE + ARM memory ordering.
