ink_add_library(lexical "${CMAKE_CURRENT_SOURCE_DIR}/identifier.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/unicode.cpp")
target_link_libraries(ink_lexical PUBLIC ink::core PRIVATE utf8proc::utf8proc)
target_include_directories(ink_lexical SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
# Scope Clang's private UnicodeCharSets.h include directory strictly to lexical/unicode.cpp per AGENTS.md.
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/unicode.cpp" PROPERTIES INCLUDE_DIRECTORIES "${PROJECT_SOURCE_DIR}/src/third_party/llvm/clang/lib/Lex")
