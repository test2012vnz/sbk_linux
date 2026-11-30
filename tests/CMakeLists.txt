find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME supervisor-startup-maintenance COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/supervisor_startup_test.py")
set_tests_properties(supervisor-startup-maintenance PROPERTIES TIMEOUT 20 LABELS manager_polling)
add_test(NAME startup-reset-review-process COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/integration/startup_reset_review_test.py")
set_tests_properties(startup-reset-review-process PROPERTIES TIMEOUT 40 LABELS manager_polling)
include(GoogleTest)

add_executable(sbk-edge-polling-owner-tests unit/manager/polling_owner_test.cpp)
target_include_directories(sbk-edge-polling-owner-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit" "${PROJECT_SOURCE_DIR}/apps/manager")
target_link_libraries(sbk-edge-polling-owner-tests PRIVATE sbk_edge_build_options sbk::edge::polling_owner
  nlohmann_json::nlohmann_json GTest::gtest_main)
target_compile_definitions(sbk-edge-polling-owner-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
if(TARGET sbk_edge_device_polling)
  target_link_libraries(sbk-edge-polling-owner-tests PRIVATE sbk_edge_device_polling)
  target_compile_definitions(sbk-edge-polling-owner-tests PRIVATE SBK_EDGE_TEST_RUNTIME_POLLING=1)
endif()
gtest_discover_tests(sbk-edge-polling-owner-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 15 LABELS manager_polling)

add_executable(sbk-edge-manager-config-tests unit/ipc/manager_config_test.cpp
  unit/ipc/manager_config_lifetime_test.cpp unit/ipc/manager_config_pressure_test.cpp
  unit/ipc/credential_frame_test.cpp unit/ipc/credential_bundle_test.cpp)
target_include_directories(sbk-edge-manager-config-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit"
  "${PROJECT_SOURCE_DIR}/libs/ipc/transport" "${PROJECT_SOURCE_DIR}/libs/ipc/manager_config")
target_link_libraries(sbk-edge-manager-config-tests PRIVATE sbk_edge_build_options sbk::edge::manager_config_transport
  sbk::edge::ipc_transport sbk::edge::runtime_core sbk::edge::config_ipc_adapter
  sbk_edge_cppzmq nlohmann_json::nlohmann_json OpenSSL::Crypto GTest::gtest_main)
target_compile_definitions(sbk-edge-manager-config-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
gtest_discover_tests(sbk-edge-manager-config-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30 LABELS manager_config)
add_executable(sbk-edge-manager-config-lab "${PROJECT_SOURCE_DIR}/apps/manager/config_ipc_lab.cpp")
target_include_directories(sbk-edge-manager-config-lab PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-manager-config-lab PRIVATE sbk_edge_build_options sbk::edge::config_ipc_adapter
  sbk::edge::ipc_transport sbk::edge::polling_owner nlohmann_json::nlohmann_json)
target_compile_definitions(sbk-edge-manager-config-lab PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
install(TARGETS sbk-edge-manager-config-lab RUNTIME DESTINATION bin COMPONENT GatewayDevelopment)
add_test(NAME manager-config-process COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/integration/manager_config_test.py"
  "$<TARGET_FILE:sbk-edge-manager-config-lab>")
set_tests_properties(manager-config-process PROPERTIES TIMEOUT 45 LABELS manager_config)
add_test(NAME manager-config-schema-contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/unit/ipc/schema_contract_test.py"
  "${PROJECT_BINARY_DIR}/libs/ipc/generated/manager-config-v1.descriptor.pb"
  "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/ipc/manager_config/v1/descriptor.sha256")
set_tests_properties(manager-config-schema-contract PROPERTIES TIMEOUT 10 LABELS manager_config)

add_executable(sbk-edge-manager-unix-spike EXCLUDE_FROM_ALL lab/manager_unix_ipc_lab.cpp)
target_include_directories(sbk-edge-manager-unix-spike PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit")
target_link_libraries(sbk-edge-manager-unix-spike PRIVATE sbk_edge_build_options sbk::edge::config_ipc_adapter
  sbk_edge_ipc_clock sbk::edge::platform_linux nlohmann_json::nlohmann_json OpenSSL::Crypto)
target_compile_definitions(sbk-edge-manager-unix-spike PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")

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
add_executable(sbk-edge-qemu-wan-lan-load EXCLUDE_FROM_ALL qemu/wan-lan-256mib-load.cpp)
target_link_libraries(sbk-edge-qemu-wan-lan-load PRIVATE sbk_edge_build_options
  sbk::edge::ipc_transport sbk::edge::manager_config_transport)
if(SBK_EDGE_ENABLE_IPSEC_LAB)
  add_executable(sbk-edge-ipsec-vp02-lab lab/ipsec_vp02_lab.cpp)
  target_include_directories(sbk-edge-ipsec-vp02-lab PRIVATE "${PROJECT_SOURCE_DIR}/apps/net-agent")
  target_link_libraries(sbk-edge-ipsec-vp02-lab PRIVATE sbk_edge_build_options sbk_edge_net_agent_linux_lab
    sbk::edge::config sbk::edge::manager_config_transport)
  add_executable(sbk-edge-vp03-vici-credential-probe EXCLUDE_FROM_ALL lab/vp03_vici_credential_probe.cpp)
  target_link_libraries(sbk-edge-vp03-vici-credential-probe PRIVATE sbk_edge_build_options
    sbk_edge_vici_lab sbk::edge::vpn)
  add_executable(sbk-edge-vici-credential-tests unit/platform/vici_credential_test.cpp)
  target_link_libraries(sbk-edge-vici-credential-tests PRIVATE sbk_edge_build_options
    sbk_edge_vici_lab GTest::gtest_main)
  gtest_discover_tests(sbk-edge-vici-credential-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
    PROPERTIES TIMEOUT 15 LABELS vici_credentials)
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

add_executable(sbk-edge-vpn-credential-tests unit/vpn/credential_validation_test.cpp)
target_link_libraries(sbk-edge-vpn-credential-tests PRIVATE sbk_edge_build_options
  sbk::edge::vpn OpenSSL::Crypto GTest::gtest_main)
gtest_discover_tests(sbk-edge-vpn-credential-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  PROPERTIES TIMEOUT 15 LABELS vpn_credentials)

add_executable(sbk-edge-vpn-credential-store-tests unit/vpn/credential_store_test.cpp)
target_include_directories(sbk-edge-vpn-credential-store-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unit"
  "${PROJECT_SOURCE_DIR}/libs/vpn/src")
target_link_libraries(sbk-edge-vpn-credential-store-tests PRIVATE sbk_edge_build_options sbk::edge::vpn
  sbk::edge::platform_linux OpenSSL::Crypto GTest::gtest_main)
gtest_discover_tests(sbk-edge-vpn-credential-store-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST
  PROPERTIES TIMEOUT 15 LABELS vpn_credential_store)

add_executable(sbk-edge-vpn-credential-lab EXCLUDE_FROM_ALL lab/vpn_credential_lab.cpp)
target_include_directories(sbk-edge-vpn-credential-lab PRIVATE "${PROJECT_SOURCE_DIR}/libs/vpn/src")
target_link_libraries(sbk-edge-vpn-credential-lab PRIVATE sbk_edge_build_options sbk::edge::vpn
  sbk::edge::platform_linux nlohmann_json::nlohmann_json)
add_test(NAME vpn-credential-store-process COMMAND "${Python3_EXECUTABLE}" -B
  "${CMAKE_CURRENT_SOURCE_DIR}/integration/vpn_credential_store_test.py" "$<TARGET_FILE:sbk-edge-vpn-credential-lab>")
set_tests_properties(vpn-credential-store-process PROPERTIES TIMEOUT 45 LABELS vpn_credential_store SKIP_RETURN_CODE 77)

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
find_package(Threads REQUIRED)
add_executable(sbk-edge-device-snapshot-tests unit/domain/device_snapshot_test.cpp unit/domain/storage_feedback_test.cpp)
target_link_libraries(sbk-edge-device-snapshot-tests PRIVATE sbk_edge_build_options sbk::edge::domain GTest::gtest_main Threads::Threads)
gtest_discover_tests(sbk-edge-device-snapshot-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)

add_executable(sbk-edge-site-power-tests unit/control/site_power_test.cpp)
target_link_libraries(sbk-edge-site-power-tests PRIVATE sbk_edge_build_options sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-site-power-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
add_executable(sbk-edge-command-arbitration-tests unit/control/command_arbitration_test.cpp)
target_link_libraries(sbk-edge-command-arbitration-tests PRIVATE sbk_edge_build_options sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-command-arbitration-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
add_executable(sbk-edge-export-limits-tests unit/control/export_limits_test.cpp)
target_link_libraries(sbk-edge-export-limits-tests PRIVATE sbk_edge_build_options sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-export-limits-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
add_executable(sbk-edge-tou-tests unit/control/tou_schedule_test.cpp)
target_link_libraries(sbk-edge-tou-tests PRIVATE sbk_edge_build_options sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-tou-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
add_executable(sbk-edge-bess-dispatch-tests unit/control/bess_dispatch_test.cpp)
target_link_libraries(sbk-edge-bess-dispatch-tests PRIVATE sbk_edge_build_options sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-bess-dispatch-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
add_executable(sbk-edge-evn-projection-tests unit/protocols/evn_projection_test.cpp)
target_link_libraries(sbk-edge-evn-projection-tests PRIVATE sbk_edge_build_options sbk::edge::modbus_evn GTest::gtest_main)
gtest_discover_tests(sbk-edge-evn-projection-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
add_executable(sbk-edge-evn-control-tests unit/protocols/evn_control_test.cpp)
target_link_libraries(sbk-edge-evn-control-tests PRIVATE sbk_edge_build_options sbk::edge::modbus_evn sbk::edge::control GTest::gtest_main)
gtest_discover_tests(sbk-edge-evn-control-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
if(SBK_EDGE_ENABLE_IEC104_LAB)
  add_executable(sbk-edge-iec104-monitoring-tests unit/protocols/iec104_monitoring_test.cpp unit/protocols/iec104_control_test.cpp)
  target_link_libraries(sbk-edge-iec104-monitoring-tests PRIVATE sbk_edge_build_options sbk::edge::iec104 GTest::gtest_main)
  gtest_discover_tests(sbk-edge-iec104-monitoring-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
  add_executable(sbk-edge-iec104-listener-tests unit/protocols/iec104_listener_test.cpp)
  target_compile_definitions(sbk-edge-iec104-listener-tests PRIVATE SBK_EDGE_IEC104_LAB=1)
  target_include_directories(sbk-edge-iec104-listener-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/qemu")
  target_link_libraries(sbk-edge-iec104-listener-tests PRIVATE sbk_edge_build_options sbk::edge::iec104 sbk::edge::modbus_evn GTest::gtest_main Threads::Threads)
  gtest_discover_tests(sbk-edge-iec104-listener-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
  if(SBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB)
    add_executable(sbk-edge-iec104-archive-tests unit/protocols/iec104_archive_dependency_test.cpp unit/protocols/iec104_archive_store_test.cpp)
    target_link_libraries(sbk-edge-iec104-archive-tests PRIVATE sbk_edge_build_options sbk::edge::iec104_archive sbk::edge::sqlite_archive GTest::gtest_main)
    gtest_discover_tests(sbk-edge-iec104-archive-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
    if(NOT CMAKE_CROSSCOMPILING)
      find_package(Python3 REQUIRED COMPONENTS Interpreter)
      add_test(NAME iec104-connector-process COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/integration/iec104_connector_test.py" "$<TARGET_FILE:sbk-edge-connector>")
      add_test(NAME iec104-connector-ipc-process COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/integration/iec104_connector_test.py" "$<TARGET_FILE:sbk-edge-connector>"
        "$<TARGET_FILE:sbk-edge-ipc-lab>" "${PROJECT_SOURCE_DIR}/configs/lab/lab-1rs485-1eth.hardware.json")
      set_tests_properties(iec104-connector-process PROPERTIES TIMEOUT 15)
      set_tests_properties(iec104-connector-ipc-process PROPERTIES TIMEOUT 20)
      if(TARGET sbk_edge_modbus_rtu_lab AND TARGET sbk_edge_modbus_tcp_lab)
        add_test(NAME manager-runtime-polling-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/manager_polling_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json")
        set_tests_properties(manager-runtime-polling-process PROPERTIES TIMEOUT 60 LABELS manager_polling
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME gateway-managed-boot-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/gateway_boot_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json")
        set_tests_properties(gateway-managed-boot-process PROPERTIES TIMEOUT 90 LABELS manager_polling
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME gateway-startup-reset-process COMMAND "${Python3_EXECUTABLE}" -B
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/gateway_boot_test.py"
          "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
          "$<TARGET_FILE:sbk-edge-connector>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json" --reset)
        set_tests_properties(gateway-startup-reset-process PROPERTIES TIMEOUT 100 LABELS manager_polling
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
        add_test(NAME runtime-device-polling-process COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/integration/runtime_polling_test.py"
          "$<TARGET_FILE:sbk-edge-ipc-lab>" "$<TARGET_FILE:sbk-edge-connector>"
          "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-dv02-tcp-lab>"
          "${PROJECT_SOURCE_DIR}/configs/lab/lab-2rs485-2eth.hardware.json")
        set_tests_properties(runtime-device-polling-process PROPERTIES TIMEOUT 45 LABELS runtime_polling
          ENVIRONMENT "LD_LIBRARY_PATH=${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu")
      endif()
    endif()
  endif()
endif()
add_executable(sbk-edge-solarbk-registers-tests unit/protocols/solarbk_registers_test.cpp unit/protocols/solarbk_input_map_test.cpp
  unit/protocols/solarbk_control_test.cpp)
target_link_libraries(sbk-edge-solarbk-registers-tests PRIVATE sbk_edge_build_options sbk::edge::modbus_solarbk GTest::gtest_main)
gtest_discover_tests(sbk-edge-solarbk-registers-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
if(SBK_EDGE_ENABLE_RTU_LAB AND SBK_EDGE_ENABLE_TCP_LAB)
  add_executable(sbk-edge-ct01-site-power-lab EXCLUDE_FROM_ALL qemu/ct01-site-power-lab.cpp)
  target_link_libraries(sbk-edge-ct01-site-power-lab PRIVATE sbk_edge_build_options sbk::edge::control sbk::edge::modbus_evn sbk::edge::modbus_solarbk
    nlohmann_json::nlohmann_json Threads::Threads)
  if(SBK_EDGE_ENABLE_IEC104_LAB)
    target_link_libraries(sbk-edge-ct01-site-power-lab PRIVATE sbk::edge::iec104)
    target_compile_definitions(sbk-edge-ct01-site-power-lab PRIVATE SBK_EDGE_IEC104_LAB=1)
  endif()
  if(SBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB)
    target_link_libraries(sbk-edge-ct01-site-power-lab PRIVATE sbk::edge::iec104_archive)
    target_compile_definitions(sbk-edge-ct01-site-power-lab PRIVATE SBK_EDGE_IEC104_ARCHIVE_LAB=1)
  endif()
endif()

add_executable(sbk-edge-device-profile-tests unit/profiles/modbus_read_profile_test.cpp)
target_include_directories(sbk-edge-device-profile-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
target_compile_definitions(sbk-edge-device-profile-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
target_link_libraries(sbk-edge-device-profile-tests PRIVATE sbk_edge_build_options sbk::edge::profiles GTest::gtest_main)
gtest_discover_tests(sbk-edge-device-profile-tests NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)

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
