function(ink_add_benchmark Name)
    set(Target "cpp_${Name}_benchmark")
    add_executable(${Target} "${Name}.cpp")
    target_link_libraries(${Target} PRIVATE spdlog::spdlog)
    ink_configure_cxx_target(${Target})
endfunction()

add_subdirectory(fib)
add_subdirectory(nbody)
