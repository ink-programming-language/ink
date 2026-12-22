add_executable(cpp_nbody_benchmark nbody.cpp)
target_compile_features(cpp_nbody_benchmark PRIVATE cxx_std_23)
target_link_libraries(cpp_nbody_benchmark PRIVATE spdlog::spdlog)
ink_disable_exceptions(cpp_nbody_benchmark)

if(MSVC)
    target_compile_options(cpp_nbody_benchmark PRIVATE /utf-8)
endif()
