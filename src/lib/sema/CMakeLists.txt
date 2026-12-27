file(GLOB_RECURSE INK_SEMA_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
ink_add_library(sema PUBLIC_CXX_STANDARD ${INK_SEMA_SOURCES})
target_link_libraries(ink_sema PUBLIC ink::core ink::target ink::frontend ink::hir PRIVATE ink::llvm)
