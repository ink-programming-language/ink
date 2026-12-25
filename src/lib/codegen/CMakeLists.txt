set(INK_LLVM_CODEGEN_COMPONENTS core passes target targetparser analysis mc codegen object asmprinter irprinter bitwriter ${LLVM_TARGETS_TO_BUILD})
llvm_map_components_to_libnames(INK_LLVM_CODEGEN_LIBS ${INK_LLVM_CODEGEN_COMPONENTS})

add_library(ink_codegen STATIC abi_lowering.cpp global_data_emitter.cpp function_emitter.cpp function_statements.cpp function_expressions.cpp function_calls.cpp package_emitter.cpp compiler_support_tracker.cpp backend_emitter.cpp)
add_library(ink::codegen ALIAS ink_codegen)

target_include_directories(ink_codegen PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_include_directories(ink_codegen SYSTEM PUBLIC ${LLVM_INCLUDE_DIRS})
target_compile_options(ink_codegen PUBLIC ${INK_LLVM_DEFINITIONS})
target_link_libraries(ink_codegen PUBLIC ink::core ink::target ink::hir ink::sema ink::inkmeta ink::codegen_options PRIVATE ink::llvm_target ${INK_LLVM_CODEGEN_LIBS})
ink_configure_cxx_target(ink_codegen LIBRARY_WARNINGS)
