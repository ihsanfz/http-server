cmake_minimum_required(VERSION 3.10)

project(httpserver)

find_package(Threads REQUIRED)

add_executable(httpserver server.c)

target_link_libraries(httpserver PRIVATE Threads::Threads)
