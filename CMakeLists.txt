cmake_minimum_required(VERSION 3.10)
project(nbd-steg C)

set(CMAKE_C_STANDARD 11)

find_package(PkgConfig REQUIRED)
pkg_check_modules(NBDKIT REQUIRED IMPORTED_TARGET nbdkit)

add_library(nbd-steg MODULE main.c)

target_include_directories(nbd-steg PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nbd-steg PRIVATE PkgConfig::NBDKIT)

target_compile_options(nbd-steg PRIVATE -Wall -Wextra)

# Build type defaults
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release)
endif()

target_compile_options(nbd-steg PRIVATE
    $<$<CONFIG:Release>:-O2>
    $<$<CONFIG:Debug>:-O0 -g>
)

target_link_options(nbd-steg PRIVATE
    $<$<CONFIG:Release>:-s>
)

set_target_properties(nbd-steg PROPERTIES
    OUTPUT_NAME nbd-steg
    PREFIX ""
    C_VISIBILITY_PRESET hidden
)

find_program(CLANG_FORMAT clang-format)
if(CLANG_FORMAT)
    file(GLOB FORMAT_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/*.c ${CMAKE_CURRENT_SOURCE_DIR}/*.h)
    add_custom_target(format
        COMMAND ${CLANG_FORMAT} -i ${FORMAT_SOURCES}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        COMMENT "Running clang-format"
    )
endif()

install(TARGETS nbd-steg LIBRARY DESTINATION lib)
