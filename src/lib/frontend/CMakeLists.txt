file(GLOB_RECURSE INK_FRONTEND_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
add_library(ink_frontend STATIC ${INK_FRONTEND_SOURCES})
add_library(ink::frontend ALIAS ink_frontend)

target_include_directories(ink_frontend PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_link_libraries(ink_frontend PUBLIC ink::core ink::target PRIVATE ink::llvm utf8proc::utf8proc)
# Scope Clang's private UnicodeCharSets.h include directory strictly to tokenizer/unicode.cpp per AGENTS.md.
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/tokenizer/unicode.cpp" PROPERTIES INCLUDE_DIRECTORIES "${PROJECT_SOURCE_DIR}/src/third_party/llvm/clang/lib/Lex")
ink_configure_cxx_target(ink_frontend PUBLIC_CXX_STANDARD LIBRARY_WARNINGS)
