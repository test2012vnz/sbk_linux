cmake_minimum_required(VERSION 3.25)
project(sbk_pl10_lab LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
get_filename_component(SBK_PL10_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
# A separate build tree keeps PL10 independent of the live gateway/OTA build.
add_subdirectory("${SBK_PL10_ROOT}" "${CMAKE_BINARY_DIR}/sbk" EXCLUDE_FROM_ALL)
if(NOT TARGET sbk_edge_hardware_capabilities)
  add_subdirectory("${SBK_PL10_ROOT}/apps/manager/web" "${CMAKE_BINARY_DIR}/manager-web")
endif()
enable_testing()
add_executable(sbk-edge-hardware-capabilities-tests capabilities_test.cpp)
target_link_libraries(sbk-edge-hardware-capabilities-tests PRIVATE sbk::edge::hardware_capabilities
  sbk_edge_build_options sbk_edge_ipc_wire sbk::edge::config sbk::edge::platform_mock sbk::edge::lab_runtime GTest::gtest_main nlohmann_json::nlohmann_json)
target_link_libraries(sbk-edge-hardware-capabilities-tests PRIVATE nlohmann_json_schema_validator::validator)
target_include_directories(sbk-edge-hardware-capabilities-tests PRIVATE "${SBK_PL10_ROOT}/tests/unit")
target_compile_definitions(sbk-edge-hardware-capabilities-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${SBK_PL10_ROOT}")
add_executable(sbk-edge-hardware-capabilities-lab capabilities_lab.cpp)
target_link_libraries(sbk-edge-hardware-capabilities-lab PRIVATE sbk::edge::hardware_capabilities
  sbk_edge_build_options nlohmann_json::nlohmann_json)
add_test(NAME pl10-capabilities-unit COMMAND sbk-edge-hardware-capabilities-tests)
add_executable(sbk-edge-horus-uart-metadata-tests horus_uart_metadata_test.cpp)
target_include_directories(sbk-edge-horus-uart-metadata-tests PRIVATE "${SBK_PL10_ROOT}/platform/linux/src")
target_link_libraries(sbk-edge-horus-uart-metadata-tests PRIVATE sbk::edge::linux_ethernet
  sbk_edge_build_options GTest::gtest_main)
add_test(NAME horus-uart-metadata-unit COMMAND sbk-edge-horus-uart-metadata-tests)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME manager-hardware-capabilities-process
  COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/capabilities_process_test.py"
    "$<TARGET_FILE:sbk-edge-hardware-capabilities-lab>" "$<TARGET_FILE:sbk-edge-ipc-lab>" "${SBK_PL10_ROOT}")
set_tests_properties(manager-hardware-capabilities-process PROPERTIES TIMEOUT 100)
if(SBK_EDGE_ENABLE_MANAGER_WEB)
  find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto)
  add_executable(sbk-edge-web-shutdown-tests trantor_shutdown_test.cpp)
  target_link_libraries(sbk-edge-web-shutdown-tests PRIVATE trantor sbk_edge_build_options GTest::gtest_main)
  add_test(NAME pl10-trantor-shutdown COMMAND sbk-edge-web-shutdown-tests)
  set_tests_properties(pl10-trantor-shutdown PROPERTIES TIMEOUT 60)
  add_executable(sbk-edge-web-session-tests session_authority_test.cpp web_boundary_test.cpp)
  target_include_directories(sbk-edge-web-session-tests PRIVATE "${SBK_PL10_ROOT}/apps/manager/web")
  target_link_libraries(sbk-edge-web-session-tests PRIVATE sbk_edge_web_auth sbk_edge_build_options
    GTest::gtest_main nlohmann_json::nlohmann_json nlohmann_json_schema_validator::validator OpenSSL::Crypto)
  target_compile_definitions(sbk-edge-web-session-tests PRIVATE SBK_EDGE_SOURCE_ROOT="${SBK_PL10_ROOT}")
  add_test(NAME pl10-web-provisioning
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/provisioning_test.py" "${SBK_PL10_ROOT}")
  add_test(NAME pl10-web-session-unit COMMAND sbk-edge-web-session-tests)
  add_test(NAME pl10-https-auth-process
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/https_test.py"
      "$<TARGET_FILE:sbk-edge-manager-web>" "$<TARGET_FILE:sbk-edge-ipc-lab>" "${SBK_PL10_ROOT}")
  set_tests_properties(pl10-https-auth-process PROPERTIES TIMEOUT 180)
  if(TARGET sbk-edge-manager-config-lab)
    add_test(NAME pl10-network-read-process
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/network_read_test.py"
        "$<TARGET_FILE:sbk-edge-manager-web>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
        "$<TARGET_FILE:sbk-edge-manager-config-lab>" "${SBK_PL10_ROOT}")
    set_tests_properties(pl10-network-read-process PROPERTIES TIMEOUT 80)
  endif()
  if(TARGET sbk-edge-net-agent-lab AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME pl10-network-observed-netns
      COMMAND "${CMAKE_COMMAND}" -E env "PL10_OBSERVED_WEB=$<TARGET_FILE:sbk-edge-manager-web>"
        "PL10_OBSERVED_IPC=$<TARGET_FILE:sbk-edge-ipc-lab>"
        "${Python3_EXECUTABLE}" -B "${SBK_PL10_ROOT}/tests/integration/net_agent_dhcp_netns_test.py"
        "${SBK_PL10_ROOT}/build/nt02-n3-tools" "$<TARGET_FILE:sbk-edge-manager-config-lab>"
        "$<TARGET_FILE:sbk-edge-net-agent-lab>" "${SBK_PL10_ROOT}/tests/fixtures/config/site/lab-2eth.hardware.json"
        test_network_observed_https)
    set_tests_properties(pl10-network-observed-netns PROPERTIES TIMEOUT 105 SKIP_RETURN_CODE 77 LABELS "net_agent;netns")
    add_test(NAME pl10-network-wan-write-netns
      COMMAND "${CMAKE_COMMAND}" -E env "PL10_OBSERVED_WEB=$<TARGET_FILE:sbk-edge-manager-web>"
        "PL10_OBSERVED_IPC=$<TARGET_FILE:sbk-edge-ipc-lab>"
        "${Python3_EXECUTABLE}" -B "${SBK_PL10_ROOT}/tests/integration/net_agent_dhcp_netns_test.py"
        "${SBK_PL10_ROOT}/build/nt02-n3-tools" "$<TARGET_FILE:sbk-edge-manager-config-lab>"
        "$<TARGET_FILE:sbk-edge-net-agent-lab>" "${SBK_PL10_ROOT}/tests/fixtures/config/site/lab-2eth.hardware.json"
        test_wan_write_https)
    set_tests_properties(pl10-network-wan-write-netns PROPERTIES TIMEOUT 105 SKIP_RETURN_CODE 77 LABELS "net_agent;netns")
    if(TARGET sbk-edge-ipsec-vp02-lab)
      foreach(policy firewall ipsec)
        add_test(NAME pl10-network-wan-schema2-${policy}
          COMMAND "${CMAKE_COMMAND}" -E env "PL10_OBSERVED_WEB=$<TARGET_FILE:sbk-edge-manager-web>"
            "PL10_OBSERVED_IPC=$<TARGET_FILE:sbk-edge-ipc-lab>" "WAN2_AGENT=$<TARGET_FILE:sbk-edge-ipsec-vp02-lab>"
            "${Python3_EXECUTABLE}" -B "${SBK_PL10_ROOT}/tests/integration/net_agent_dhcp_netns_test.py"
            "${SBK_PL10_ROOT}/build/nt02-n3-tools" "$<TARGET_FILE:sbk-edge-manager-config-lab>"
            "$<TARGET_FILE:sbk-edge-net-agent-lab>" "${SBK_PL10_ROOT}/tests/fixtures/config/site/lab-2eth.hardware.json"
            test_wan_schema2_${policy})
        set_tests_properties(pl10-network-wan-schema2-${policy} PROPERTIES TIMEOUT 175 SKIP_RETURN_CODE 77 LABELS "net_agent;netns;wan_schema2")
      endforeach()
    endif()
  endif()
  add_test(NAME p3-production-ports-https
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/p3_production_ports_test.py"
      "$<TARGET_FILE:sbk-edge-manager-web>" "$<TARGET_FILE:sbk-edge-runtime-production>"
      "$<TARGET_FILE:sbk-edge-ipc-lab>" "${SBK_PL10_ROOT}")
  set_tests_properties(p3-production-ports-https PROPERTIES TIMEOUT 90)
  if(NOT CMAKE_CROSSCOMPILING)
    add_test(NAME pl10-https-lan-process
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/https_lan_test.py"
        "$<TARGET_FILE:sbk-edge-manager-web>" "$<TARGET_FILE:sbk-edge-runtime-production>"
        "$<TARGET_FILE:sbk-edge-ipc-lab>" "${SBK_PL10_ROOT}")
    set_tests_properties(pl10-https-lan-process PROPERTIES TIMEOUT 130 SKIP_RETURN_CODE 77)
    add_test(NAME p3-production-ports-split-uid
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/p3_split_uid_test.py"
        "$<TARGET_FILE:sbk-edge-manager-web>" "$<TARGET_FILE:sbk-edge-runtime-production>"
        "$<TARGET_FILE:sbk-edge-ipc-lab>" "${SBK_PL10_ROOT}")
    set_tests_properties(p3-production-ports-split-uid PROPERTIES TIMEOUT 150 SKIP_RETURN_CODE 77 LABELS service_permissions)
    add_test(NAME p3-production-ports-launcher
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/p3_production_launcher_process.py"
        "$<TARGET_FILE:sbk-edge-ipc-lab>" "${SBK_PL10_ROOT}")
    set_tests_properties(p3-production-ports-launcher PROPERTIES TIMEOUT 150 SKIP_RETURN_CODE 77 LABELS service_permissions)
    add_test(NAME mx05-production-launcher-process
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/mx05_production_launcher_test.py"
        "$<TARGET_FILE:sbk-edge-ipc-lab>" "${SBK_PL10_ROOT}")
    set_tests_properties(mx05-production-launcher-process PROPERTIES TIMEOUT 150 SKIP_RETURN_CODE 77 LABELS "mx05;service_permissions")
    add_test(NAME mx05-production-evn-lan-process
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/mx05_evn_lan_test.py"
        "$<TARGET_FILE:sbk-edge-ipc-lab>" "${SBK_PL10_ROOT}")
    set_tests_properties(mx05-production-evn-lan-process PROPERTIES TIMEOUT 150 SKIP_RETURN_CODE 77 LABELS "mx05;service_permissions;netns")
  endif()
  add_test(NAME horus-ports-https
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/horus_ports_test.py"
      "$<TARGET_FILE:sbk-edge-manager-web>" "$<TARGET_FILE:sbk-edge-runtime-production>"
      "$<TARGET_FILE:sbk-edge-ipc-lab>" "${SBK_PL10_ROOT}")
  set_tests_properties(horus-ports-https PROPERTIES TIMEOUT 120)
  if(TARGET sbk-edge-linux-ports-lab)
    add_test(NAME p3-linux-ports-process
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/p3_ports_test.py"
        "$<TARGET_FILE:sbk-edge-manager-web>" "$<TARGET_FILE:sbk-edge-linux-ports-lab>"
        "$<TARGET_FILE:sbk-edge-ipc-lab>" "${SBK_PL10_ROOT}")
    set_tests_properties(p3-linux-ports-process PROPERTIES TIMEOUT 100)
  endif()
  if(SBK_EDGE_ENABLE_MX05_LAB AND TARGET sbk-edge-runtime-service AND TARGET sbk-edge-dv01-rtu-lab)
    add_test(NAME mx05-web-api-process
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/mx05_web_test.py"
        "$<TARGET_FILE:sbk-edge-manager-config-lab>" "$<TARGET_FILE:sbk-edge-runtime-service>"
        "$<TARGET_FILE:sbk-edge-ipc-lab>" "$<TARGET_FILE:sbk-edge-dv01-rtu-lab>" "$<TARGET_FILE:sbk-edge-manager-web>")
    set_tests_properties(mx05-web-api-process PROPERTIES TIMEOUT 150 LABELS mx05)
  endif()
  if(TARGET sbk-edge-ota-transfer)
    add_test(NAME rl10-ota-ingress-process
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/ota_ingress_test.py"
        "$<TARGET_FILE:sbk-edge-manager-web>" "$<TARGET_FILE:sbk-edge-ipc-lab>"
        "$<TARGET_FILE:sbk-edge-ota-transfer>" "${SBK_PL10_ROOT}")
    set_tests_properties(rl10-ota-ingress-process PROPERTIES TIMEOUT 100)
  endif()
endif()
