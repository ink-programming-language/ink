ink_add_library(inkmeta build_types.cpp)
target_link_libraries(ink_inkmeta PUBLIC ink::core ink::target ink::codegen_options)
