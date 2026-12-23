include("${PROJECT_SOURCE_DIR}/cmake/CheckFrontendDependencies.cmake")
add_test(NAME FrontendDependencyBoundaryTest COMMAND "${CMAKE_COMMAND}" "-DINK_SOURCE_DIR=${PROJECT_SOURCE_DIR}" -P "${PROJECT_SOURCE_DIR}/cmake/CheckFrontendDependencies.cmake")

add_test(NAME Stage0CoverageCheckerTest COMMAND "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/cmake/test_stage0_coverage.py")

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

# Verify the header-only ink::target interface target through an independent consumer target that links only ink::target.
add_library(ink_target_test_objects OBJECT ${INK_TARGET_TEST_SOURCES})
target_compile_features(ink_target_test_objects PRIVATE cxx_std_23)
target_link_libraries(ink_target_test_objects PRIVATE ink::target GTest::gtest)
ink_disable_exceptions(ink_target_test_objects)

# UTF-8 test literals are converted explicitly from char8_t to the tokenizer's byte strings.
add_library(ink_tokenizer_test_objects OBJECT ${INK_TOKENIZER_TEST_SOURCES})
target_compile_features(ink_tokenizer_test_objects PRIVATE cxx_std_23)
target_link_libraries(ink_tokenizer_test_objects PRIVATE ink::core GTest::gtest)
ink_disable_exceptions(ink_tokenizer_test_objects)

add_executable(ink_tests diagnostic_coverage.cpp ${INK_CORE_TEST_SOURCES} ${INK_PREPROCESSOR_TEST_SOURCES} ${INK_PARSER_TEST_SOURCES})
set_source_files_properties(parser/builtin_test.cpp PROPERTIES COMPILE_DEFINITIONS "INK_BUILTIN_PATH=\"${PROJECT_SOURCE_DIR}/src/std/builtin.ink\";INK_OPTIONAL_TEST_PATH=\"${CMAKE_CURRENT_SOURCE_DIR}/std/optional.ink\"")
target_compile_features(ink_tests PRIVATE cxx_std_23)
target_link_libraries(ink_tests PRIVATE ink_target_test_objects ink_tokenizer_test_objects ink::frontend ink::llvm GTest::gtest_main GTest::gmock spdlog::spdlog)
ink_disable_exceptions(ink_tests)

if(MSVC)
    target_compile_options(ink_target_test_objects PRIVATE /utf-8)
    target_compile_options(ink_tokenizer_test_objects PRIVATE /utf-8)
    target_compile_options(ink_tests PRIVATE /utf-8 /bigobj)
endif()

ink_check_frontend_target_dependencies()

include(GoogleTest)
# Multi-config generators need a distinct test inventory for each ink_tests executable.
gtest_discover_tests(ink_tests DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 60 NO_PRETTY_VALUES PROPERTIES TIMEOUT 30)
