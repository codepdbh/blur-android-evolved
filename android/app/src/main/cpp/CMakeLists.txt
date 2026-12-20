cmake_minimum_required(VERSION 3.22)
project(BlurAndroidEvolved C CXX)
if(NOT ANDROID OR NOT (ANDROID_ABI STREQUAL "arm64-v8a" OR ANDROID_ABI STREQUAL "armeabi-v7a"))
    message(FATAL_ERROR "This target requires Android arm64-v8a or armeabi-v7a")
endif()
# libadrenotools (custom Vulkan drivers) exists for arm64 only.
if(ANDROID_ABI STREQUAL "arm64-v8a")
    set(NFS_CUSTOM_DRIVERS ON)
else()
    set(NFS_CUSTOM_DRIVERS OFF)
endif()
add_library(native_app_glue STATIC "${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c")
target_include_directories(native_app_glue PUBLIC "${ANDROID_NDK}/sources/android/native_app_glue")
get_filename_component(NFS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
set(PCRECOMP "${NFS_ROOT}/work/pcrecomp" CACHE PATH "pcrecomp with the NFS patch series")
# Shared with the NFSU2 port: its prepared DXVK tree and pinned libadrenotools (sibling checkout).
set(NFSU2_ROOT "${NFS_ROOT}/references/nfsu2-recompiled" CACHE PATH "nfsu2-recompiled checkout (read-only)")
set(DXVK_SOURCE "${NFS_ROOT}/work/dxvk-source" CACHE PATH "Prepared DXVK native source")
set(DXVK_ANDROID_STATIC ON CACHE BOOL "Link into application" FORCE)
add_subdirectory("${NFSU2_ROOT}/ports/dxvk_android" "${CMAKE_CURRENT_BINARY_DIR}/dxvk")
set(GEN_DIR "${NFS_ROOT}/recomp/gen" CACHE PATH "Lifted Blur.exe C")
file(GLOB GEN_SOURCES CONFIGURE_DEPENDS "${GEN_DIR}/recomp_*.c")
if(NOT GEN_SOURCES)
    message(FATAL_ERROR "Generate the local game C first; see the project README")
endif()
# Very large translation units leave one compiler working long after all other
# jobs finish. Split only those units, preserving complete functions and headers.
set(ANDROID_GEN_SOURCES)
foreach(source IN LISTS GEN_SOURCES)
    file(SIZE "${source}" source_bytes)
    if(source_bytes GREATER 67108864)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}" "${NFS_ROOT}/scripts/split_android_sources.py")
        execute_process(COMMAND "${Python3_EXECUTABLE}" "${NFS_ROOT}/scripts/split_android_sources.py"
            "${source}" "${CMAKE_CURRENT_BINARY_DIR}/split_guest"
            RESULT_VARIABLE split_status OUTPUT_VARIABLE split_sources OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(NOT split_status EQUAL 0)
            message(FATAL_ERROR "Failed to split lifted Android source: ${source}")
        endif()
        string(REPLACE "\n" ";" split_sources "${split_sources}")
        list(APPEND ANDROID_GEN_SOURCES ${split_sources})
    else()
        list(APPEND ANDROID_GEN_SOURCES "${source}")
    endif()
endforeach()
# d3dx9_42.dll (DirectX runtime, the player's copy) lifted as a module: Blur.exe
# imports its math, texture loaders and D3DXCompileShader; Android has no D3DX.
set(D3DX_GEN_DIR "${NFS_ROOT}/recomp/gen_d3dx")
file(GLOB D3DX_GEN_SOURCES CONFIGURE_DEPENDS "${D3DX_GEN_DIR}/d3dx_recomp_*.c")
if(NOT D3DX_GEN_SOURCES)
    message(FATAL_ERROR "No d3dx9_42 code in ${D3DX_GEN_DIR}: prepare_module.py + run_lift.py --seeds-only/--prefix d3dx_")
endif()
list(APPEND ANDROID_GEN_SOURCES ${D3DX_GEN_SOURCES})
# binkw32.dll (from the game folder) lifted as a module for the intro/tutorial movies.
set(BINK_GEN_DIR "${NFS_ROOT}/recomp/gen_bink")
file(GLOB BINK_GEN_SOURCES CONFIGURE_DEPENDS "${BINK_GEN_DIR}/bink_recomp_*.c")
if(NOT BINK_GEN_SOURCES)
    message(FATAL_ERROR "No binkw32 code in ${BINK_GEN_DIR}: prepare_module.py + run_lift.py --prefix bink_")
endif()
list(APPEND ANDROID_GEN_SOURCES ${BINK_GEN_SOURCES})
# msvcr90.dll (VC++ 2008 CRT from Windows/WinSxS) lifted as a module: Blur.exe
# imports 204 CRT functions and d3dx9_42's msvcrt imports bind to it too.
set(CRT_GEN_DIR "${NFS_ROOT}/recomp/gen_crt")
file(GLOB CRT_GEN_SOURCES CONFIGURE_DEPENDS "${CRT_GEN_DIR}/crt_recomp_*.c")
if(NOT CRT_GEN_SOURCES)
    message(FATAL_ERROR "No msvcr90 code in ${CRT_GEN_DIR}: prepare_module.py + run_lift.py --prefix crt_")
endif()
list(APPEND ANDROID_GEN_SOURCES ${CRT_GEN_SOURCES})
# D3DCompiler_42.dll (DirectX runtime) lifted as a module: D3DXCompileShader
# loads it to compile Blur's movie pixel shaders.
set(D3DC_GEN_DIR "${NFS_ROOT}/recomp/gen_d3dc")
file(GLOB D3DC_GEN_SOURCES CONFIGURE_DEPENDS "${D3DC_GEN_DIR}/d3dc_recomp_*.c")
if(NOT D3DC_GEN_SOURCES)
    message(FATAL_ERROR "No D3DCompiler_42 code in ${D3DC_GEN_DIR}: work/lift_d3dcompiler.sh (prepare_module.py + run_lift.py --prefix d3dc_)")
endif()
list(APPEND ANDROID_GEN_SOURCES ${D3DC_GEN_SOURCES})
set_property(GLOBAL PROPERTY JOB_POOLS guest_compile=7)
add_library(nfs_guest OBJECT ${ANDROID_GEN_SOURCES} "${NFS_ROOT}/runtime/common/blur_securom_vm.c")
set_property(TARGET nfs_guest PROPERTY JOB_POOL_COMPILE guest_compile)
target_include_directories(nfs_guest PRIVATE "${NFS_ROOT}/runtime/common" "${PCRECOMP}/runtime/recomp32" "${GEN_DIR}")
# RECOMP_LOCAL_REGS: guest registers live in locals of each lifted function
# (written back at every call and return) so they stay in ARM64 registers.
# RECOMP_MEM_QUAL=: guest memory accesses are not volatile; -fno-strict-aliasing
# keeps the untyped guest memory correct, and lifted loops still make an opaque
# call per back-edge. -fwrapv: x86 integer arithmetic wraps. Both validated by
# scripts/difftest_real.py --cc clang-o2 --local-regs (same result as MSVC).
# RECOMP_X87_WINDOW: the x87 stack is a sliding window (push/pop move one
# index instead of shifting 16 values). Every unit of the library must agree,
# so blur_android (runtime, overrides, widescreen) defines it too.
# RECOMP_CPU_REG: guest threads run in parallel, each with its register file
# behind x28, which the lifted code and the runtime reserve (-ffixed-x28).
# RECOMP_MEM_BASE: guest memory is mapped at this fixed host address.
if(NOT ANDROID_ABI STREQUAL "arm64-v8a")
    message(FATAL_ERROR "The parallel guest runtime reserves an ARM64 register: arm64-v8a only")
endif()
set(BLUR_GUEST_ABI RECOMP_STRICT_ICALL RECOMP_X87_WINDOW RECOMP_THREADED "RECOMP_CPU_REG=\"x28\"" RECOMP_MEM_BASE=0x2000000000 RECOMP_NO_ICALL_TRACE)
target_compile_definitions(nfs_guest PRIVATE ${BLUR_GUEST_ABI} RECOMP_LOCAL_REGS "RECOMP_MEM_QUAL=")
target_compile_options(nfs_guest PRIVATE -ffixed-x28)
# Optimize the ARM64 game while avoiding aliasing assumptions in x86 accesses;
# retain unwind tables so unsupported HLE paths can exit to the host cleanly.
target_compile_options(nfs_guest PRIVATE -O2 -w -fwrapv -fno-strict-aliasing -fexceptions -ffp-contract=off
    -include "${CMAKE_CURRENT_SOURCE_DIR}/arm64_guest.h")
# The lifted functions are internal to the library: hidden visibility
# turns their cross-file calls from PLT stubs into direct calls, and ThinLTO
# (as in the MW port) can inline small game functions across the generated
# files, which also removes their guest register save/reload. No debug info:
# it only slows the build of 9M generated lines.
option(NFS_GUEST_LTO "ThinLTO over the lifted game code" ON)
target_compile_options(nfs_guest PRIVATE -g0 -fvisibility=hidden)
# ARMv7: guest data is only as aligned as x86 needed, but the lifted code reads
# floats and doubles through plain pointers, and the compiler would use
# LDRD/STRD/VLDR, which fault on such addresses (SIGBUS BUS_ADRALN). ARM64
# loads tolerate it; on 32-bit assume no alignment for unannotated pointers.
if(ANDROID_ABI STREQUAL "armeabi-v7a")
    target_compile_options(nfs_guest PRIVATE -fmax-type-align=1)
endif()
if(NFS_GUEST_LTO)
    target_compile_options(nfs_guest PRIVATE -flto=thin)
endif()
# Profile guided optimization of the lifted code. NFS_GUEST_PGO=generate builds
# a library that counts, only in the functions of symbol_order.txt (the rest of
# the 520 MB would carry counters for nothing), and writes files/guest.profraw
# when files/pgo_now appears; a path to a merged .profdata uses it.
set(NFS_GUEST_PGO "" CACHE STRING "Empty, generate, or a .profdata file")
if(NFS_GUEST_PGO STREQUAL "generate")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/symbol_order.txt" hot_functions REGEX "^[a-z0-9]*_?sub_")
    list(TRANSFORM hot_functions PREPEND "function:")
    list(TRANSFORM hot_functions APPEND "=allow")
    list(JOIN hot_functions "\n" hot_functions)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/pgo_functions.txt" "[llvm]\n${hot_functions}\ndefault:skip\n")
    target_compile_options(nfs_guest PRIVATE -fprofile-generate "-fprofile-list=${CMAKE_CURRENT_BINARY_DIR}/pgo_functions.txt")
elseif(NFS_GUEST_PGO)
    target_compile_options(nfs_guest PRIVATE "-fprofile-use=${NFS_GUEST_PGO}")
    set_property(SOURCE ${ANDROID_GEN_SOURCES} APPEND PROPERTY OBJECT_DEPENDS "${NFS_GUEST_PGO}")
endif()
# Custom Vulkan drivers (Turnip, ...) imported in the launcher, as in the MW/Carbon ports.
# libadrenotools is pinned in third_party/ (BSD-2-Clause); no driver is bundled.
if(NFS_CUSTOM_DRIVERS)
    add_subdirectory("${NFSU2_ROOT}/third_party/libadrenotools" "${CMAKE_CURRENT_BINARY_DIR}/adrenotools")
endif()
add_library(blur_diagnostics SHARED gpu_probe.cpp vulkan_driver.cpp)
target_link_libraries(blur_diagnostics PRIVATE android log dl)
target_compile_options(blur_diagnostics PRIVATE -O2 -Wall -Wextra -Werror -Wno-missing-field-initializers)
add_library(blur_android SHARED main.cpp guest_runtime.cpp d3d9_bridge.cpp vulkan_driver.cpp "${NFS_ROOT}/runtime/common/blur_setjmp.c" "${NFS_ROOT}/runtime/common/blur_widescreen.c" $<TARGET_OBJECTS:nfs_guest>)
target_include_directories(blur_android SYSTEM PRIVATE "${DXVK_SOURCE}/include/native"
  "${DXVK_SOURCE}/include/native/windows" "${DXVK_SOURCE}/include/native/directx")
target_include_directories(blur_android PRIVATE "${NFS_ROOT}/runtime/common" "${PCRECOMP}/runtime/recomp32" "${PCRECOMP}/runtime/win32hle" "${NFSU2_ROOT}/src/runtime")
target_compile_definitions(blur_android PRIVATE ${BLUR_GUEST_ABI})
target_compile_options(blur_android PRIVATE -ffixed-x28)
target_compile_features(blur_android PRIVATE cxx_std_17)
target_compile_definitions(blur_android PRIVATE VK_USE_PLATFORM_ANDROID_KHR)
target_compile_options(blur_android PRIVATE -O2 -fno-strict-aliasing -ffp-contract=off -Wall -Wextra -Werror -Wno-missing-field-initializers)
target_link_options(blur_android PRIVATE "-uANativeActivity_onCreate")
# Calls between the lifted code and the runtime bind inside the library: no PLT
# hop (and no interposition check) on the ~10k indirect-call lookups per frame.
target_link_options(blur_android PRIVATE "-Wl,-Bsymbolic-functions")
# The lifted game is ~520 MB of code, but a race runs ~14 MB of it, spread over
# the whole file: on a 4 GB phone the system keeps only ~20 MB of it resident
# and refaults it ~1000 times a second. Link the functions a simpleperf profile
# found (hottest first) next to each other: scripts/symbol_order.py.
target_link_options(blur_android PRIVATE "-Wl,--symbol-ordering-file=${CMAKE_CURRENT_SOURCE_DIR}/symbol_order.txt" "-Wl,--no-warn-symbol-ordering")
set_property(TARGET blur_android APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/symbol_order.txt")
target_link_libraries(blur_android PRIVATE native_app_glue android log vulkan dxvk_android aaudio dl)
if(NFS_GUEST_PGO STREQUAL "generate")
    target_compile_definitions(blur_android PRIVATE BLUR_PGO_GENERATE)
    target_link_options(blur_android PRIVATE -fprofile-generate)
endif()
if(NFS_GUEST_LTO)
    target_link_options(blur_android PRIVATE -flto=thin "-Wl,--thinlto-jobs=4"
        "-Wl,--thinlto-cache-dir=${CMAKE_BINARY_DIR}/thinlto-cache")
endif()
# linkernsbypass has data symbols named like libdl's functions; exporting them breaks
# the system loader when it opens the vendor namespace (MW port note).
# Only adrenotools' archives: excluding ALL would also hide native_app_glue's
# ANativeActivity_onCreate, which NativeActivity looks up by name.
foreach(target blur_android blur_diagnostics)
    target_link_options(${target} PRIVATE "-Wl,--exclude-libs,libadrenotools.a:liblinkernsbypass.a" "-Wl,-z,max-page-size=16384")
endforeach()
if(NFS_CUSTOM_DRIVERS)
    foreach(target blur_android blur_diagnostics)
        target_link_libraries(${target} PRIVATE adrenotools)
        target_compile_definitions(${target} PRIVATE NFS_CUSTOM_DRIVERS)
    endforeach()
    target_link_options(hook_impl PRIVATE "-Wl,--exclude-libs,ALL")
    foreach(target adrenotools main_hook file_redirect_hook gsl_alloc_hook hook_impl)
        target_link_options(${target} PRIVATE "-Wl,-z,max-page-size=16384")
    endforeach()
    # adrenotools opens these from nativeLibraryDir at run time.
    add_dependencies(blur_android main_hook file_redirect_hook gsl_alloc_hook hook_impl)
endif()
