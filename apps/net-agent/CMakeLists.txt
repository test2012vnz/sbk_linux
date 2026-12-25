find_package(Threads REQUIRED)

add_library(sbk_edge_net_agent STATIC network_apply.cpp network_participant.cpp ipsec_lifecycle.cpp
  ipsec_credential_coordinator.cpp uplink_failover.cpp uplink_switch_coordinator.cpp)
add_library(sbk::edge::net_agent ALIAS sbk_edge_net_agent)
target_include_directories(sbk_edge_net_agent PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_net_agent PUBLIC sbk::edge::manager_config sbk::edge::domain
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json Threads::Threads)

if(SBK_EDGE_ENABLE_CONFIG_OWNER_PRODUCTION)
  add_executable(sbk-edge-net-agent production_main.cpp)
  target_link_libraries(sbk-edge-net-agent PRIVATE sbk_edge_build_options sbk::edge::manager_config_transport
    sbk::edge::net_agent sbk::edge::config sbk::edge::platform_linux nlohmann_json::nlohmann_json)
  if(SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION)
    target_compile_definitions(sbk-edge-net-agent PRIVATE SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION=1)
    target_link_libraries(sbk-edge-net-agent PRIVATE sbk_edge_net_agent_linux_lab)
  endif()
  if(SBK_EDGE_BUILD_VARIANT STREQUAL "production")
    install(TARGETS sbk-edge-net-agent RUNTIME DESTINATION bin COMPONENT ProductionNetAgent)
    install(FILES "${PROJECT_SOURCE_DIR}/packaging/service/production-wan.example.json"
      DESTINATION share/sbk-edge/examples/service COMPONENT ProductionNetAgent)
    if(SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION)
      configure_file("${PROJECT_SOURCE_DIR}/tests/fixtures/config/net-agent/dhcp_event.py" dhcp-event @ONLY NEWLINE_STYLE UNIX)
      install(PROGRAMS "${CMAKE_CURRENT_BINARY_DIR}/dhcp-event" DESTINATION libexec/sbk-edge COMPONENT ProductionNetAgent)
    endif()
  endif()
endif()

if(BUILD_TESTING OR SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION)
  add_library(sbk_edge_net_agent_linux_lab STATIC linux_network_backend.cpp dhcp_lab_client.cpp firewall_policy.cpp
    nftables_lab.cpp)
  target_link_libraries(sbk_edge_net_agent_linux_lab PUBLIC sbk::edge::net_agent sbk::edge::platform_linux
    nlohmann_json::nlohmann_json PRIVATE sbk_edge_build_options sbk::edge::config)
  if(SBK_EDGE_ENABLE_IPSEC_LAB OR SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION)
    target_sources(sbk_edge_net_agent_linux_lab PRIVATE linux_ipsec_backend.cpp)
    target_compile_definitions(sbk_edge_net_agent_linux_lab PUBLIC SBK_EDGE_ENABLE_IPSEC_LAB=1)
    target_link_libraries(sbk_edge_net_agent_linux_lab PRIVATE sbk_edge_vici_lab OpenSSL::Crypto)
  endif()
endif()
