cmake_minimum_required(VERSION 3.20)
project(nv2a_vs_glsl_regression C)
enable_testing()
set(CMAKE_C_STANDARD 11)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
add_executable(nv2a-vs-glsl-test nv2a_vs_glsl_test.c
    ../../src/kernel/nv2a_pb_exec.c
    ../../src/kernel/nv2a_vsh_interp.c
    ../../src/kernel/nv2a_combiner.c
    ../../src/kernel/nv2a_flip_hold.c
    ../../src/kernel/nv2a_vs_glsl.c)
target_include_directories(nv2a-vs-glsl-test PRIVATE ../../src/kernel ../../src)
target_link_libraries(nv2a-vs-glsl-test PRIVATE PkgConfig::SDL2)
if(MSVC)
    target_compile_definitions(nv2a-vs-glsl-test PRIVATE _CRT_SECURE_NO_WARNINGS)
else()  # MinGW as well: clock_gettime is winpthreads'
    target_link_libraries(nv2a-vs-glsl-test PRIVATE m pthread)
endif()
add_test(NAME nv2a-vs-glsl COMMAND nv2a-vs-glsl-test)
add_test(NAME nv2a-vs-glsl-strips COMMAND nv2a-vs-glsl-test 200 77)
# Without an OpenGL 3.3 context there is nothing to compare with.
set_tests_properties(nv2a-vs-glsl nv2a-vs-glsl-strips PROPERTIES SKIP_RETURN_CODE 77)
set_tests_properties(nv2a-vs-glsl-strips PROPERTIES ENVIRONMENT "RECOMP_STRIP_ALT_WINDING=1")
