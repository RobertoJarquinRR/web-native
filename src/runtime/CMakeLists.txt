cmake_minimum_required(VERSION 3.20)
project(webnative_r2 LANGUAGES C CXX)

# clang-cl parses C23 (CMake emits -clang:-std=c23 for it); MSVC's C compiler
# stops at C17, so the standard follows the toolchain instead of being fixed.
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    set(CMAKE_C_STANDARD 23)
else()
    set(CMAKE_C_STANDARD 17)
endif()
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(WN_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
get_filename_component(WN_WGPU_DIR "${WN_REPO_ROOT}/third_party/wgpu-native" ABSOLUTE)
set(WN_GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/generated" CACHE PATH "directory with builtin_blob.h")

option(WN_WGPU "Build the wgpu-native renderer backend" ON)

# E5a: the product path runs one media thread per session. Direct suite builds
# (tools/wn_cli/suites.py) leave this undefined, which keeps the deterministic
# inline loop as the test default; tests can opt in at runtime.
option(WN_MEDIA_THREADS "one media thread per session (production)" ON)

# Media Foundation is the first real decoder on Windows. It is a built-in
# provider, not a link-time dependency of the core; media_null stays the
# fallback when this is OFF or when the OS cannot open the file.
if(WIN32)
    option(WN_MEDIA_MF "build the Media Foundation video provider" ON)
else()
    option(WN_MEDIA_MF "build the Media Foundation video provider" OFF)
endif()

if(WN_MEDIA_THREADS)
    set(WN_MEDIA_THREADS_DEFINE WN_MEDIA_THREADS=1)
else()
    set(WN_MEDIA_THREADS_DEFINE WN_MEDIA_THREADS=0)
endif()

if(WN_WGPU)
    set(WN_WGPU_DEFINE WN_WGPU=1)
else()
    set(WN_WGPU_DEFINE WN_WGPU=0)
endif()

# Single source manifest shared with tools/wn_cli/suites.py. Groups are
# repository-relative and explicit (no globs), so a new file must be declared.
set(WN_SOURCES_MANIFEST "${WN_REPO_ROOT}/tools/sources.json")
if(NOT EXISTS "${WN_SOURCES_MANIFEST}")
    message(FATAL_ERROR "source manifest not found: ${WN_SOURCES_MANIFEST}")
endif()
file(READ "${WN_SOURCES_MANIFEST}" WN_SOURCES_JSON)

# wn_manifest_group(<out> <group>): absolute paths of one manifest group.
function(wn_manifest_group out_var group_name)
    string(JSON entry_count ERROR_VARIABLE json_error LENGTH
        "${WN_SOURCES_JSON}" groups "${group_name}")
    if(json_error)
        message(FATAL_ERROR "tools/sources.json: unknown group '${group_name}'")
    endif()
    set(entries)
    if(entry_count GREATER 0)
        math(EXPR last "${entry_count} - 1")
        foreach(index RANGE ${last})
            string(JSON entry GET "${WN_SOURCES_JSON}" groups "${group_name}" ${index})
            if(NOT EXISTS "${WN_REPO_ROOT}/${entry}")
                message(FATAL_ERROR "tools/sources.json: group '${group_name}' "
                    "lists a missing file: ${entry}")
            endif()
            list(APPEND entries "${WN_REPO_ROOT}/${entry}")
        endforeach()
    endif()
    set(${out_var} "${entries}" PARENT_SCOPE)
endfunction()

# wn_manifest_set(<out> <set>): every group of one set, in set order.
function(wn_manifest_set out_var set_name)
    string(JSON group_count ERROR_VARIABLE json_error LENGTH
        "${WN_SOURCES_JSON}" sets "${set_name}")
    if(json_error)
        message(FATAL_ERROR "tools/sources.json: unknown set '${set_name}'")
    endif()
    set(entries)
    if(group_count GREATER 0)
        math(EXPR last "${group_count} - 1")
        foreach(index RANGE ${last})
            string(JSON group_name GET "${WN_SOURCES_JSON}" sets "${set_name}" ${index})
            wn_manifest_group(group_entries "${group_name}")
            list(APPEND entries ${group_entries})
        endforeach()
    endif()
    set(${out_var} "${entries}" PARENT_SCOPE)
endfunction()

wn_manifest_set(WN_ENGINE_SOURCES "engine")
if(WN_WGPU)
    wn_manifest_group(WN_WGPU_SOURCES "renderer_wgpu")
else()
    wn_manifest_group(WN_WGPU_SOURCES "renderer_wgpu_stub")
endif()
set(WN_RUNTIME_SOURCES ${WN_ENGINE_SOURCES} ${WN_WGPU_SOURCES})

if(WN_MEDIA_MF)
    wn_manifest_group(WN_MEDIA_MF_SOURCES "media_mf")
    list(APPEND WN_RUNTIME_SOURCES ${WN_MEDIA_MF_SOURCES})
    set(WN_MEDIA_MF_DEFINE WN_MEDIA_MF=1)
else()
    set(WN_MEDIA_MF_DEFINE WN_MEDIA_MF=0)
endif()

add_library(wn_runtime_obj OBJECT ${WN_RUNTIME_SOURCES})

target_include_directories(wn_runtime_obj PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${WN_REPO_ROOT}/include"
    "${WN_GENERATED_DIR}"
)

if(WN_WGPU)
    target_include_directories(wn_runtime_obj PUBLIC "${WN_WGPU_DIR}/include")
endif()

target_compile_definitions(wn_runtime_obj PUBLIC
    WN_STATIC
    ${WN_WGPU_DEFINE}
    ${WN_MEDIA_THREADS_DEFINE}
    ${WN_MEDIA_MF_DEFINE}
    $<$<BOOL:${MSVC}>:_CRT_SECURE_NO_WARNINGS>
)

if(MSVC)
    target_compile_options(wn_runtime_obj PRIVATE /W3)

    # The D3D11 backend keeps its /W4 /WX contract after the module split.
    wn_manifest_group(WN_RENDERER_D3D11_SOURCES "renderer_d3d11")
    set_source_files_properties(${WN_RENDERER_D3D11_SOURCES} PROPERTIES
        COMPILE_OPTIONS "/W4;/WX"
    )
endif()

set(WN_LINK_LIBS
    d3d11
    dxgi
    d3dcompiler
    windowscodecs
    ole32
    user32
    gdi32
    dwrite
    imm32
)

if(WN_MEDIA_MF)
    list(APPEND WN_LINK_LIBS mfplat mfreadwrite mfuuid)
endif()

if(WN_WGPU)
    list(APPEND WN_LINK_LIBS "${WN_WGPU_DIR}/lib/wgpu_native.dll.lib")
endif()

add_library(webnative SHARED ${WN_RUNTIME_SOURCES})

target_include_directories(webnative PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${WN_REPO_ROOT}/include"
    "${WN_GENERATED_DIR}"
)

if(WN_WGPU)
    target_include_directories(webnative PRIVATE "${WN_WGPU_DIR}/include")
endif()

target_compile_definitions(webnative PRIVATE
    WN_BUILD_DLL
    ${WN_WGPU_DEFINE}
    ${WN_MEDIA_THREADS_DEFINE}
    ${WN_MEDIA_MF_DEFINE}
    $<$<BOOL:${MSVC}>:_CRT_SECURE_NO_WARNINGS>
)

if(MSVC)
    target_compile_options(webnative PRIVATE /W3)
endif()

set_target_properties(webnative PROPERTIES
    PREFIX ""
    OUTPUT_NAME "webnative"
)

target_link_libraries(webnative PRIVATE ${WN_LINK_LIBS})

wn_manifest_set(WN_TOOL_SOURCES "runtime_tools")
add_executable(runtime_r2 ${WN_TOOL_SOURCES})

add_executable(abi_smoke 
    examples/abi_smoke.c
)

add_executable(standalone
    examples/standalone.c
)

add_executable(embedded
    examples/embedded.c
)

add_executable(abi_header_check_c
    examples/abi_header_check.c
)

target_include_directories(abi_header_check_c PRIVATE "${WN_REPO_ROOT}/include")

target_compile_definitions(abi_header_check_c PRIVATE WN_STATIC)

add_executable(abi_header_check_cpp
    examples/abi_header_check.cpp
)

wn_manifest_set(WN_DUMP_SOURCES "dump")
add_executable(wnui-dump ${WN_DUMP_SOURCES})

target_include_directories(wnui-dump PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${WN_REPO_ROOT}/include"
    "${WN_GENERATED_DIR}"
)

target_compile_definitions(wnui-dump PRIVATE WN_STATIC)

target_include_directories(abi_header_check_cpp PRIVATE "${WN_REPO_ROOT}/include")

target_compile_definitions(abi_header_check_cpp PRIVATE WN_STATIC)


target_link_libraries(runtime_r2 PRIVATE
    wn_runtime_obj
    ${WN_LINK_LIBS}
)

target_link_libraries(abi_smoke PRIVATE
    wn_runtime_obj
    ${WN_LINK_LIBS}
)

target_link_libraries(standalone PRIVATE
    wn_runtime_obj
    ${WN_LINK_LIBS}
)

target_link_libraries(embedded PRIVATE
    wn_runtime_obj
    ${WN_LINK_LIBS}
)

target_link_libraries(wnui-dump PRIVATE
    wn_runtime_obj
    ${WN_LINK_LIBS}
)

if(MSVC)
    foreach(target_name IN ITEMS runtime_r2 abi_smoke standalone embedded wnui-dump)
        target_compile_options(${target_name} PRIVATE /W3)
    endforeach()
endif()

if(MSVC)
    target_compile_options(abi_header_check_c PRIVATE /W4)
    target_compile_options(abi_header_check_cpp PRIVATE /W4)
    target_compile_options(wnui-dump PRIVATE /W4 /WX)
endif()


if(WN_WGPU)
    add_custom_target(copy_wgpu_dll ALL
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${WN_WGPU_DIR}/bin/wgpu_native.dll"
            "${CMAKE_CURRENT_BINARY_DIR}/wgpu_native.dll"
        COMMENT "copying wgpu_native.dll to build directory"
    )

    foreach(target_name IN ITEMS runtime_r2 abi_smoke standalone embedded webnative wnui-dump)
        add_dependencies(${target_name} copy_wgpu_dll)
    endforeach()
else()
    # Switching an existing build dir from ON to OFF must drop the copied DLL.
    add_custom_target(remove_wgpu_dll ALL
        COMMAND ${CMAKE_COMMAND} -E rm -f
            "${CMAKE_CURRENT_BINARY_DIR}/wgpu_native.dll"
        COMMENT "removing wgpu_native.dll (WN_WGPU=OFF)"
    )

    foreach(target_name IN ITEMS runtime_r2 abi_smoke standalone embedded webnative wnui-dump)
        add_dependencies(${target_name} remove_wgpu_dll)
    endforeach()
endif()

enable_testing()
add_test(NAME abi_header_check_c COMMAND abi_header_check_c)
add_test(NAME abi_header_check_cpp COMMAND abi_header_check_cpp)
add_test(NAME abi_smoke COMMAND abi_smoke)
add_test(NAME wnui_dump_help COMMAND wnui-dump --help)