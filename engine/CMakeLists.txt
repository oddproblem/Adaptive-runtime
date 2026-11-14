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
find_package(CURL REQUIRED)

# XGBoost C library (Ubuntu package libxgboost0 / python3-xgboost)
find_library(XGBOOST_LIB NAMES xgboost
             PATHS /usr/lib/x86_64-linux-gnu /usr/lib/python3/dist-packages/xgboost/lib)
if(NOT XGBOOST_LIB)
  message(FATAL_ERROR "libxgboost not found (apt install libxgboost0)")
endif()
message(STATUS "XGBoost: ${XGBOOST_LIB}")

set(CORE_SOURCES
  src/topology.cpp src/http_client.cpp src/icmp_prober.cpp src/telemetry.cpp
  src/ingestion.cpp src/ml_engine.cpp src/goodness.cpp src/algorithms.cpp
  src/anova.cpp src/probing.cpp src/decision.cpp src/sdn.cpp src/engine.cpp
  src/live_capture.cpp src/winprobe.cpp src/netmap.cpp src/live_engine.cpp)

add_library(are_core STATIC ${CORE_SOURCES})
target_include_directories(are_core PUBLIC include third_party)
target_link_libraries(are_core PUBLIC Threads::Threads CURL::libcurl ${XGBOOST_LIB})

add_executable(routing_engine src/main.cpp)
target_link_libraries(routing_engine PRIVATE are_core)

# live mode: the engine on the PC's real network (nothing rerouted)
add_executable(live_engine src/live_main.cpp)
target_link_libraries(live_engine PRIVATE are_core)

# unit tests for the math (no network needed)
add_executable(unit_tests tests/unit_tests.cpp)
target_link_libraries(unit_tests PRIVATE are_core)
