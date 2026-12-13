cmake_minimum_required(VERSION 3.20)
project(opencode_unlimited LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(opencode_unlimited WIN32
    src/main.cpp
    src/engine.cpp
    src/engine.hpp
    src/sqlite_dyn.hpp
)

target_compile_definitions(opencode_unlimited PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(opencode_unlimited PRIVATE
    ws2_32
    iphlpapi
    shell32
    user32
    gdi32
    comctl32
    ole32
    dwmapi
    advapi32
)
