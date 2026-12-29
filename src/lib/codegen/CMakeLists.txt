set(INK_LLVM_CODEGEN_COMPONENTS core passes target targetparser analysis mc codegen object asmprinter irprinter bitwriter ${LLVM_TARGETS_TO_BUILD})
llvm_map_components_to_libnames(INK_LLVM_CODEGEN_LIBS ${INK_LLVM_CODEGEN_COMPONENTS})

ink_add_library(codegen abi_lowering.cpp debug_info_emitter.cpp global_data_emitter.cpp global_aggregates.cpp function_emitter.cpp function_statements.cpp function_expressions.cpp function_calls.cpp function_aggregates.cpp function_coroutine.cpp function_generator.cpp function_lifecycle.cpp function_assignments.cpp function_heap.cpp function_arrays.cpp function_polymorphism.cpp function_closures.cpp function_reflect.cpp package_emitter.cpp package_compiler.cpp aot_program_init_synthesizer.cpp compiler_support_tracker.cpp backend_emitter.cpp)
target_include_directories(ink_codegen SYSTEM PUBLIC ${LLVM_INCLUDE_DIRS})
target_compile_options(ink_codegen PUBLIC ${INK_LLVM_DEFINITIONS})
target_link_libraries(ink_codegen PUBLIC ink::core ink::target ink::frontend ink::hir ink::sema ink::inkmeta ink::codegen_options PRIVATE ink::llvm_target ${INK_LLVM_CODEGEN_LIBS})
