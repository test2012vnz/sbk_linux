find_package(Python3 REQUIRED COMPONENTS Interpreter)
include(GoogleTest)

add_executable(sbk-edge-manager-config-tests unit/ipc/manager_config_test.cpp
  unit/ipc/manager_config_lifetime_test.cpp unit/ipc/manager_config_pressure_test.cpp)
target_include_directories(sbk-edge-manager-config-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit"
  "${PROJECT_SOURCE_DIR}/libs/ipc/transport")
target_link_libraries(sbk-edge-manager-config-tests PRIVATE sbk_edge_build_options sbk::edge::manager_config_transport
  sbk::edge::ipc_transport sbk::edge::runtime_core sbk::edge::config_ipc_adapter
  sbk_edge_cppzmq nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
target_compile_definitions(sbk-edge-manager-config-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-manager-config-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30 LABELS manager_config)
add_executable(sbk-edge-manager-config-lab "${PROJECT_SOURCE_DIR}/apps/manager/config_ipc_lab.cpp")
target_include_directories(sbk-edge-manager-config-lab PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-manager-config-lab PRIVATE sbk_edge_build_options sbk::edge::config_ipc_adapter
  sbk::edge::ipc_transport nlohmann_json::nlohmann_json)
target_compile_definitions(sbk-edge-manager-config-lab PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
add_test(NAME manager-config-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/manager_config_test.py"
  "$<TARGET_FILE:sbk-edge-manager-config-lab>")
set_tests_properties(manager-config-process PROPERTIES TIMEOUT 45 LABELS manager_config)
add_test(NAME manager-config-schema-contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unit/ipc/schema_contract_test.py"
  "${PROJECT_BINARY_DIR}/libs/ipc/generated/manager-config-v1.descriptor.pb"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/ipc/manager_config/v1/descriptor.sha256")
set_tests_properties(manager-config-schema-contract PROPERTIES TIMEOUT 10 LABELS manager_config)

add_executable(sbk-edge-net-agent-tests unit/net_agent/network_agent_test.cpp unit/net_agent/netlink_message_test.cpp
  unit/net_agent/dhcp_lab_client_test.cpp unit/net_agent/firewall_policy_test.cpp)
target_include_directories(sbk-edge-net-agent-tests PRIVATE "${PROJECT_SOURCE_DIR}/platform/linux/src"
  "${PROJECT_SOURCE_DIR}/apps/net-agent")
target_link_libraries(sbk-edge-net-agent-tests PRIVATE sbk_edge_build_options sbk::edge::net_agent
  sbk::edge::config sbk::edge::platform_linux sbk_edge_net_agent_linux_lab nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-net-agent-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-net-agent-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS net_agent)

add_executable(sbk-edge-net-agent-lab unit/net_agent/net_agent_lab.cpp)
target_link_libraries(sbk-edge-net-agent-lab PRIVATE sbk_edge_build_options sbk::edge::net_agent
  sbk_edge_net_agent_linux_lab sbk::edge::manager_config_transport sbk::edge::config nlohmann_json::nlohmann_json)
if(SBK_EDGE_ENABLE_IPSEC_LAB)
  add_executable(sbk-edge-ipsec-vp02-lab lab/ipsec_vp02_lab.cpp)
  target_include_directories(sbk-edge-ipsec-vp02-lab PRIVATE "${PROJECT_SOURCE_DIR}/apps/net-agent")
  target_link_libraries(sbk-edge-ipsec-vp02-lab PRIVATE sbk_edge_build_options sbk_edge_net_agent_linux_lab
    sbk::edge::config sbk::edge::manager_config_transport)
endif()
add_test(NAME net-agent-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/net_agent_test.py"
  "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-net-agent-lab>"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/config/site/lab-2eth.hardware.json")
set_tests_properties(net-agent-process PROPERTIES TIMEOUT 50 LABELS net_agent)
add_test(NAME net-agent-netns COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/net_agent_netns_test.py"
  "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-net-agent-lab>"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/config/site/lab-2eth.hardware.json"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/config/net-agent")
set_tests_properties(net-agent-netns PROPERTIES TIMEOUT 100 LABELS "net_agent;netns" SKIP_RETURN_CODE 77)
add_test(NAME net-agent-dhcp-netns COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/integration/net_agent_dhcp_netns_test.py"
  "${PROJECT_SOURCE_DIR}/build/nt02-n3-tools"
  "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-net-agent-lab>"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/config/site/lab-2eth.hardware.json")
set_tests_properties(net-agent-dhcp-netns PROPERTIES TIMEOUT 110 LABELS "net_agent;netns" SKIP_RETURN_CODE 77)
add_test(NAME net-agent-firewall-netns COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/integration/net_agent_firewall_netns_test.py"
  "${PROJECT_SOURCE_DIR}/build/nt02-n3-tools" "${PROJECT_SOURCE_DIR}/build/evidence/nt03-f0/tools/root"
  "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-net-agent-lab>"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/config/site/lab-2eth.hardware.json")
set_tests_properties(net-agent-firewall-netns PROPERTIES TIMEOUT 100 LABELS "net_agent;netns;firewall" SKIP_RETURN_CODE 77)

add_executable(sbk-edge-config-owner-tests unit/manager/config_owner_test.cpp unit/manager/config_apply_test.cpp unit/manager/factory_reset_test.cpp)
target_include_directories(sbk-edge-config-owner-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${PROJECT_SOURCE_DIR}/apps/manager")
target_link_libraries(sbk-edge-config-owner-tests PRIVATE sbk_edge_build_options sbk::edge::config_owner
  sbk::edge::platform_linux nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-config-owner-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-config-owner-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  TEST_LIST sbk_edge_owner_cases PROPERTIES TIMEOUT 20 LABELS config_owner)
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/config_owner_labels.cmake")
add_executable(sbk-edge-config-owner-probe unit/manager/config_owner_process.cpp)
target_include_directories(sbk-edge-config-owner-probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-config-owner-probe PRIVATE sbk_edge_build_options sbk::edge::config_owner
  sbk::edge::platform_linux nlohmann_json::nlohmann_json)
target_compile_definitions(sbk-edge-config-owner-probe PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
add_test(NAME config-owner-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/config_owner_test.py"
  "$<TARGET_FILE:sbk-edge-config-owner-probe>")
set_tests_properties(config-owner-process PROPERTIES TIMEOUT 60 LABELS config_owner)
add_executable(sbk-edge-factory-reset-probe unit/manager/factory_reset_process.cpp)
target_include_directories(sbk-edge-factory-reset-probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-factory-reset-probe PRIVATE sbk_edge_build_options sbk::edge::config_owner
  sbk::edge::platform_linux nlohmann_json::nlohmann_json OpenSSL::Crypto)
target_compile_definitions(sbk-edge-factory-reset-probe PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
add_test(NAME factory-reset-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/factory_reset_test.py"
  "$<TARGET_FILE:sbk-edge-factory-reset-probe>")
set_tests_properties(factory-reset-process PROPERTIES TIMEOUT 90 LABELS config_owner)

add_executable(sbk-edge-site-config-tests unit/config/site_config_test.cpp)
target_link_libraries(sbk-edge-site-config-tests PRIVATE sbk_edge_build_options
  sbk::edge::config nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-site-config-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-site-config-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  PROPERTIES TIMEOUT 15 LABELS site_config)

add_executable(sbk-edge-file-store-tests unit/storage/file_config_store_test.cpp unit/storage/config_reset_test.cpp)
target_include_directories(sbk-edge-file-store-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${PROJECT_SOURCE_DIR}/libs/storage/src")
target_link_libraries(sbk-edge-file-store-tests PRIVATE sbk_edge_build_options sbk::edge::storage
  sbk::edge::platform_linux nlohmann_json::nlohmann_json GTest::gtest_main OpenSSL::Crypto)
target_compile_definitions(sbk-edge-file-store-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-file-store-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  PROPERTIES TIMEOUT 30 LABELS file_storage)
add_executable(sbk-edge-durable-files-tests unit/platform/durable_files_test.cpp)
target_include_directories(sbk-edge-durable-files-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-durable-files-tests PRIVATE sbk_edge_build_options sbk::edge::platform_linux GTest::gtest_main)
gtest_discover_tests(sbk-edge-durable-files-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  PROPERTIES TIMEOUT 15 LABELS file_storage)
add_executable(sbk-edge-file-store-probe unit/storage/file_store_process.cpp)
target_include_directories(sbk-edge-file-store-probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-file-store-probe PRIVATE sbk_edge_build_options sbk::edge::storage
  sbk::edge::platform_linux nlohmann_json::nlohmann_json)
add_test(NAME file-config-store-process COMMAND "${Python3_EXECUTABLE}"
  "${CMAKE_CURRENT_SOURCE_DIR}/integration/file_config_store_test.py" "$<TARGET_FILE:sbk-edge-file-store-probe>")
set_tests_properties(file-config-store-process PROPERTIES TIMEOUT 90 LABELS file_storage)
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

add_executable(sbk-edge-ipc-tests unit/ipc/codec_test.cpp unit/ipc/time_compatibility_test.cpp unit/ipc/projection_test.cpp)
target_include_directories(sbk-edge-ipc-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-ipc-tests PRIVATE sbk_edge_build_options sbk::edge::ipc sbk_edge_ipc_wire
  sbk::edge::platform_mock sbk::edge::platform_linux sbk::edge::runtime_core nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-ipc-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-ipc-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30 LABELS ipc)
if(SBK_EDGE_HOST_PROTOC)
  set(ipc_test_protoc "${SBK_EDGE_HOST_PROTOC}")
else()
  set(ipc_test_protoc "$<TARGET_FILE:protobuf::protoc>")
endif()
add_test(NAME ipc-protoc-contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unit/ipc/protoc_contract_test.py"
  "${CMAKE_COMMAND}" "${PROJECT_SOURCE_DIR}" "${ipc_test_protoc}" "${protobuf_VERSION}")
set_tests_properties(ipc-protoc-contract PROPERTIES TIMEOUT 30 LABELS ipc)
add_test(NAME ipc-schema-contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unit/ipc/schema_contract_test.py"
  "${PROJECT_BINARY_DIR}/libs/ipc/generated/runtime-read-v1.descriptor.pb"
  "${PROJECT_SOURCE_DIR}/tests/fixtures/ipc/v1/descriptor.sha256")
set_tests_properties(ipc-schema-contract PROPERTIES TIMEOUT 10 LABELS ipc)
add_test(NAME ipc-toolchain-contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unit/ipc/toolchain_contract_test.py"
  "${PROJECT_SOURCE_DIR}" "${CMAKE_COMMAND}")
set_tests_properties(ipc-toolchain-contract PROPERTIES TIMEOUT 90 LABELS ipc SKIP_RETURN_CODE 77)
add_executable(sbk-edge-ipc-query-tests unit/ipc/query_test.cpp)
target_include_directories(sbk-edge-ipc-query-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit"
  "${PROJECT_SOURCE_DIR}/libs/ipc/transport")
target_link_libraries(sbk-edge-ipc-query-tests PRIVATE sbk_edge_build_options sbk::edge::ipc_transport
  sbk::edge::lab_runtime sbk_edge_cppzmq sbk_edge_ipc_wire GTest::gtest_main)
target_compile_definitions(sbk-edge-ipc-query-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-ipc-query-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  TEST_LIST sbk_edge_query_cases PROPERTIES TIMEOUT 30 LABELS ipc_transport)
# CMake 3.28 GoogleTest flattens a multi-label property list during discovery.
# Apply it after the generated test include, so the TSan preset sees every case.
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/ipc_query_labels.cmake")
add_test(NAME ipc-query-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/ipc_query_test.py"
  "$<TARGET_FILE:sbk-edge-ipc-lab>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(ipc-query-process PROPERTIES TIMEOUT 30 LABELS ipc_transport)
add_executable(sbk-edge-ipc-status-tests unit/ipc/status_state_test.cpp unit/ipc/status_transport_test.cpp)
target_include_directories(sbk-edge-ipc-status-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${PROJECT_SOURCE_DIR}/libs/ipc/transport")
target_link_libraries(sbk-edge-ipc-status-tests PRIVATE sbk_edge_build_options sbk::edge::ipc_transport
  sbk::edge::lab_runtime sbk_edge_cppzmq sbk_edge_ipc_wire GTest::gtest_main)
target_compile_definitions(sbk-edge-ipc-status-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-ipc-status-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  TEST_LIST sbk_edge_status_cases PROPERTIES TIMEOUT 30 LABELS ipc_status)
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/ipc_status_labels.cmake")
add_test(NAME ipc-status-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/ipc_status_test.py"
  "$<TARGET_FILE:sbk-edge-ipc-lab>" "${PROJECT_SOURCE_DIR}")
set_tests_properties(ipc-status-process PROPERTIES TIMEOUT 30 LABELS ipc_status)
