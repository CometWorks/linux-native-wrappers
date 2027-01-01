cmake_minimum_required(VERSION 3.13)

project(NativeWrappers VERSION 1.0.3 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The Win32 and CRT shims are ms_abi functions, where RDI and RSI are
# callee-saved. GCC 12 and 13 assume that the traditional TLS access sequence
# (`lea sym@tlsld(%rip), %rdi; call __tls_get_addr`) preserves both registers,
# although the lea itself overwrites RDI. Any thread_local access in a shim
# while RDI or RSI holds a live value is therefore miscompiled at -O1 and
# above; the CRT qsort bridge and the inlined std::call_once in CreateEventW
# were two such cases. TLS descriptors resolve thread-local addresses through
# a call that preserves every register except RAX and never use
# __tls_get_addr, which avoids the problem for every present and future shim.
# The tls_dialect and ms_abi_tls tests fail if this flag is dropped.
add_compile_options(-mtls-dialect=gnu2)
# Retain DWARF at the existing Release optimization level. Packaging moves it to a symbols archive.
add_compile_options("$<$<CONFIG:Release>:-g>")
add_link_options(-Wl,--build-id=sha1)

# Define source files
set(SOURCES
        src/support.cpp
        src/pe_loader.cpp
        src/pe_sidecar.cpp
        src/winlibs.cpp
        src/cpu_features.cpp
        src/dll_loader.cpp
)

# Include directories
include_directories(src)

# Wrapper libraries
add_library(
        RecastDetour
        SHARED
        ${SOURCES}
        src/RecastDetour.cpp
)

add_library(
        Havok
        SHARED
        ${SOURCES}
        src/Havok.cpp
)

set_target_properties(RecastDetour PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

add_library(
        VRageNative
        SHARED
        ${SOURCES}
        src/VRageNative.cpp
)

set_target_properties(Havok PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

set_target_properties(VRageNative PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

add_library(
        D3DCompiler
        SHARED
        ${SOURCES}
        src/D3DCompiler.cpp
)

add_library(
        KytheraV2
        SHARED
        ${SOURCES}
        src/KytheraV2.cpp
)

add_library(
        PlatformWindows
        SHARED
        src/PlatformWindows.cpp
)

add_library(
        Slug
        SHARED
        ${SOURCES}
        src/Slug.cpp
)

add_library(
        Physics
        SHARED
        ${SOURCES}
        src/Physics.cpp
)

add_library(
        Voxels
        SHARED
        ${SOURCES}
        src/Voxels.cpp
)

set_target_properties(D3DCompiler PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

set_target_properties(KytheraV2 PROPERTIES
        OUTPUT_NAME "VRage.KytheraV2.Native"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

set_target_properties(PlatformWindows PROPERTIES
        OUTPUT_NAME "VRage.Platform.Windows.Native"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

set_target_properties(Slug PROPERTIES
        OUTPUT_NAME "VRage.Slug.Native"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

set_target_properties(Physics PROPERTIES
        OUTPUT_NAME "VRage.Physics.Native"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

set_target_properties(Voxels PROPERTIES
        OUTPUT_NAME "VRage.Voxels.Native"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

# Link libraries (if any)
target_link_libraries(RecastDetour PRIVATE c ${CMAKE_DL_LIBS})
target_link_libraries(Havok PRIVATE c ${CMAKE_DL_LIBS})
target_link_libraries(VRageNative PRIVATE c ${CMAKE_DL_LIBS})
target_link_libraries(D3DCompiler PRIVATE c ${CMAKE_DL_LIBS})
target_link_libraries(KytheraV2 PRIVATE c ${CMAKE_DL_LIBS})
target_link_libraries(PlatformWindows PRIVATE c)
target_link_libraries(Slug PRIVATE c ${CMAKE_DL_LIBS})
target_link_options(Slug PRIVATE -Wl,--hash-style=sysv)
add_custom_command(TARGET Slug POST_BUILD
        COMMAND python3 "${CMAKE_SOURCE_DIR}/tools/rename_slug_exports.py" "$<TARGET_FILE:Slug>"
)
target_link_libraries(Physics PRIVATE c ${CMAKE_DL_LIBS})
target_link_options(Physics PRIVATE -Wl,--hash-style=sysv)
add_custom_command(TARGET Physics POST_BUILD
        COMMAND python3 "${CMAKE_SOURCE_DIR}/tools/rename_physics_exports.py"
                "$<TARGET_FILE:Physics>" "${CMAKE_SOURCE_DIR}/src/Physics.exports"
)
target_link_libraries(Voxels PRIVATE c ${CMAKE_DL_LIBS})

# Compiler flags
#-Werror -Wextra
target_compile_options(RecastDetour PRIVATE -Wall -fpermissive -fPIC)
target_compile_options(Havok PRIVATE -Wall -fpermissive -fPIC)
target_compile_options(VRageNative PRIVATE -Wall -fpermissive -fPIC)
target_compile_options(D3DCompiler PRIVATE -Wall -fpermissive -fPIC)
target_compile_options(KytheraV2 PRIVATE -Wall -fpermissive -fPIC)
target_compile_options(PlatformWindows PRIVATE -Wall -fpermissive -fPIC)
# Physics and Slug export MSVC-decorated names. At -O2 and above GCC splits
# cold paths into a separate section and appends `.cold` to the mangled symbol
# name, producing identifiers such as
# `??0AppliedImpulses$hknpConstraintData$$QEAA$AEBU01$$Z.cold` that the GNU
# assembler cannot parse. Keeping the blocks together avoids the `.cold`
# symbols entirely, so these targets build in every configuration.
target_compile_options(Slug PRIVATE -Wall -fpermissive -fPIC -fno-reorder-blocks-and-partition)
target_compile_options(Physics PRIVATE -Wall -fpermissive -fPIC -fno-reorder-blocks-and-partition)
target_compile_options(Voxels PRIVATE -Wall -fpermissive -fPIC)

# NVIDIA wrappers for SE2, native libraries in place of NvApiWrapper.dll and
# NvNgxWrapper.dll rather than PE-loader shims. NvApiWrapper only needs NVML at
# run time. NvNgxWrapper needs the NVIDIA NGX SDK and the Vulkan headers at build
# time, which tools/fetch_dlss_sdk.sh fetches; neither is committed here.
add_library(
        NvApiWrapper
        SHARED
        src/NvApiWrapper.cpp
)
set_target_properties(NvApiWrapper PROPERTIES
        CXX_VISIBILITY_PRESET hidden
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)
target_link_libraries(NvApiWrapper PRIVATE ${CMAKE_DL_LIBS})
target_compile_options(NvApiWrapper PRIVATE -Wall -Wextra -fPIC)
target_link_options(NvApiWrapper PRIVATE -Wl,--no-undefined)

set(DLSS_SDK "" CACHE PATH "NVIDIA DLSS SDK with include/ and lib/Linux_x86_64/ (tools/fetch_dlss_sdk.sh)")
set(VULKAN_HEADERS "" CACHE PATH "Khronos Vulkan-Headers checkout (tools/fetch_dlss_sdk.sh)")
if(DLSS_SDK OR VULKAN_HEADERS)
    if(NOT EXISTS "${DLSS_SDK}/include/nvsdk_ngx_vk.h"
            OR NOT EXISTS "${DLSS_SDK}/lib/Linux_x86_64/libnvsdk_ngx.a"
            OR NOT EXISTS "${VULKAN_HEADERS}/include/vulkan/vulkan.h")
        message(FATAL_ERROR "DLSS_SDK and VULKAN_HEADERS must both point at a tools/fetch_dlss_sdk.sh fetch")
    endif()
    find_package(Threads REQUIRED)
    add_library(
            NvNgxWrapper
            SHARED
            src/NvNgxWrapper.cpp
    )
    set_target_properties(NvNgxWrapper PROPERTIES
            CXX_VISIBILITY_PRESET hidden
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    target_include_directories(NvNgxWrapper SYSTEM PRIVATE
            "${DLSS_SDK}/include" "${VULKAN_HEADERS}/include")
    target_link_libraries(NvNgxWrapper PRIVATE
            "${DLSS_SDK}/lib/Linux_x86_64/libnvsdk_ngx.a" ${CMAKE_DL_LIBS} Threads::Threads)
    target_compile_options(NvNgxWrapper PRIVATE -Wall -Wextra -Wno-missing-field-initializers -fPIC)
    # Only the NvNgxWrapper.dll entry points are exported, not the NGX SDK's own symbols.
    target_link_options(NvNgxWrapper PRIVATE -Wl,--exclude-libs,ALL -Wl,--no-undefined)
    # Shipped beside the library, as the NVIDIA RTX SDKs License requires.
    configure_file("${DLSS_SDK}/LICENSE.txt" "${CMAKE_BINARY_DIR}/NVIDIA-RTX-SDK-LICENSE.txt" COPYONLY)
else()
    message(STATUS "DLSS_SDK is not set; libNvNgxWrapper.so will not be built")
endif()

add_executable(generate_pe_sidecar
        src/pe_sidecar.cpp
        tools/generate_pe_sidecar.cpp)
target_compile_options(generate_pe_sidecar PRIVATE -Wall)

add_executable(d3dcompiler_tool
        tools/d3dcompiler_tool.cpp)
target_link_libraries(d3dcompiler_tool PRIVATE D3DCompiler)
target_compile_options(d3dcompiler_tool PRIVATE -Wall)

set(BIN64 "" CACHE PATH "Space Engineers 1 Bin64 directory")
set(GAME2 "" CACHE PATH "Space Engineers 2 Game2 directory")

include(CTest)
if(BUILD_TESTING)
    find_program(PYTHON3_EXECUTABLE python3)
    if(NOT PYTHON3_EXECUTABLE)
        message(FATAL_ERROR "python3 is required for generator tests")
    endif()

    add_test(NAME se1_generators
            COMMAND ${PYTHON3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/se1_generators.py)
    add_test(NAME se2_generators
            COMMAND ${PYTHON3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/se2_generators.py)
    add_test(NAME package_symbols
            COMMAND ${PYTHON3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/package_symbols.py)

    find_package(Threads REQUIRED)
    add_executable(crt_qsort_test tests/crt_qsort.cpp)
    target_link_libraries(crt_qsort_test PRIVATE Havok Threads::Threads)
    add_test(NAME crt_qsort COMMAND crt_qsort_test)
    set_tests_properties(crt_qsort PROPERTIES TIMEOUT 10)

    # The shared sources built like a wrapper library, plus the test-only hooks
    # of NATIVE_WRAPPERS_TESTING. Built into build/tests/, so the release
    # packaging and the build/*.so deploy globs skip it.
    add_library(NativeWrappersTesting SHARED ${SOURCES})
    target_compile_definitions(NativeWrappersTesting PUBLIC NATIVE_WRAPPERS_TESTING)
    target_compile_options(NativeWrappersTesting PRIVATE -Wall -fpermissive -fPIC)
    target_link_libraries(NativeWrappersTesting PRIVATE c ${CMAKE_DL_LIBS})
    set_target_properties(NativeWrappersTesting PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

    add_executable(thread_id_dll_attach_test tests/thread_id_dll_attach.cpp)
    target_link_libraries(thread_id_dll_attach_test PRIVATE NativeWrappersTesting)
    target_compile_options(thread_id_dll_attach_test PRIVATE -Wall -fpermissive)
    add_test(NAME thread_id_dll_attach COMMAND thread_id_dll_attach_test)
    set_tests_properties(thread_id_dll_attach PROPERTIES TIMEOUT 5)

    add_executable(tls_index_test tests/tls_index.cpp)
    target_link_libraries(tls_index_test PRIVATE NativeWrappersTesting Threads::Threads)
    target_compile_options(tls_index_test PRIVATE -Wall -fpermissive)
    add_test(NAME tls_index COMMAND tls_index_test)
    set_tests_properties(tls_index PROPERTIES TIMEOUT 60)

    # Loads two wrapper libraries with their own TEBs. The executable's getauxval
    # and syscall have to be found before glibc's, hence the exports.
    add_executable(gs_base_test tests/gs_base.cpp)
    set_target_properties(gs_base_test PROPERTIES ENABLE_EXPORTS ON)
    target_link_libraries(gs_base_test PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
    target_compile_options(gs_base_test PRIVATE -Wall)
    foreach(mode IN ITEMS fsgsbase no-fsgsbase)
        add_test(NAME gs_base_${mode}
                COMMAND gs_base_test ${mode} $<TARGET_FILE:Havok> $<TARGET_FILE:VRageNative>)
        # With each TEB in a mapping of its own, GS on a freed one faults.
        set_tests_properties(gs_base_${mode} PROPERTIES
                TIMEOUT 60
                ENVIRONMENT "GLIBC_TUNABLES=glibc.malloc.mmap_threshold=4096")
    endforeach()

    # Links the shared library instead of recompiling the sources. Only the
    # shared-library build uses dynamic TLS, so only it can show TLS related
    # miscompilation.
    add_executable(windows_memory_test tests/windows_memory.cpp)
    target_link_libraries(windows_memory_test PRIVATE Havok)
    target_compile_options(windows_memory_test PRIVATE -Wall -fpermissive)
    add_test(NAME windows_memory COMMAND windows_memory_test)
    set_tests_properties(windows_memory PROPERTIES
            TIMEOUT 60
            ENVIRONMENT "ASAN_OPTIONS=allocator_may_return_null=1:handle_segv=0")

    # NvNgxWrapper has no ms_abi code, and the NGX SDK it links was built with the
    # traditional TLS dialect, so it is not checked.
    set(WRAPPER_LIBRARY_FILES "")
    foreach(wrapper IN ITEMS RecastDetour Havok VRageNative D3DCompiler KytheraV2
            PlatformWindows Slug Physics Voxels NvApiWrapper)
        list(APPEND WRAPPER_LIBRARY_FILES "$<TARGET_FILE:${wrapper}>")
    endforeach()
    add_test(NAME tls_dialect
            COMMAND ${PYTHON3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/tls_dialect.py
                    ${WRAPPER_LIBRARY_FILES})

    add_executable(ntsync_init_test tests/ntsync_init.cpp)
    target_link_libraries(ntsync_init_test PRIVATE Havok)
    target_compile_options(ntsync_init_test PRIVATE -Wall)
    add_test(NAME ntsync_init_event COMMAND ntsync_init_test event)
    add_test(NAME ntsync_init_semaphore COMMAND ntsync_init_test semaphore)
    set_tests_properties(ntsync_init_event ntsync_init_semaphore PROPERTIES TIMEOUT 10)

    add_library(ms_abi_tls_probe SHARED tests/ms_abi_tls_probe.cpp)
    target_compile_options(ms_abi_tls_probe PRIVATE -Wall -fPIC)
    add_executable(ms_abi_tls_test tests/ms_abi_tls.cpp)
    target_link_libraries(ms_abi_tls_test PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
    add_test(NAME ms_abi_tls COMMAND ms_abi_tls_test $<TARGET_FILE:ms_abi_tls_probe>)
    # The tiny probe otherwise fits glibc's optional static TLS allocation,
    # bypassing the dynamic resolver even when called from fresh threads.
    set_tests_properties(ms_abi_tls PROPERTIES
            TIMEOUT 30
            ENVIRONMENT "GLIBC_TUNABLES=glibc.rtld.optional_static_tls=0")

    # Without an NVIDIA GPU, as in CI, this covers the paths that must fail cleanly.
    add_executable(nvidia_wrappers_test tests/nvidia_wrappers.cpp)
    target_link_libraries(nvidia_wrappers_test PRIVATE ${CMAKE_DL_LIBS})
    target_compile_options(nvidia_wrappers_test PRIVATE -Wall)
    if(TARGET NvNgxWrapper)
        add_test(NAME nvidia_wrappers
                COMMAND nvidia_wrappers_test $<TARGET_FILE:NvApiWrapper> $<TARGET_FILE:NvNgxWrapper>)
    else()
        add_test(NAME nvidia_wrappers COMMAND nvidia_wrappers_test $<TARGET_FILE:NvApiWrapper>)
    endif()
    set_tests_properties(nvidia_wrappers PROPERTIES TIMEOUT 30)

    if(BIN64 AND EXISTS "${BIN64}/d3dcompiler_47.dll")
        add_test(NAME d3dcompiler_preprocess
                COMMAND ${PYTHON3_EXECUTABLE}
                        ${CMAKE_SOURCE_DIR}/tests/d3dcompiler_preprocess.py
                        "$<TARGET_FILE:d3dcompiler_tool>"
                        "${BIN64}/d3dcompiler_47.dll")
        set_tests_properties(d3dcompiler_preprocess PROPERTIES TIMEOUT 60)

        add_test(NAME d3dcompiler_diagnostics
                COMMAND ${PYTHON3_EXECUTABLE}
                        ${CMAKE_SOURCE_DIR}/tests/d3dcompiler_diagnostics.py
                        "$<TARGET_FILE:d3dcompiler_tool>"
                        "${BIN64}/d3dcompiler_47.dll")
        set_tests_properties(d3dcompiler_diagnostics PROPERTIES TIMEOUT 60)

        add_executable(d3dcompiler_forward_include_test tests/d3dcompiler_forward_include.cpp)
        target_link_libraries(d3dcompiler_forward_include_test PRIVATE D3DCompiler)
        add_test(NAME d3dcompiler_forward_include
                COMMAND d3dcompiler_forward_include_test "${BIN64}/d3dcompiler_47.dll")
        set_tests_properties(d3dcompiler_forward_include PROPERTIES TIMEOUT 60)

        # Game 1.211.017's compiler has version 2 unwind info (epilog codes)
        add_test(NAME pe_sidecar_d3dcompiler
                COMMAND generate_pe_sidecar
                        "${BIN64}/d3dcompiler_47.dll"
                        "${CMAKE_BINARY_DIR}/generated-d3dcompiler_47.dll")
    endif()

    if(BIN64 AND EXISTS "${BIN64}/RecastDetour.dll")
        add_executable(recast_detour_test tests/recast_detour.cpp)
        target_link_libraries(recast_detour_test PRIVATE RecastDetour)
        add_test(NAME recast_detour
                COMMAND recast_detour_test "${BIN64}/RecastDetour.dll")
        set_tests_properties(recast_detour PROPERTIES TIMEOUT 120)
    endif()

    if(BIN64 AND EXISTS "${BIN64}/Havok.dll")
        add_test(NAME pe_sidecar_generation
                COMMAND generate_pe_sidecar
                        "${BIN64}/Havok.dll"
                        "${CMAKE_BINARY_DIR}/generated-Havok.dll")
        add_executable(havok_crash_test tests/havok_crash.cpp)
        target_link_libraries(havok_crash_test PRIVATE Havok)
        add_test(NAME havok_unwind
                COMMAND havok_crash_test "${BIN64}/Havok.dll" --trace)
        set_tests_properties(havok_unwind PROPERTIES
                PASS_REGULAR_EXPRESSION "HkShape_CastRayCollectSingleHit")

        add_executable(havok_memory_test tests/havok_memory.cpp)
        target_link_libraries(havok_memory_test PRIVATE Havok)
        add_test(NAME havok_memory
                COMMAND havok_memory_test
                        "${BIN64}/Havok.dll"
                        "${CMAKE_BINARY_DIR}/havok-memory-Havok.dll")
        set_tests_properties(havok_memory PROPERTIES
                TIMEOUT 120
                FAIL_REGULAR_EXPRESSION "duplicate free suppressed")

        add_executable(havok_endofstep_test tests/havok_endofstep.cpp)
        target_link_libraries(havok_endofstep_test PRIVATE Havok ${CMAKE_DL_LIBS})
        # Without the fix the oracle must catch the dangling contact manager; the
        # harness exits with 1 then, so the pass condition is its VIOLATION report.
        add_test(NAME havok_endofstep_detects
                COMMAND havok_endofstep_test
                        "${BIN64}/Havok.dll"
                        "${CMAKE_BINARY_DIR}/havok-endofstep-Havok.dll"
                        dispose-first --steps 2000 --report 0)
        set_tests_properties(havok_endofstep_detects PROPERTIES
                TIMEOUT 120
                PASS_REGULAR_EXPRESSION "VIOLATION")
        add_test(NAME havok_endofstep
                COMMAND havok_endofstep_test
                        "${BIN64}/Havok.dll"
                        "${CMAKE_BINARY_DIR}/havok-endofstep-Havok.dll"
                        mixed --steps 3000 --report 0 --fix)
        set_tests_properties(havok_endofstep PROPERTIES
                TIMEOUT 300)
    endif()

    if(GAME2 AND EXISTS "${GAME2}/VRage.Physics.Native.dll")
        add_executable(physics_init_test tests/physics_init.cpp)
        target_link_libraries(physics_init_test PRIVATE Physics)
        add_test(NAME physics_init
                COMMAND physics_init_test
                        "${GAME2}/VRage.Physics.Native.dll"
                        "${CMAKE_BINARY_DIR}/physics-VRage.Physics.Native.dll")
        set_tests_properties(physics_init PROPERTIES TIMEOUT 120)
    endif()

    if(GAME2 AND EXISTS "${GAME2}/VRage.Voxels.Native.dll"
            AND EXISTS "${GAME2}/VRage.Slug.Native.dll")
        # Opens both wrappers with dlopen, as the game does, instead of
        # linking them: their exports, Init among them, have the same names.
        add_executable(voxels_teb_test tests/voxels_teb.cpp)
        target_link_libraries(voxels_teb_test PRIVATE ${CMAKE_DL_LIBS})
        add_dependencies(voxels_teb_test Voxels Slug)
        add_test(NAME voxels_teb
                COMMAND voxels_teb_test
                        "$<TARGET_FILE:Voxels>"
                        "$<TARGET_FILE:Slug>"
                        "${GAME2}/VRage.Voxels.Native.dll"
                        "${GAME2}/VRage.Slug.Native.dll"
                        "${CMAKE_BINARY_DIR}/voxels-teb-sidecars")
        set_tests_properties(voxels_teb PROPERTIES TIMEOUT 120)
    endif()

    if(GAME2 AND EXISTS "${GAME2}/VRage.KytheraV2.Native.dll")
        add_executable(kythera_lifecycle_test tests/kythera_lifecycle.cpp)
        target_link_libraries(kythera_lifecycle_test PRIVATE KytheraV2 Threads::Threads)
        add_test(NAME kythera_lifecycle
                COMMAND kythera_lifecycle_test
                        "${GAME2}/VRage.KytheraV2.Native.dll"
                        "${CMAKE_BINARY_DIR}/kythera-sidecars/VRage.KytheraV2.Native.dll")
        set_tests_properties(kythera_lifecycle PROPERTIES
                TIMEOUT 120
                FAIL_REGULAR_EXPRESSION "Unknown symbol|Ordinal import not supported")
    endif()
endif()
