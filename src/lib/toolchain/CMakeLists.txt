add_library(ink_driver_options STATIC driver/arguments.cpp driver/driver_options.cpp driver/target_spec.cpp driver/sysroot_locator.cpp driver/response_file.cpp)
add_library(ink::driver_options ALIAS ink_driver_options)

target_include_directories(ink_driver_options PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_link_libraries(ink_driver_options PUBLIC ink::core ink::target ink::codegen_options PRIVATE ink::llvm_target)
ink_configure_cxx_target(ink_driver_options LIBRARY_WARNINGS)

add_library(ink_demangle STATIC demangle/symbol_demangler.cpp)
add_library(ink::demangle ALIAS ink_demangle)

target_include_directories(ink_demangle PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_link_libraries(ink_demangle PUBLIC ink::core)
ink_configure_cxx_target(ink_demangle LIBRARY_WARNINGS)

add_library(ink_inspect STATIC inspect/hir_printer.cpp)
add_library(ink::inspect ALIAS ink_inspect)

target_include_directories(ink_inspect PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_link_libraries(ink_inspect PUBLIC ink::core ink::hir ink::sema)
ink_configure_cxx_target(ink_inspect LIBRARY_WARNINGS)

add_library(ink_driver STATIC driver/artifact_writer.cpp driver/source_reader.cpp driver/ui_verifier.cpp driver/compiler_driver.cpp)
add_library(ink::driver ALIAS ink_driver)

target_include_directories(ink_driver PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src/include>")
target_link_libraries(ink_driver PUBLIC ink::core ink::frontend ink::inkmeta ink::driver_options PRIVATE ink::sema ink::inspect ink::codegen)
ink_configure_cxx_target(ink_driver LIBRARY_WARNINGS)
