ink_add_library(lexical "${CMAKE_CURRENT_SOURCE_DIR}/identifier.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/unicode.cpp")
target_link_libraries(ink_lexical PUBLIC ink::core PRIVATE utf8proc::utf8proc)
# Scope LLVM and Clang's private UnicodeCharSets.h include directories strictly to lexical/unicode.cpp per AGENTS.md.
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/unicode.cpp" PROPERTIES INCLUDE_DIRECTORIES "${LLVM_INCLUDE_DIRS};${PROJECT_SOURCE_DIR}/src/third_party/llvm/clang/lib/Lex")
