add_executable(inkc inkc/main.cpp)
target_link_libraries(inkc PRIVATE ink::driver spdlog::spdlog)
ink_configure_cxx_target(inkc LIBRARY_WARNINGS)
