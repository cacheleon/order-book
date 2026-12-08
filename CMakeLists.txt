cmake_minimum_required(VERSION 3.21)

project(orderbook VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

get_property(is_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(PROJECT_IS_TOP_LEVEL AND NOT is_multi_config AND NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(ORDERBOOK_BUILD_TESTS "Build the test suite" ${PROJECT_IS_TOP_LEVEL})
option(ORDERBOOK_BUILD_BENCHMARKS "Build the benchmarks" ${PROJECT_IS_TOP_LEVEL})
option(ORDERBOOK_BUILD_EXAMPLES "Build the examples" ${PROJECT_IS_TOP_LEVEL})
option(ORDERBOOK_SANITIZE "Build with AddressSanitizer and UBSan" OFF)
option(ORDERBOOK_NATIVE "Tune for the build machine (-march=native)" OFF)
option(ORDERBOOK_WERROR "Treat warnings as errors" OFF)

# Warning, sanitizer and tuning flags for this project's own targets. Linked
# PRIVATE so they do not leak into projects that consume the library.
add_library(orderbook_options INTERFACE)
if(MSVC)
  target_compile_options(orderbook_options INTERFACE /W4 $<$<BOOL:${ORDERBOOK_WERROR}>:/WX>)
else()
  target_compile_options(orderbook_options INTERFACE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
    $<$<BOOL:${ORDERBOOK_WERROR}>:-Werror>)
  if(ORDERBOOK_NATIVE)
    target_compile_options(orderbook_options INTERFACE -march=native)
  endif()
  if(ORDERBOOK_SANITIZE)
    target_compile_options(orderbook_options INTERFACE
      -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    target_link_options(orderbook_options INTERFACE -fsanitize=address,undefined)
  endif()
endif()

include(CheckIPOSupported)
check_ipo_supported(RESULT ipo_supported OUTPUT ipo_output LANGUAGES CXX)
if(ipo_supported AND NOT ORDERBOOK_SANITIZE)
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

add_library(orderbook src/OrderBook.cpp)
add_library(orderbook::orderbook ALIAS orderbook)
target_include_directories(orderbook PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_compile_features(orderbook PUBLIC cxx_std_20)
target_link_libraries(orderbook PRIVATE orderbook_options)

if(ORDERBOOK_BUILD_EXAMPLES)
  add_executable(orderbook_demo examples/demo.cpp)
  target_link_libraries(orderbook_demo PRIVATE orderbook orderbook_options)
endif()

if(ORDERBOOK_BUILD_TESTS OR ORDERBOOK_BUILD_BENCHMARKS)
  include(FetchContent)
endif()

if(ORDERBOOK_BUILD_TESTS)
  FetchContent_Declare(googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.15.2
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL)
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)

  enable_testing()
  add_executable(orderbook_tests
    tests/test_order_book.cpp
    tests/test_price_ladder.cpp
    tests/test_differential.cpp)
  target_link_libraries(orderbook_tests PRIVATE orderbook orderbook_options GTest::gtest_main)
  include(GoogleTest)
  gtest_discover_tests(orderbook_tests DISCOVERY_TIMEOUT 60)
endif()

if(ORDERBOOK_BUILD_BENCHMARKS)
  FetchContent_Declare(benchmark
    GIT_REPOSITORY https://github.com/google/benchmark.git
    GIT_TAG v1.9.1
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL)
  set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
  set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(benchmark)

  add_executable(orderbook_bench bench/throughput.cpp)
  target_link_libraries(orderbook_bench PRIVATE orderbook orderbook_options benchmark::benchmark_main)

  add_executable(orderbook_latency bench/latency.cpp)
  target_link_libraries(orderbook_latency PRIVATE orderbook orderbook_options)
endif()
