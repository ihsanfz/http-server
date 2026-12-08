cmake_minimum_required(VERSION 3.16)

project(httpserver LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_executable(httpserver server.c)

target_compile_options(httpserver PRIVATE
    $<$<NOT:$<C_COMPILER_ID:MSVC>>:-Wall;-Wextra;-Wpedantic>
)

target_link_libraries(httpserver PRIVATE Threads::Threads)
