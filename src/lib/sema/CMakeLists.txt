file(GLOB_RECURSE INK_SEMA_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
add_library(ink_sema STATIC ${INK_SEMA_SOURCES})
add_library(ink::sema ALIAS ink_sema)

target_include_directories(ink_sema PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_link_libraries(ink_sema PUBLIC ink::core ink::target ink::frontend ink::hir PRIVATE ink::llvm)
ink_configure_cxx_target(ink_sema PUBLIC_CXX_STANDARD LIBRARY_WARNINGS)
