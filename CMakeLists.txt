cmake_minimum_required(VERSION 3.28)
project(SentinelSender VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(SENTINEL_SANITIZERS "Enable address and undefined behavior sanitizers" OFF)
option(SENTINEL_CLANG_TIDY "Run clang-tidy 18 on Sender targets" OFF)

if(SENTINEL_CLANG_TIDY)
    find_program(SENTINEL_CLANG_TIDY_EXECUTABLE NAMES clang-tidy-18 REQUIRED)
endif()

function(sentinel_configure_target target)
    target_compile_options(${target} PRIVATE
        -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror)
    if(SENTINEL_SANITIZERS)
        target_compile_options(${target} PRIVATE
            -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
    if(SENTINEL_CLANG_TIDY)
        set_property(TARGET ${target} PROPERTY CXX_CLANG_TIDY "${SENTINEL_CLANG_TIDY_EXECUTABLE}")
    endif()
endfunction()

include(CTest)
include(cmake/Dependencies.cmake)

add_subdirectory(core)
add_subdirectory(machine)
add_subdirectory(io)
add_subdirectory(service)
add_subdirectory(cli)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
