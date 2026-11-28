find_package(Threads REQUIRED)

add_library(sbk_edge_net_agent STATIC network_apply.cpp network_participant.cpp ipsec_lifecycle.cpp)
add_library(sbk::edge::net_agent ALIAS sbk_edge_net_agent)
target_include_directories(sbk_edge_net_agent PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_net_agent PUBLIC sbk::edge::manager_config sbk::edge::domain
  PRIVATE sbk_edge_build_options Threads::Threads)

if(BUILD_TESTING)
  add_library(sbk_edge_net_agent_linux_lab STATIC linux_network_backend.cpp dhcp_lab_client.cpp firewall_policy.cpp
    nftables_lab.cpp)
  target_link_libraries(sbk_edge_net_agent_linux_lab PUBLIC sbk::edge::net_agent sbk::edge::platform_linux
    PRIVATE sbk_edge_build_options sbk::edge::config nlohmann_json::nlohmann_json)
  if(SBK_EDGE_ENABLE_IPSEC_LAB)
    target_sources(sbk_edge_net_agent_linux_lab PRIVATE linux_ipsec_backend.cpp)
    target_compile_definitions(sbk_edge_net_agent_linux_lab PUBLIC SBK_EDGE_ENABLE_IPSEC_LAB=1)
    target_link_libraries(sbk_edge_net_agent_linux_lab PRIVATE sbk_edge_vici_lab OpenSSL::Crypto)
  endif()
endif()
