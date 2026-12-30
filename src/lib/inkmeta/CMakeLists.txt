set(INKMETA_FORMAT_REGISTRY "${PROJECT_SOURCE_DIR}/cmake/inkmeta_format_registry.json")
set(INKMETA_FORMAT_GENERATOR "${PROJECT_SOURCE_DIR}/cmake/generate_inkmeta_format.py")
set(INKMETA_GENERATED_INCLUDE_DIR "${CMAKE_CURRENT_BINARY_DIR}/include")
set(INKMETA_FORMAT_GENERATED_H "${INKMETA_GENERATED_INCLUDE_DIR}/ink/inkmeta/format_generated.h")

add_custom_command(OUTPUT "${INKMETA_FORMAT_GENERATED_H}" COMMAND "${Python3_EXECUTABLE}" -B "${INKMETA_FORMAT_GENERATOR}" --registry "${INKMETA_FORMAT_REGISTRY}" --output "${INKMETA_FORMAT_GENERATED_H}" DEPENDS "${INKMETA_FORMAT_REGISTRY}" "${INKMETA_FORMAT_GENERATOR}" COMMENT "Generating ink/inkmeta/format_generated.h from inkmeta_format_registry.json" VERBATIM)

# Lightweight container & manifest layer: strictly zero frontend, hir, sema, codegen, or LLVM dependencies.
ink_boundary_cpp_sources(inkmeta_container_files "inkmeta" INKMETA_CONTAINER_SOURCES)
ink_add_library(inkmeta_container ${INKMETA_CONTAINER_SOURCES} "${INKMETA_FORMAT_GENERATED_H}")
target_include_directories(ink_inkmeta_container PUBLIC "$<BUILD_INTERFACE:${INKMETA_GENERATED_INCLUDE_DIR}>")
target_link_libraries(ink_inkmeta_container PUBLIC ink::core ink::target ink::codegen_options PRIVATE ink::lexical)

# Full semantic metadata store, serializer, dependency verifier, and program link verifier (zero codegen/LLVM).
ink_add_library(inkmeta wire_codec.cpp wire_enums.cpp ast_codec.cpp ast_codec_type.cpp ast_codec_expr.cpp ast_codec_stmt.cpp ast_codec_decl.cpp hir_encoder.cpp hir_decoder.cpp physical_contract_codec.cpp package_metadata_store.cpp package_link_records.cpp package_type_records.cpp package_decl_records.cpp package_body_records.cpp inkmeta_module_provider.cpp inkmeta_serializer.cpp dependency_verifier.cpp program_link_verifier.cpp)
target_link_libraries(ink_inkmeta PUBLIC ink::inkmeta_container ink::frontend ink::hir ink::sema)
