file(GLOB_RECURSE INK_FRONTEND_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
ink_add_library(frontend PUBLIC_CXX_STANDARD ${INK_FRONTEND_SOURCES})
target_link_libraries(ink_frontend PUBLIC ink::core ink::target ink::lexical PRIVATE ink::llvm)
