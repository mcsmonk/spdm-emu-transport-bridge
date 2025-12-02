cmake_minimum_required(VERSION 3.5)

project(spdm_emu_transport_bridge
    VERSION 0.1.0
    LANGUAGES CXX)

# C++11 사용
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# g++ 옵션: -Wall -Wextra -O2
add_compile_options(-Wall -Wextra -O2)

# 실행 파일 타겟
add_executable(spdm_emu_transport_bridge
    spdm_emu_transport_bridge.cpp
)