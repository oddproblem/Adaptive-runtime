cmake_minimum_required(VERSION 3.16)
project(adaptive_routing_engine LANGUAGES CXX)

# V3: Linux-only (runs against a real Mininet testbed, needs root for raw ICMP
# sockets and setns into Mininet host namespaces).
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra -Wno-unused-parameter)

find_package(Threads REQUIRED)

# Network-free test targets build without libcurl or XGBoost:
#   cmake -B build -DARE_TESTS_ONLY=ON [-DARE_SANITIZE=thread | address,undefined]
option(ARE_TESTS_ONLY "Build only the network-free test targets" OFF)
set(ARE_SANITIZE "" CACHE STRING "Sanitizers to enable, e.g. thread or address,undefined")
if(ARE_SANITIZE)
  add_compile_options(-fsanitize=${ARE_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all -g)
  add_link_options(-fsanitize=${ARE_SANITIZE})
endif()

# math, graph, statistics and parsers: everything the tests exercise
set(MATH_SOURCES
  src/topology.cpp src/goodness.cpp src/algorithms.cpp src/anova.cpp src/decision.cpp
  src/ingestion.cpp src/live_capture.cpp)
add_library(are_math STATIC ${MATH_SOURCES})
target_include_directories(are_math PUBLIC include third_party)
target_link_libraries(are_math PUBLIC Threads::Threads)

enable_testing()
# unit tests for the math (no network needed)
add_executable(unit_tests tests/unit_tests.cpp)
target_link_libraries(unit_tests PRIVATE are_math)
add_test(NAME unit_tests COMMAND unit_tests)
# multi-threaded hammer of the shared topology (meant to run under -DARE_SANITIZE=thread)
add_executable(concurrency_test tests/concurrency_test.cpp)
target_link_libraries(concurrency_test PRIVATE are_math)
add_test(NAME concurrency_test COMMAND concurrency_test)

if(ARE_TESTS_ONLY)
  return()
endif()

find_package(CURL REQUIRED)

# XGBoost C library (Ubuntu package libxgboost0 / python3-xgboost, or pass -DXGBOOST_LIB=...)
find_library(XGBOOST_LIB NAMES xgboost
             PATHS /usr/lib/x86_64-linux-gnu /usr/lib/python3/dist-packages/xgboost/lib)
if(NOT XGBOOST_LIB)
  message(FATAL_ERROR "libxgboost not found (apt install libxgboost0)")
endif()
message(STATUS "XGBoost: ${XGBOOST_LIB}")

set(CORE_SOURCES
  src/http_client.cpp src/icmp_prober.cpp src/telemetry.cpp src/ml_engine.cpp
  src/probing.cpp src/sdn.cpp src/engine.cpp src/winprobe.cpp src/netmap.cpp src/live_engine.cpp)

add_library(are_core STATIC ${CORE_SOURCES})
target_link_libraries(are_core PUBLIC are_math CURL::libcurl ${XGBOOST_LIB})

add_executable(routing_engine src/main.cpp)
target_link_libraries(routing_engine PRIVATE are_core)

# live mode: the engine on the PC's real network (nothing rerouted)
add_executable(live_engine src/live_main.cpp)
target_link_libraries(live_engine PRIVATE are_core)
