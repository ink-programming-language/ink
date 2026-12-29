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

ink_add_library(driver_options "${INK_DRIVER_OPTIONS_INC}" ${INK_DRIVER_OPTIONS_SOURCES})
target_include_directories(ink_driver_options BEFORE PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(ink_driver_options PUBLIC ink::core ink::target ink::codegen_options PRIVATE ink::llvm_target LLVMOption)
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(ink_driver_options PRIVATE /Zc:preprocessor)
endif()

ink_add_library(demangle demangle/symbol_demangler.cpp)
target_link_libraries(ink_demangle PUBLIC ink::core)

ink_add_library(inspect inspect/hir_printer.cpp inspect/hir_snapshot.cpp inspect/meta_inspector.cpp inspect/abi_differ.cpp)
target_link_libraries(ink_inspect PUBLIC ink::core ink::hir ink::sema ink::inkmeta ink::demangle)

ink_add_library(workspace_model workspace/toml_codec.cpp workspace/json_mini.cpp workspace/manifest.cpp workspace/source_discovery.cpp workspace/lockfile.cpp workspace/workspace_model.cpp workspace/workspace_resolver.cpp workspace/http_registry_client.cpp)
target_link_libraries(ink_workspace_model PUBLIC ink::core ink::target ink::driver_options PRIVATE ink::inkmeta_container utf8proc::utf8proc)
if(WIN32)
    target_link_libraries(ink_workspace_model PRIVATE winhttp)
endif()

ink_add_library(workspace_check workspace/workspace_check.cpp)
target_link_libraries(ink_workspace_check PUBLIC ink::core ink::target ink::frontend ink::hir ink::sema ink::driver_options ink::workspace_model PRIVATE ink::inkmeta)

ink_add_library(driver driver/artifact_writer.cpp driver/source_reader.cpp driver/ui_verifier.cpp driver/native_toolchain.cpp driver/program_linker.cpp driver/compiler_driver.cpp)
target_link_libraries(ink_driver PUBLIC ink::core ink::frontend ink::inkmeta ink::driver_options PRIVATE ink::sema ink::inspect ink::demangle ink::codegen LLVMObject)

ink_add_library(workspace workspace/artifact_cache.cpp workspace/build_scheduler.cpp workspace/prebuilt_packager.cpp)
target_link_libraries(ink_workspace PUBLIC ink::core ink::target ink::driver_options ink::workspace_model ink::workspace_check ink::driver ink::codegen PRIVATE ink::inkmeta)

ink_add_library(fmt fmt/doc_ir.cpp fmt/source_formatter.cpp)
target_link_libraries(ink_fmt PUBLIC ink::core ink::target ink::frontend)

ink_add_library(docgen docgen/doc_comment.cpp docgen/doc_builder.cpp docgen/doc_renderer.cpp)
target_link_libraries(ink_docgen PUBLIC ink::core ink::target ink::frontend ink::hir ink::sema ink::inkmeta)

ink_add_library(testing testing/test_discovery.cpp testing/test_reporter.cpp testing/test_runner.cpp)
target_link_libraries(ink_testing PUBLIC ink::core ink::target ink::driver_options ink::workspace_model ink::workspace_check ink::workspace ink::docgen ink::driver ink::codegen PRIVATE ink::inkmeta)

ink_add_library(ide ide/vfs.cpp ide/analysis_host.cpp ide/ide_queries.cpp)
target_link_libraries(ink_ide PUBLIC ink::core ink::target ink::frontend ink::hir ink::sema ink::inkmeta ink::inspect ink::workspace_model ink::workspace_check ink::fmt ink::docgen)

ink_add_library(lsp lsp/coordinate_mapper.cpp lsp/transport.cpp lsp/lsp_server.cpp)
target_link_libraries(ink_lsp PUBLIC ink::core ink::ide)

ink_add_library(lint lint/lint_passes.cpp lint/fixit_engine.cpp)
target_link_libraries(ink_lint PUBLIC ink::core ink::target ink::hir ink::sema)

ink_add_library(ffigen ffigen/c_header_exporter.cpp ffigen/clang_header_importer.cpp)
target_link_libraries(ink_ffigen PUBLIC ink::core ink::target ink::hir ink::sema ink::inkmeta ink::driver_options PRIVATE ink::frontend)
if(INK_ENABLE_CLANG_IMPORT)
    target_compile_definitions(ink_ffigen PRIVATE INK_ENABLE_CLANG_IMPORT=1)
    target_include_directories(ink_ffigen PRIVATE "${PROJECT_SOURCE_DIR}/src/third_party/llvm/clang/include")
    target_link_libraries(ink_ffigen PRIVATE libclang)
else()
    target_compile_definitions(ink_ffigen PRIVATE INK_ENABLE_CLANG_IMPORT=0)
endif()

ink_add_library(toolchain_mgr manager/toolchain_registry.cpp manager/sysroot_installer.cpp)
target_link_libraries(ink_toolchain_mgr PUBLIC ink::core ink::target)

ink_add_library(loader loader/process_loader.cpp)
target_link_libraries(ink_loader PUBLIC ink::core ink::target ink::inkmeta PRIVATE ink::hir ink::sema ink::runtime ink::llvm LLVMJITLink LLVMObject LLVMSupport)
