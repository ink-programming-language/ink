if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.24)
    project(ink_runtime LANGUAGES C)
endif()

add_library(ink_runtime STATIC heap.c trap.c exit_service.c string.c float_format.c mutex.c task_runtime.c)
add_library(ink::runtime ALIAS ink_runtime)

target_compile_features(ink_runtime PUBLIC c_std_11)
set_target_properties(ink_runtime PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(ink_runtime PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../../include>")

if(MSVC)
    string(REGEX REPLACE "(^| )/RTC[1csu]+( |$)" " " CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
    set_target_properties(ink_runtime PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    target_compile_options(ink_runtime PRIVATE /W4 /utf-8)
else()
    target_compile_options(ink_runtime PRIVATE -Wall -Wextra)
endif()

if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(ink_runtime PUBLIC Threads::Threads)
endif()
