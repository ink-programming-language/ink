file(GLOB_RECURSE INK_HIR_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
add_library(ink_hir STATIC ${INK_HIR_SOURCES})
add_library(ink::hir ALIAS ink_hir)

target_include_directories(ink_hir PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_link_libraries(ink_hir PUBLIC ink::core ink::target ink::frontend)
ink_configure_cxx_target(ink_hir PUBLIC_CXX_STANDARD LIBRARY_WARNINGS)
