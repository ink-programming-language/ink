add_executable(ink_cli ink/main.cpp)
set_target_properties(ink_cli PROPERTIES OUTPUT_NAME "ink")
target_link_libraries(ink_cli PRIVATE ink::workspace ink::workspace_model ink::driver_options spdlog::spdlog)
ink_configure_cxx_target(ink_cli LIBRARY_WARNINGS)

add_executable(ink-fmt ink-fmt/main.cpp)
target_link_libraries(ink-fmt PRIVATE ink::fmt spdlog::spdlog)
ink_configure_cxx_target(ink-fmt LIBRARY_WARNINGS)

add_executable(ink-doc ink-doc/main.cpp)
target_link_libraries(ink-doc PRIVATE ink::docgen ink::workspace_model ink::workspace_check ink::driver_options ink::inkmeta spdlog::spdlog)
ink_configure_cxx_target(ink-doc LIBRARY_WARNINGS)

add_executable(ink-test ink-test/main.cpp)
target_link_libraries(ink-test PRIVATE ink::testing ink::workspace_model ink::driver_options spdlog::spdlog)
ink_configure_cxx_target(ink-test LIBRARY_WARNINGS)

add_executable(ink-lsp ink-lsp/main.cpp)
target_link_libraries(ink-lsp PRIVATE ink::lsp ink::ide ink::lint ink::workspace_model ink::driver_options spdlog::spdlog)
ink_configure_cxx_target(ink-lsp LIBRARY_WARNINGS)

add_executable(ink-lint ink-lint/main.cpp)
target_link_libraries(ink-lint PRIVATE ink::lint ink::workspace_model ink::workspace_check ink::driver_options spdlog::spdlog)
ink_configure_cxx_target(ink-lint LIBRARY_WARNINGS)

add_executable(ink-ffi ink-ffi/main.cpp)
target_link_libraries(ink-ffi PRIVATE ink::ffigen ink::inkmeta ink::driver_options spdlog::spdlog)
ink_configure_cxx_target(ink-ffi LIBRARY_WARNINGS)
if(INK_ENABLE_CLANG_IMPORT AND WIN32 AND TARGET libclang)
    add_custom_command(TARGET ink-ffi POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:libclang>" "$<TARGET_FILE_DIR:ink-ffi>" VERBATIM)
endif()

add_executable(inkup inkup/main.cpp)
target_link_libraries(inkup PRIVATE ink::toolchain_mgr spdlog::spdlog)
ink_configure_cxx_target(inkup LIBRARY_WARNINGS)

add_executable(inkc inkc/main.cpp)
target_link_libraries(inkc PRIVATE ink::driver spdlog::spdlog)
ink_configure_cxx_target(inkc LIBRARY_WARNINGS)

add_executable(ink-meta ink-meta/main.cpp)
target_link_libraries(ink-meta PRIVATE ink::inspect ink::driver_options ink::inkmeta ink::demangle spdlog::spdlog)
ink_configure_cxx_target(ink-meta LIBRARY_WARNINGS)

add_executable(ink-demangle ink-demangle/main.cpp)
target_link_libraries(ink-demangle PRIVATE ink::inspect ink::demangle ink::inkmeta spdlog::spdlog)
ink_configure_cxx_target(ink-demangle LIBRARY_WARNINGS)

add_executable(ink-link ink-link/main.cpp)
target_link_libraries(ink-link PRIVATE ink::driver ink::driver_options spdlog::spdlog)
ink_configure_cxx_target(ink-link LIBRARY_WARNINGS)

add_executable(ink-std-build ink-std-build/main.cpp)
target_link_libraries(ink-std-build PRIVATE ink::driver ink::driver_options ink::inkmeta ink::llvm LLVMSupport spdlog::spdlog)
ink_configure_cxx_target(ink-std-build LIBRARY_WARNINGS)

if(INK_ENABLE_LLD)
    add_executable(ink-lld-worker ink-lld-worker/main.cpp)
    target_link_libraries(ink-lld-worker PRIVATE ink::core ink::llvm lldCommon lldCOFF lldELF lldMachO spdlog::spdlog)
    target_include_directories(ink-lld-worker SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/src/third_party/llvm/lld/include" "${PROJECT_BINARY_DIR}/third_party/llvm/tools/lld/include")
    ink_configure_cxx_target(ink-lld-worker LIBRARY_WARNINGS)
endif()
