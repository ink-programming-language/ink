if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.24)
    project(ink_runtime LANGUAGES C)
endif()

set(INK_RUNTIME_SOURCES os_sync.c driver_context.c heap.c trap.c argv.c exit_service.c string.c float_format.c float_parse.c mutex.c task_executor.c task_sources.c task_group.c task_combinators.c task_callback.c task_threadpool.c task_reactor.c task_mt_executor.c generator.c pal_mem.c pal_debug.c pal_io.c pal_time.c pal_fs.c pal_env.c pal_proc.c pal_sync.c pal_net.c pal_math.c pal_rand.c pal_ffi.c pal_unicode.c)

function(ink_configure_runtime_target TargetName ForceTargetCrt)
    target_compile_features("${TargetName}" PUBLIC c_std_11)
    set_target_properties("${TargetName}" PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    target_include_directories("${TargetName}" PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../../include>")

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions("${TargetName}" PRIVATE _GNU_SOURCE _FILE_OFFSET_BITS=64)
    elseif(APPLE)
        target_compile_definitions("${TargetName}" PRIVATE _DARWIN_C_SOURCE)
    endif()

    if(MSVC)
        if(ForceTargetCrt)
            set_target_properties("${TargetName}" PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
        endif()
        target_compile_options("${TargetName}" PRIVATE /W4 /utf-8 /Gy /Gw)
    else()
        target_compile_options("${TargetName}" PRIVATE -Wall -Wextra -fno-math-errno -ffunction-sections -fdata-sections)
    endif()

    if(NOT WIN32)
        set_target_properties("${TargetName}" PROPERTIES POSITION_INDEPENDENT_CODE ON)
        find_package(Threads REQUIRED)
        target_link_libraries("${TargetName}" PUBLIC Threads::Threads m ${CMAKE_DL_LIBS})
    endif()
endfunction()

if(MSVC)
    string(REGEX REPLACE "(^| )/RTC[1csu]+( |$)" " " CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
endif()

# Target-delivery runtime archive (always release CRT /MD on MSVC for AOT sysroot linking).
add_library(ink_runtime STATIC ${INK_RUNTIME_SOURCES})
add_library(ink::runtime ALIAS ink_runtime)
ink_configure_runtime_target(ink_runtime ON)

# Host-linked runtime archive (matches host CMake CRT for in-process loader and runtime unit tests).
add_library(ink_runtime_host STATIC ${INK_RUNTIME_SOURCES})
add_library(ink::runtime_host ALIAS ink_runtime_host)
ink_configure_runtime_target(ink_runtime_host OFF)

include(GNUInstallDirs)
install(TARGETS ink_runtime ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT ink)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/runtime.h" "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/coroutine_abi.def" "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/runtime_api.def" "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/task_api.def" "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/pal_api.def" "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/math_ops.def" "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/trap_event.h" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/ink/runtime" COMPONENT ink)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/core/support/trap_codes.def" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/ink/core/support" COMPONENT ink)

if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../../std/" DESTINATION "${CMAKE_INSTALL_DATADIR}/ink/std" COMPONENT ink FILES_MATCHING PATTERN "*.ink" PATTERN "std_build_manifest.json")
endif()
