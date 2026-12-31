if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.24)
    project(ink_runtime LANGUAGES C)
endif()

add_library(ink_runtime STATIC os_sync.c heap.c trap.c exit_service.c string.c float_format.c mutex.c task_executor.c task_group.c task_combinators.c task_callback.c task_threadpool.c generator.c pal_mem.c pal_debug.c pal_io.c pal_time.c pal_fs.c pal_env_proc.c pal_sync.c pal_net.c pal_math.c pal_rand.c pal_ffi.c)
add_library(ink::runtime ALIAS ink_runtime)

target_compile_features(ink_runtime PUBLIC c_std_11)
set_target_properties(ink_runtime PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(ink_runtime PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../../include>")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(ink_runtime PRIVATE _POSIX_C_SOURCE=200809L)
endif()

if(MSVC)
    string(REGEX REPLACE "(^| )/RTC[1csu]+( |$)" " " CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
    set_target_properties(ink_runtime PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    target_compile_options(ink_runtime PRIVATE /W4 /utf-8)
else()
    target_compile_options(ink_runtime PRIVATE -Wall -Wextra)
endif()

if(NOT WIN32)
    set_target_properties(ink_runtime PROPERTIES POSITION_INDEPENDENT_CODE ON)
    find_package(Threads REQUIRED)
    target_link_libraries(ink_runtime PUBLIC Threads::Threads m ${CMAKE_DL_LIBS})
endif()

include(GNUInstallDirs)
install(TARGETS ink_runtime ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" COMPONENT ink)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/runtime.h" "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/coroutine_abi.def" "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/runtime_api.def" "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/task_api.def" "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/pal_api.def" "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/runtime/trap_event.h" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/ink/runtime" COMPONENT ink)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/../../include/ink/core/support/trap_codes.def" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/ink/core/support" COMPONENT ink)

if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../../std/" DESTINATION "${CMAKE_INSTALL_DATADIR}/ink/std" COMPONENT ink FILES_MATCHING PATTERN "*.ink" PATTERN "std_build_manifest.json")
endif()
