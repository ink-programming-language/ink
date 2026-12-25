add_library(ink_inkmeta STATIC build_types.cpp)
add_library(ink::inkmeta ALIAS ink_inkmeta)

target_include_directories(ink_inkmeta PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_link_libraries(ink_inkmeta PUBLIC ink::target ink::codegen_options PRIVATE ink::core ink::llvm)
ink_configure_cxx_target(ink_inkmeta LIBRARY_WARNINGS)
