cmake_minimum_required(VERSION 3.20)
project(nv2a_pb_capture_regression C)
enable_testing()
add_executable(nv2a-pb-capture-test nv2a_pb_capture_test.c
    ../../src/kernel/nv2a_pb_capture.c
    ../../src/kernel/nv2a_pb_scan.c
    ../../src/kernel/nv2a_pb_exec.c
    ../../src/kernel/nv2a_vsh_interp.c
    ../../src/kernel/nv2a_combiner.c
    ../../src/kernel/nv2a_flip_hold.c
    ../../src/kernel/nv2a_vs_glsl.c)
target_include_directories(nv2a-pb-capture-test PRIVATE ../../src/kernel ../../src)
if(MSVC)
    target_compile_definitions(nv2a-pb-capture-test PRIVATE _CRT_SECURE_NO_WARNINGS)
else()  # MinGW as well: clock_gettime is winpthreads'
    target_link_libraries(nv2a-pb-capture-test PRIVATE m pthread)
endif()
add_test(NAME nv2a-pb-capture COMMAND nv2a-pb-capture-test "${CMAKE_CURRENT_BINARY_DIR}")
