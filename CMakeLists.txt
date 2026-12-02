cmake_minimum_required(VERSION 3.21)

project(templater_workspace LANGUAGES C CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "Templater builds for Linux only, not ${CMAKE_SYSTEM_NAME}.")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<0:>")

option(TEMPLATER_STATIC "Link the templater executable statically" ON)
option(TEMPLATER_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
if(TEMPLATER_SANITIZE)
    if(TEMPLATER_STATIC)
        message(FATAL_ERROR "The sanitizers cannot be linked statically: set TEMPLATER_STATIC=OFF.")
    endif()
    # Third-party code too, so that memory errors inside it are caught.
    add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

option(TEMPLATER_FUZZ "Build the libFuzzer targets, with clang" OFF)
if(TEMPLATER_FUZZ)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT TEMPLATER_SANITIZE)
        message(FATAL_ERROR "The fuzzers need clang and TEMPLATER_SANITIZE=ON.")
    endif()
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()

include(CTest)
include(cmake/ThirdParty.cmake)

# Warnings for our own code. Link it PRIVATE to every target of ours, and never
# to third-party code.
add_library(templater_warnings INTERFACE)
target_compile_options(templater_warnings INTERFACE -Wall -Wextra -Werror)

add_subdirectory(lib)
add_subdirectory(src)
add_subdirectory(test)
