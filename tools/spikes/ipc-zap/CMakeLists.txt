cmake_minimum_required(VERSION 3.25)
project(sbk_edge_ipc_zap_spike LANGUAGES C CXX)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "The isolated IPC spike requires Linux.")
endif()
get_filename_component(SBK_SPIKE_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
include(cmake/Dependencies.cmake)
find_package(Threads REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_executable(sbk-edge-ipc-zap-spike main.cpp)
target_compile_features(sbk-edge-ipc-zap-spike PRIVATE cxx_std_20)
set_target_properties(sbk-edge-ipc-zap-spike PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(sbk-edge-ipc-zap-spike PRIVATE
  -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror)
target_compile_definitions(sbk-edge-ipc-zap-spike PRIVATE
  SBK_SPIKE_ZMQ_COMMIT="${libzmq_COMMIT}" SBK_SPIKE_SODIUM_COMMIT="${libsodium_COMMIT}")
target_link_libraries(sbk-edge-ipc-zap-spike PRIVATE
  spike_zmq spike_sodium Threads::Threads ${CMAKE_DL_LIBS})
enable_testing()
add_test(NAME ipc-zap-focused
  COMMAND "${Python3_EXECUTABLE}" "${SBK_SPIKE_REPO_ROOT}/tests/integration/ipc_zap_spike_test.py"
    "$<TARGET_FILE:sbk-edge-ipc-zap-spike>" --output "${CMAKE_BINARY_DIR}/spike-results.json")
set_tests_properties(ipc-zap-focused PROPERTIES TIMEOUT 90)
# Intentionally no install target or inclusion from the application root.
