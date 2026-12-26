file(GLOB_RECURSE INK_HIR_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
ink_add_library(hir PUBLIC_CXX_STANDARD ${INK_HIR_SOURCES})
target_link_libraries(ink_hir PUBLIC ink::core ink::target ink::frontend)
