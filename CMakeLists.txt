cmake_minimum_required(VERSION 3.20)
project(BlurRecompiled C)
# Windows validation host: MSVC x86, guest image mapped 1:1 (pcrecomp native32).
if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "The Windows validation host requires MSVC x86")
endif()
set(PCRECOMP "${CMAKE_SOURCE_DIR}/work/pcrecomp" CACHE PATH "pcrecomp with the NFS patch series (branch blur-patched)")
set(NFS_CORE "${CMAKE_SOURCE_DIR}/references/nfsu2-recompiled" CACHE PATH "Read-only Underground 2 infrastructure")
set(RT "${PCRECOMP}/runtime")
set(GEN "${CMAKE_SOURCE_DIR}/recomp/gen")
file(GLOB GENERATED CONFIGURE_DEPENDS "${GEN}/recomp_*.c")
if(NOT GENERATED)
  message(FATAL_ERROR "Generate the Blur catalog and lift first (scripts/README in BUILD.md)")
endif()
# Every object depends on the runtime headers explicitly. Ninja's own header
# tracking reads cl /showIncludes, and with a Spanish cl the "ó" of "Nota:
# inclusión del archivo" comes out in the OEM code page (0xA2) while CMake
# stored the prefix as 0xF3: no line matched, no header dependency was ever
# recorded, and editing recomp_types.h rebuilt nothing.
set(RUNTIME_HEADERS "${PCRECOMP}/runtime/recomp32/recomp_types.h" "${PCRECOMP}/runtime/recomp32/recomp_simd.h"
    "${PCRECOMP}/runtime/native32/native32.h")
set(INCLUDES "${CMAKE_SOURCE_DIR}/runtime/common" "${RT}/recomp32" "${RT}/native32" "${RT}/hybrid" "${NFS_CORE}/src/runtime" "${NFS_CORE}/src/platform" "${GEN}")
set(DEFINITIONS RECOMP_FLAT_MEMORY RECOMP_STRICT_ICALL RECOMP_NATIVE_RANGE _CRT_SECURE_NO_WARNINGS)
# -DBLUR_THREADED=ON: guest threads run lifted code in parallel, each with its
# own register file (pcrecomp RECOMP_THREADED) instead of taking turns under
# one machine lock. Every source file must be built the same way.
option(BLUR_THREADED "Per-thread guest registers, no machine lock" OFF)
if(BLUR_THREADED)
  list(APPEND DEFINITIONS RECOMP_THREADED)
endif()
# DIAGNOSTIC (off by default): -DBLUR_CALLTRACE_GEN=recomp_0139;... builds
# those generated files with a RECOMP_CALL that logs every direct call's
# callee, arguments and return value (runtime/host/blur_calltrace.h; enabled
# at run time by BLUR_CALLTRACE=<lo>-<hi>).
set(BLUR_CALLTRACE_GEN "" CACHE STRING "Generated files to build with the direct-call tracer")
foreach(name ${BLUR_CALLTRACE_GEN})
  list(REMOVE_ITEM GENERATED "${GEN}/${name}.c")
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/calltrace/${name}_traced.c"
    "#include \"${CMAKE_SOURCE_DIR}/runtime/host/blur_calltrace.h\"\n#include \"${GEN}/${name}.c\"\n")
  list(APPEND GENERATED "${CMAKE_CURRENT_BINARY_DIR}/calltrace/${name}_traced.c")
endforeach()
add_library(blur_generated OBJECT ${GENERATED} runtime/common/blur_securom_vm.c)
set_source_files_properties(${GENERATED} PROPERTIES OBJECT_DEPENDS "${RUNTIME_HEADERS}")
target_include_directories(blur_generated PRIVATE ${INCLUDES})
target_compile_definitions(blur_generated PRIVATE ${DEFINITIONS})
target_compile_options(blur_generated PRIVATE /O1 /w /bigobj /GS- /fp:precise)
# Reuse the generic observers and shims of the Underground 2 port without
# modifying it: copy at configure time with this game's identity.
set(SHARED_SOURCES)
foreach(relative src/host/profiler.c src/runtime/d3d9_trace.c src/runtime/dinput_trace.c src/runtime/native_range.c src/platform/nfs_log.c src/shims/win32_shims.c)
  file(READ "${NFS_CORE}/${relative}" source)
  string(REPLACE "SPEED2.EXE" "BLUR.EXE" source "${source}")
  string(REPLACE "\"SPEED2\"" "\"BLUR\"" source "${source}")
  string(REPLACE "NFSU2" "BLUR" source "${source}")
  get_filename_component(name "${relative}" NAME)
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/shared/${name}" "${source}")
  list(APPEND SHARED_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/shared/${name}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NFS_CORE}/${relative}")
endforeach()
add_executable(Blur-Recompiled
  runtime/host/main.c runtime/host/blur_runtime.c runtime/host/blur_shims.c runtime/host/blur_vm_trace.c runtime/host/blur_shot.c
    runtime/host/blur_profile.c runtime/common/blur_setjmp.c runtime/common/blur_widescreen.c runtime/common/blur_vpad.c
  ${SHARED_SOURCES} "${RT}/native32/native32.c"
  "${RT}/hybrid/hybrid.c" "${RT}/recomp32/image_loader.c" "${RT}/recomp32/recomp_trace.c"
  $<TARGET_OBJECTS:blur_generated>)
get_target_property(HOST_SOURCES Blur-Recompiled SOURCES)
list(FILTER HOST_SOURCES INCLUDE REGEX "\.c$")
set_source_files_properties(${HOST_SOURCES} PROPERTIES OBJECT_DEPENDS "${RUNTIME_HEADERS}")
target_include_directories(Blur-Recompiled PRIVATE ${INCLUDES})
target_compile_definitions(Blur-Recompiled PRIVATE ${DEFINITIONS})
target_compile_options(Blur-Recompiled PRIVATE /O2 /W3 /Zi)
target_link_options(Blur-Recompiled PRIVATE /BASE:0x30000000 /DYNAMICBASE:NO /LARGEADDRESSAWARE /STACK:0x100000 /DEBUG /SUBSYSTEM:CONSOLE /INCREMENTAL:NO /MANIFEST:NO)
# The VC90 CRT context is activated at run time (main.c): mt.exe cannot embed
# a manifest into an image this large.
add_custom_command(TARGET Blur-Recompiled POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
  "${CMAKE_SOURCE_DIR}/runtime/host/blur_host.manifest" "$<TARGET_FILE_DIR:Blur-Recompiled>/blur_host.manifest")
target_link_libraries(Blur-Recompiled PRIVATE kernel32 user32 winmm dbghelp ws2_32)
