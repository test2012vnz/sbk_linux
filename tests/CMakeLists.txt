find_package(Python3 REQUIRED COMPONENTS Interpreter)
include(GoogleTest)
add_executable(sbk-edge-config-tests unit/config/hardware_loader_test.cpp)
target_link_libraries(sbk-edge-config-tests PRIVATE
  sbk_edge_build_options sbk::edge::config GTest::gtest_main nlohmann_json::nlohmann_json)
target_compile_definitions(sbk-edge-config-tests PRIVATE
  SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-config-tests NO_PRETTY_VALUES
  DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15)

add_test(NAME cli-contract
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/config_cli_test.py"
          "$<TARGET_FILE:sbk-edge-runtime>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(cli-contract PROPERTIES TIMEOUT 30)

find_package(Threads REQUIRED)
add_executable(sbk-edge-mock-resource-tests unit/platform/mock_resource_test.cpp)
target_link_libraries(sbk-edge-mock-resource-tests PRIVATE
  sbk_edge_build_options sbk::edge::platform_mock sbk::edge::config GTest::gtest_main Threads::Threads)
target_compile_definitions(sbk-edge-mock-resource-tests PRIVATE
  SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-mock-resource-tests NO_PRETTY_VALUES
  DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15)

set(profile_fixture "${PROJECT_SOURCE_DIR}/configs/lab/lab-1rs485-1eth.hardware.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${profile_fixture}")
file(SHA256 "${profile_fixture}" SBK_EDGE_PROFILE_FIXTURE_SHA256)
add_executable(sbk-edge-registry-tests
  unit/config/hardware_profile_test.cpp
  unit/domain/hardware_registry_test.cpp
  unit/platform/hardware_registry_store_test.cpp)
target_link_libraries(sbk-edge-registry-tests PRIVATE sbk_edge_build_options
  sbk::edge::platform_linux sbk::edge::platform_mock sbk::edge::config GTest::gtest_main Threads::Threads)
target_compile_definitions(sbk-edge-registry-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}"
  SBK_EDGE_PROFILE_FIXTURE_SHA256="${SBK_EDGE_PROFILE_FIXTURE_SHA256}")
gtest_discover_tests(sbk-edge-registry-tests NO_PRETTY_VALUES
  DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30 LABELS concurrency)

add_executable(sbk-edge-runtime-tests unit/runtime/lab_runtime_test.cpp)
target_link_libraries(sbk-edge-runtime-tests PRIVATE sbk_edge_build_options sbk::edge::lab_runtime
  GTest::gtest_main nlohmann_json::nlohmann_json Threads::Threads)
target_compile_definitions(sbk-edge-runtime-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-runtime-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30 LABELS concurrency)

# Deliberately link no lab/mock or Linux backend. The core must work through
# public contracts with dependencies supplied by the composition root.
add_executable(sbk-edge-runtime-core-tests unit/runtime/runtime_core_test.cpp)
target_link_libraries(sbk-edge-runtime-core-tests PRIVATE sbk_edge_build_options sbk::edge::runtime_core GTest::gtest_main)
target_compile_definitions(sbk-edge-runtime-core-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-runtime-core-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30 LABELS concurrency)

add_test(NAME build-variant-contract
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unit/runtime/build_variant_test.py"
    "${PROJECT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "${CMAKE_COMMAND}" "${CMAKE_CXX_COMPILER}")
set_tests_properties(build-variant-contract PROPERTIES TIMEOUT 90)

# Compile the actual main without the lab define or any lab link dependency.
# This test artifact is never installed and is not a production executable.
add_executable(sbk-edge-validation-only-test-cli "${PROJECT_SOURCE_DIR}/apps/runtime/main.cpp")
target_link_libraries(sbk-edge-validation-only-test-cli PRIVATE sbk_edge_build_options
  sbk::edge::config sbk::edge::platform_linux nlohmann_json::nlohmann_json spdlog::spdlog)
target_compile_definitions(sbk-edge-validation-only-test-cli PRIVATE SBK_EDGE_VERSION="${PROJECT_VERSION}")
add_test(NAME runtime-lab-process
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/runtime_lab_test.py"
    "$<TARGET_FILE:sbk-edge-runtime>" "${PROJECT_SOURCE_DIR}" "$<TARGET_FILE:sbk-edge-validation-only-test-cli>")
set_tests_properties(runtime-lab-process PROPERTIES TIMEOUT 90)

add_executable(sbk-edge-file-input-tests unit/platform/file_input_test.cpp)
target_link_libraries(sbk-edge-file-input-tests PRIVATE sbk_edge_build_options sbk::edge::platform GTest::gtest_main)
gtest_discover_tests(sbk-edge-file-input-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15)

add_executable(sbk-edge-lab-exit-policy-tests unit/runtime/lab_exit_policy_test.cpp)
target_include_directories(sbk-edge-lab-exit-policy-tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/runtime")

target_link_libraries(sbk-edge-lab-exit-policy-tests PRIVATE
  sbk_edge_build_options sbk::edge::runtime_core GTest::gtest_main)

gtest_discover_tests(sbk-edge-lab-exit-policy-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15)

add_executable(sbk-edge-process-output-tests unit/platform/process_output_test.cpp)
target_link_libraries(sbk-edge-process-output-tests PRIVATE
  sbk_edge_build_options sbk::edge::platform_linux GTest::gtest_main)
gtest_discover_tests(sbk-edge-process-output-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15)
