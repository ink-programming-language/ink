# Use the bundled LLVM host tool, including the native tool chosen by a cross build.
set(INK_DRIVER_OPTIONS_INC "${CMAKE_CURRENT_BINARY_DIR}/driver_options.inc")
set(INK_OPTIONS_TD "${CMAKE_CURRENT_SOURCE_DIR}/driver/options.td")
set(INK_LLVM_INCLUDE "${PROJECT_SOURCE_DIR}/src/third_party/llvm/llvm/include")
get_directory_property(INK_TABLEGEN DIRECTORY "${PROJECT_SOURCE_DIR}/src/third_party/llvm/llvm" DEFINITION LLVM_TABLEGEN_EXE)
get_directory_property(INK_TABLEGEN_TARGET DIRECTORY "${PROJECT_SOURCE_DIR}/src/third_party/llvm/llvm" DEFINITION LLVM_TABLEGEN_TARGET)
add_custom_command(OUTPUT "${INK_DRIVER_OPTIONS_INC}" COMMAND "${INK_TABLEGEN}" -gen-opt-parser-defs -I "${INK_LLVM_INCLUDE}" "${INK_OPTIONS_TD}" -o "${INK_DRIVER_OPTIONS_INC}" DEPENDS ${INK_TABLEGEN_TARGET} "${INK_TABLEGEN}" "${INK_OPTIONS_TD}" "${INK_LLVM_INCLUDE}/llvm/Option/OptParser.td" VERBATIM)

set(INK_FRONTEND_BOUNDARIES_JSON "${PROJECT_SOURCE_DIR}/cmake/frontend_boundaries.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${INK_FRONTEND_BOUNDARIES_JSON}")
file(READ "${INK_FRONTEND_BOUNDARIES_JSON}" INK_FRONTEND_BOUNDARIES_TEXT)
string(JSON INK_DRIVER_OPTIONS_COUNT LENGTH "${INK_FRONTEND_BOUNDARIES_TEXT}" "driver_options_files")
math(EXPR INK_DRIVER_OPTIONS_LAST "${INK_DRIVER_OPTIONS_COUNT} - 1")
set(INK_DRIVER_OPTIONS_SOURCES "")
foreach(INK_DRIVER_OPTIONS_IDX RANGE 0 ${INK_DRIVER_OPTIONS_LAST})
    string(JSON INK_DRIVER_OPTIONS_ENTRY GET "${INK_FRONTEND_BOUNDARIES_TEXT}" "driver_options_files" ${INK_DRIVER_OPTIONS_IDX})
    if(INK_DRIVER_OPTIONS_ENTRY MATCHES "^toolchain/(.+\\.cpp)$")
        list(APPEND INK_DRIVER_OPTIONS_SOURCES "${CMAKE_MATCH_1}")
    endif()
endforeach()

add_library(ink_driver_options STATIC "${INK_DRIVER_OPTIONS_INC}" ${INK_DRIVER_OPTIONS_SOURCES})
add_library(ink::driver_options ALIAS ink_driver_options)

target_include_directories(ink_driver_options PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_link_libraries(ink_driver_options PUBLIC ink::core ink::target ink::codegen_options PRIVATE ink::llvm_target LLVMOption)
ink_configure_cxx_target(ink_driver_options LIBRARY_WARNINGS)
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(ink_driver_options PRIVATE /Zc:preprocessor)
endif()

add_library(ink_demangle STATIC demangle/symbol_demangler.cpp)
add_library(ink::demangle ALIAS ink_demangle)

target_include_directories(ink_demangle PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_link_libraries(ink_demangle PUBLIC ink::core)
ink_configure_cxx_target(ink_demangle LIBRARY_WARNINGS)

add_library(ink_inspect STATIC inspect/hir_printer.cpp)
add_library(ink::inspect ALIAS ink_inspect)

target_include_directories(ink_inspect PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_link_libraries(ink_inspect PUBLIC ink::core ink::hir ink::sema)
ink_configure_cxx_target(ink_inspect LIBRARY_WARNINGS)

add_library(ink_driver STATIC driver/artifact_writer.cpp driver/source_reader.cpp driver/ui_verifier.cpp driver/compiler_driver.cpp)
add_library(ink::driver ALIAS ink_driver)

target_include_directories(ink_driver PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_link_libraries(ink_driver PUBLIC ink::core ink::frontend ink::inkmeta ink::driver_options PRIVATE ink::sema ink::inspect ink::codegen)
ink_configure_cxx_target(ink_driver LIBRARY_WARNINGS)
