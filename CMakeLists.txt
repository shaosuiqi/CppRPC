cmake_minimum_required(VERSION 3.20)
project(CppRPC LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)
if(BUILD_TESTING)
    add_executable(cpp20_toolchain_smoke tests/toolchain_smoke.cc)
    add_test(NAME cpp20_toolchain_smoke COMMAND cpp20_toolchain_smoke)
endif()
