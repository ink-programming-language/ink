add_library(ink_codegen_options INTERFACE)
add_library(ink::codegen_options ALIAS ink_codegen_options)
target_compile_features(ink_codegen_options INTERFACE cxx_std_23)
target_include_directories(ink_codegen_options INTERFACE "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")

# The driver and backend share the LLVM adapter without adding LLVM to ink::target.
add_library(ink_llvm_target INTERFACE)
add_library(ink::llvm_target ALIAS ink_llvm_target)
target_link_libraries(ink_llvm_target INTERFACE ink::target ink::llvm LLVMTargetParser)

add_subdirectory(core)
add_subdirectory(frontend)
add_subdirectory(hir)
add_subdirectory(sema)
add_subdirectory(inkmeta)
add_subdirectory(codegen)
add_subdirectory(toolchain)
