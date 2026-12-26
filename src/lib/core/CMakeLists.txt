file(GLOB_RECURSE INK_CORE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
ink_add_library(core PUBLIC_CXX_STANDARD ${INK_CORE_SOURCES})
target_link_libraries(ink_core PUBLIC ink::config PRIVATE spdlog::spdlog)
