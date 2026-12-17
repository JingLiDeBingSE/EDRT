cmake_minimum_required(VERSION 3.24)
project(edrt LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Sources may contain non-ASCII comments; with the system code page at 936, MSVC parses them as GBK and swallows bytes unless UTF-8 is declared
if (MSVC)
    add_compile_options(/utf-8)
endif()

add_library(edrt_core STATIC
    addon/src/hash.cpp
    addon/src/camera.cpp
    addon/src/blur_params.cpp
    addon/src/velocity.cpp
    addon/src/scene_target.cpp
    addon/src/stamp.cpp
)
target_include_directories(edrt_core PUBLIC addon/include)

enable_testing()

add_executable(edrt_tests
    tests/test_main.cpp
    tests/test_hash.cpp
    tests/test_camera.cpp
    tests/test_blur_params.cpp
    tests/test_velocity.cpp
    tests/test_scene_target.cpp
)
target_link_libraries(edrt_tests PRIVATE edrt_core)
target_include_directories(edrt_tests PRIVATE tests)

add_test(NAME edrt_tests COMMAND edrt_tests)

# ReShade add-on: the output name must be edrt.addon64 (ReShade scans the game directory for this suffix).
# The host only registers and forwards; all the real logic lives in edrt_logic, so what gets compiled into it stays fixed.
add_library(edrt_addon SHARED
    addon/src/main.cpp
    addon/src/log_host.cpp
    addon/src/paths_host.cpp
    addon/edrt.rc
)
set_target_properties(edrt_addon PROPERTIES
    OUTPUT_NAME edrt
    PREFIX ""
    SUFFIX ".addon64"
)
target_link_libraries(edrt_addon PRIVATE edrt_core)

# Logic module: all the real code, a regular DLL (not an add-on; the host LoadLibrary's it and looks up edrt_logic_v1),
# swapped without restarting the game. log / paths each get their own "use the host services" implementation compiled here.
add_library(edrt_logic SHARED
    addon/src/logic_main.cpp
    addon/src/log_logic.cpp
    addon/src/paths_logic.cpp
    addon/src/frame_tracking.cpp
    addon/src/camera_track.cpp
    addon/src/config.cpp
    addon/src/resources.cpp
    addon/src/passes.cpp
)
set_target_properties(edrt_logic PROPERTIES
    OUTPUT_NAME edrt_logic
    PREFIX ""
    SUFFIX ".dll"
)
# d3dcompiler_47: compiles addon/shaders/*.hlsl at runtime (the prerequisite for hot reload)
target_link_libraries(edrt_logic PRIVATE edrt_core d3dcompiler)
