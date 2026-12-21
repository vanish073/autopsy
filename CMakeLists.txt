cmake_minimum_required(VERSION 3.20)
project(autopsy C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
add_compile_options(-Wall -Wextra)

# ---- tools -----------------------------------------------------------------
# /usr/sbin/bpftool is an Ubuntu wrapper that refuses to run on the WSL kernel.
# The real binary lives under /usr/lib/linux-tools-<version>/, so look there
# first and only fall back to PATH.
#
# That directory is renamed by every linux-tools update, so its path must not be
# remembered between builds (find_program would cache it). CONFIGURE_DEPENDS
# makes every build re-check the list and reconfigure if it changed.
unset(BPFTOOL CACHE)
file(GLOB BPFTOOL_CANDIDATES CONFIGURE_DEPENDS /usr/lib/linux-tools-*/bpftool)
if(BPFTOOL_CANDIDATES)
  list(SORT BPFTOOL_CANDIDATES COMPARE NATURAL ORDER DESCENDING)
  list(GET BPFTOOL_CANDIDATES 0 BPFTOOL)
else()
  find_program(BPFTOOL bpftool REQUIRED)
endif()
find_program(CLANG clang REQUIRED)
find_program(LLVM_STRIP llvm-strip REQUIRED)
message(STATUS "bpftool: ${BPFTOOL}")

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBBPF REQUIRED IMPORTED_TARGET libbpf)

# ---- vmlinux.h -------------------------------------------------------------
# Every kernel type (task_struct, ...) as one C header, generated from the BTF
# of the kernel that is running right now. It is a build product, not source.
set(GEN_DIR ${CMAKE_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN_DIR})
add_custom_command(
  OUTPUT ${GEN_DIR}/vmlinux.h
  COMMAND ${BPFTOOL} btf dump file /sys/kernel/btf/vmlinux format c > ${GEN_DIR}/vmlinux.h
  COMMENT "Generating vmlinux.h from the running kernel's BTF"
  VERBATIM)

# ---- bpf_object(<name> <source.bpf.c>) --------------------------------------
# 1. clang compiles the C file to BPF bytecode   -> <name>.bpf.o
# 2. bpftool wraps that bytecode in a C header   -> <name>.skel.h  (the skeleton)
# The result is an INTERFACE library: link it and you can #include "<name>.skel.h".
function(bpf_object name source)
  set(obj  ${GEN_DIR}/${name}.bpf.o)
  set(skel ${GEN_DIR}/${name}.skel.h)
  add_custom_command(
    OUTPUT ${obj}
    COMMAND ${CLANG} -g -O2 -target bpf -mcpu=v3 -D__TARGET_ARCH_x86 -Wall
            -I${GEN_DIR} -I${CMAKE_SOURCE_DIR}/bpf
            -c ${CMAKE_SOURCE_DIR}/${source} -o ${obj}
    # -g is needed so clang emits BTF, but it also emits DWARF debug info,
    # which nothing uses. Strip the DWARF, keep the BTF.
    COMMAND ${LLVM_STRIP} -g ${obj}
    DEPENDS ${CMAKE_SOURCE_DIR}/${source} ${GEN_DIR}/vmlinux.h
            ${CMAKE_SOURCE_DIR}/bpf/events.h
    COMMENT "Compiling BPF program ${source}"
    VERBATIM)
  add_custom_command(
    OUTPUT ${skel}
    COMMAND ${BPFTOOL} gen skeleton ${obj} name ${name} > ${skel}
    DEPENDS ${obj}
    COMMENT "Generating skeleton ${name}.skel.h"
    VERBATIM)
  add_custom_target(${name}_skel_gen DEPENDS ${skel})
  add_library(${name}_skel INTERFACE)
  add_dependencies(${name}_skel ${name}_skel_gen)
  target_include_directories(${name}_skel INTERFACE ${GEN_DIR})
  target_link_libraries(${name}_skel INTERFACE PkgConfig::LIBBPF)
endfunction()

# ---- Shift 0: warm-up ------------------------------------------------------
bpf_object(switchcount warmup/switchcount.bpf.c)
add_executable(switchcount warmup/switchcount.cpp)
target_link_libraries(switchcount PRIVATE switchcount_skel)

# ---- Shift 1: a target with predictable scheduling -------------------------
find_package(Threads REQUIRED)
add_executable(pattern testbed/targets/pattern.cpp)
target_include_directories(pattern PRIVATE common)
target_link_libraries(pattern PRIVATE Threads::Threads)

# Preflight used by every measurement: do the kernel's timebases agree?
add_executable(clockcheck tools/clockcheck.cpp)
target_include_directories(clockcheck PRIVATE common)

# Preflight for benchmarks: is Windows taking CPUs away?
add_executable(pausecheck tools/pausecheck.cpp)
target_link_libraries(pausecheck PRIVATE Threads::Threads)

add_executable(probecost tools/probecost.cpp)
target_link_libraries(probecost PRIVATE PkgConfig::LIBBPF)

# ---- Shift 2: the scheduler probes and the collector -----------------------
bpf_object(autopsy_bpf bpf/autopsy.bpf.c)
add_executable(autopsy collector/main.cpp)
target_include_directories(autopsy PRIVATE common bpf)
target_link_libraries(autopsy PRIVATE autopsy_bpf_skel Threads::Threads)

# A target that switches threads as fast as possible (Shift 5).
add_executable(storm testbed/targets/storm.cpp)
target_link_libraries(storm PRIVATE Threads::Threads)

# ---- Shift 6: the testbed --------------------------------------------------
foreach(program server loadgen hog)
  add_executable(${program} testbed/${program}.cpp)
  target_include_directories(${program} PRIVATE common testbed)
  target_link_libraries(${program} PRIVATE Threads::Threads)
endforeach()

# ---- tests (no root needed): ctest --test-dir build ------------------------
enable_testing()
add_executable(event_printer_test tests/event_printer_test.cpp)
target_include_directories(event_printer_test PRIVATE collector bpf)
add_test(NAME event_printer COMMAND event_printer_test)

add_executable(spsc_queue_test tests/spsc_queue_test.cpp)
target_include_directories(spsc_queue_test PRIVATE collector)
add_test(NAME spsc_queue COMMAND spsc_queue_test)

# The same stress test twice: at full speed, and under ThreadSanitizer, which
# reports any access that is not properly ordered even if it happened to work.
add_executable(spsc_queue_stress tests/spsc_queue_stress.cpp)
target_include_directories(spsc_queue_stress PRIVATE collector bpf)
target_link_libraries(spsc_queue_stress PRIVATE Threads::Threads)
add_test(NAME spsc_queue_stress COMMAND spsc_queue_stress 5)

add_executable(spsc_queue_tsan tests/spsc_queue_stress.cpp)
target_include_directories(spsc_queue_tsan PRIVATE collector bpf)
target_compile_options(spsc_queue_tsan PRIVATE -fsanitize=thread)
target_link_options(spsc_queue_tsan PRIVATE -fsanitize=thread)
target_link_libraries(spsc_queue_tsan PRIVATE Threads::Threads)
# setarch -R: GCC 13's ThreadSanitizer cannot start with this kernel's address
# randomisation (bugs.md, B17), so switch that off for this one process.
add_test(NAME spsc_queue_tsan COMMAND setarch -R $<TARGET_FILE:spsc_queue_tsan> 1)
# Stop at the first report: one is enough, and building more can take minutes.
set_tests_properties(spsc_queue_tsan PROPERTIES ENVIRONMENT TSAN_OPTIONS=halt_on_error=1)
# A hang is a failure too.
set_tests_properties(spsc_queue_stress spsc_queue_tsan PROPERTIES TIMEOUT 120)

add_executable(thread_ledger_test tests/thread_ledger_test.cpp)
target_include_directories(thread_ledger_test PRIVATE collector bpf common)
add_test(NAME thread_ledger COMMAND thread_ledger_test)

# The pipeline test, also in a ThreadSanitizer build.
foreach(variant pipeline_test pipeline_test_tsan)
  add_executable(${variant} tests/pipeline_test.cpp)
  target_include_directories(${variant} PRIVATE collector bpf)
  target_link_libraries(${variant} PRIVATE Threads::Threads)
endforeach()
target_compile_options(pipeline_test_tsan PRIVATE -fsanitize=thread)
target_link_options(pipeline_test_tsan PRIVATE -fsanitize=thread)
add_test(NAME pipeline COMMAND pipeline_test)
add_test(NAME pipeline_tsan COMMAND setarch -R $<TARGET_FILE:pipeline_test_tsan>)
set_tests_properties(pipeline pipeline_tsan PROPERTIES TIMEOUT 120 ENVIRONMENT TSAN_OPTIONS=halt_on_error=1)
# Under the race detector this takes 45 s on a quiet machine and 3 minutes on a busy one
# (bugs.md, B51). The limit is there to stop a hang, not to measure speed.
set_tests_properties(pipeline_tsan PROPERTIES TIMEOUT 600)

add_test(NAME testbed COMMAND ${CMAKE_SOURCE_DIR}/tests/testbed_test.sh ${CMAKE_BINARY_DIR})
set_tests_properties(testbed PROPERTIES TIMEOUT 60)
