file(GLOB_RECURSE INK_CORE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
add_library(ink_core STATIC ${INK_CORE_SOURCES})
add_library(ink::core ALIAS ink_core)

target_include_directories(ink_core PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
# Assertion macros expose spdlog's bundled fmt headers and must inherit its no-exceptions definitions.
target_link_libraries(ink_core PUBLIC ink::config spdlog::spdlog)
ink_configure_cxx_target(ink_core PUBLIC_CXX_STANDARD LIBRARY_WARNINGS)
