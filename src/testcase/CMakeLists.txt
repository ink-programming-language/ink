if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    message(FATAL_ERROR "Configure Ink from the repository root CMakeLists.txt, not src/testcase.")
endif()

include("${PROJECT_SOURCE_DIR}/cmake/CheckFrontendDependencies.cmake")
add_test(NAME FrontendDependencyBoundaryTest COMMAND "${CMAKE_COMMAND}" "-DINK_SOURCE_DIR=${PROJECT_SOURCE_DIR}" "-DPython3_EXECUTABLE=${Python3_EXECUTABLE}" -P "${PROJECT_SOURCE_DIR}/cmake/CheckFrontendDependencies.cmake")

add_test(NAME Stage0CoverageCheckerTest COMMAND "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/cmake/test_stage0_coverage.py")
add_test(NAME DocsAndGrammarAlignmentTest COMMAND "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/cmake/check_docs.py")

file(GLOB_RECURSE INK_CORE_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/core/*_test.cpp")
list(REMOVE_ITEM INK_CORE_TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/core/target_context_test.cpp")
set(INK_TARGET_TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/core/target_context_test.cpp")
file(GLOB_RECURSE INK_TOKENIZER_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tokenizer/*_test.cpp")
file(GLOB_RECURSE INK_PREPROCESSOR_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/preprocessor/*_test.cpp")
file(GLOB_RECURSE INK_PARSER_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/parser/*_test.cpp")
list(SORT INK_CORE_TEST_SOURCES)
list(SORT INK_TOKENIZER_TEST_SOURCES)
list(SORT INK_PREPROCESSOR_TEST_SOURCES)
list(SORT INK_PARSER_TEST_SOURCES)

# Verify the header-only ink::target interface target through an independent executable that links only ink::target and inherits cxx_std_23 transitively.
add_executable(ink_target_tests ${INK_TARGET_TEST_SOURCES})
target_link_libraries(ink_target_tests PRIVATE ink::target GTest::gtest_main)
ink_configure_cxx_target(ink_target_tests SKIP_CXX_STANDARD)

add_executable(ink_tests diagnostic_coverage.cpp ${INK_CORE_TEST_SOURCES} ${INK_TOKENIZER_TEST_SOURCES} ${INK_PREPROCESSOR_TEST_SOURCES} ${INK_PARSER_TEST_SOURCES})
set_source_files_properties(parser/builtin_test.cpp PROPERTIES COMPILE_DEFINITIONS "INK_BUILTIN_PATH=\"${PROJECT_SOURCE_DIR}/src/std/builtin.ink\";INK_OPTIONAL_TEST_PATH=\"${CMAKE_CURRENT_SOURCE_DIR}/std/optional.ink\"")
target_link_libraries(ink_tests PRIVATE ink::frontend ink::llvm GTest::gtest_main GTest::gmock spdlog::spdlog)
ink_configure_cxx_target(ink_tests)

if(MSVC)
    target_compile_options(ink_tests PRIVATE /bigobj)
endif()

ink_check_frontend_target_dependencies()

include(GoogleTest)
# Multi-config generators need a distinct test inventory for each test executable.
gtest_discover_tests(ink_target_tests DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 60 NO_PRETTY_VALUES PROPERTIES TIMEOUT 30)
gtest_discover_tests(ink_tests DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 60 NO_PRETTY_VALUES PROPERTIES TIMEOUT 30)
