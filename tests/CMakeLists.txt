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
