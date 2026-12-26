set(INK_LLVM_CODEGEN_COMPONENTS core passes target targetparser analysis mc codegen object asmprinter irprinter bitwriter ${LLVM_TARGETS_TO_BUILD})
llvm_map_components_to_libnames(INK_LLVM_CODEGEN_LIBS ${INK_LLVM_CODEGEN_COMPONENTS})

ink_add_library(codegen abi_lowering.cpp global_data_emitter.cpp function_emitter.cpp function_statements.cpp function_expressions.cpp function_calls.cpp package_emitter.cpp compiler_support_tracker.cpp backend_emitter.cpp)
target_include_directories(ink_codegen SYSTEM PUBLIC ${LLVM_INCLUDE_DIRS})
target_compile_options(ink_codegen PUBLIC ${INK_LLVM_DEFINITIONS})
target_link_libraries(ink_codegen PUBLIC ink::core ink::target ink::hir ink::sema ink::inkmeta ink::codegen_options PRIVATE ink::llvm_target ${INK_LLVM_CODEGEN_LIBS})
