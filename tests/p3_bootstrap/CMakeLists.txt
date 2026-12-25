cmake_minimum_required(VERSION 3.25)
project(sbk_p3_bootstrap_tests LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(SBK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
add_subdirectory("${SBK_ROOT}" "${CMAKE_BINARY_DIR}/sbk" EXCLUDE_FROM_ALL)
enable_testing()
add_executable(sbk-edge-production-bootstrap-tests production_bootstrap_test.cpp)
target_link_libraries(sbk-edge-production-bootstrap-tests PRIVATE sbk_edge_production_runtime
  sbk::edge::platform_linux sbk_edge_build_options GTest::gtest_main nlohmann_json::nlohmann_json)
target_compile_definitions(sbk-edge-production-bootstrap-tests PRIVATE SBK_ROOT="${SBK_ROOT}")
add_test(NAME p3-production-bootstrap-unit COMMAND sbk-edge-production-bootstrap-tests)
set_tests_properties(p3-production-bootstrap-unit PROPERTIES TIMEOUT 25)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_executable(sbk-edge-ethernet-acquire-fixture ethernet_acquire_fixture.cpp)
target_link_libraries(sbk-edge-ethernet-acquire-fixture PRIVATE sbk::edge::linux_ethernet sbk_edge_build_options)
add_test(NAME p3-production-bootstrap-process
  COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/production_bootstrap_process.py"
    "$<TARGET_FILE:sbk-edge-runtime-production>" "${SBK_ROOT}" "$<TARGET_FILE:sbk-edge-ethernet-acquire-fixture>")
set_tests_properties(p3-production-bootstrap-process PROPERTIES TIMEOUT 60)
