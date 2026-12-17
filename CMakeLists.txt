cmake_minimum_required(VERSION 3.20)
project(queuepoint CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(QP_SANITIZE "Build with ASan and UBSan" OFF)
add_compile_options(-Wall -Wextra -Wpedantic -Wconversion -Werror)
if(QP_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(qp src/itch.cpp src/generator.cpp src/simulator.cpp src/strategies.cpp)
target_include_directories(qp PUBLIC include)

add_executable(queuepoint src/main.cpp)
target_link_libraries(queuepoint PRIVATE qp)

option(QP_TESTS "Build tests" ON)
if(QP_TESTS)
  include(FetchContent)
  set(INSTALL_GTEST OFF)
  set(BUILD_GMOCK OFF)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
    SYSTEM)
  FetchContent_MakeAvailable(googletest)
  # Our warning flags are for our code only.
  target_compile_options(gtest PRIVATE -w)
  target_compile_options(gtest_main PRIVATE -w)
  enable_testing()
  add_executable(qp_tests tests/test_itch.cpp tests/test_order_map.cpp
                          tests/test_book.cpp tests/test_simulator.cpp)
  target_link_libraries(qp_tests PRIVATE qp gtest_main)
  include(GoogleTest)
  gtest_discover_tests(qp_tests)
endif()
