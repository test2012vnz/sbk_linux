find_package(Threads REQUIRED)
find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto)
add_library(sbk_edge_hardware_capabilities STATIC hardware_capabilities.cpp)
add_library(sbk::edge::hardware_capabilities ALIAS sbk_edge_hardware_capabilities)
target_include_directories(sbk_edge_hardware_capabilities PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_hardware_capabilities PUBLIC sbk::edge::ipc_transport
  PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json Threads::Threads)

if(NOT TARGET sbk_edge_web_auth)
  add_library(sbk_edge_web_auth STATIC session_authority.cpp secure_input.cpp tls_credential_check.cpp)
  add_library(sbk::edge::web_auth ALIAS sbk_edge_web_auth)
  target_include_directories(sbk_edge_web_auth PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(sbk_edge_web_auth PUBLIC sbk::edge::platform_linux
    PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto Threads::Threads)
endif()

if(NOT TARGET sbk_edge_web_api_router AND TARGET sbk::edge::commissioning AND TARGET sbk::edge::update_state)
  add_library(sbk_edge_web_api_router STATIC api_router.cpp spa_assets.cpp web_stack.cpp)
  add_library(sbk::edge::web_api_router ALIAS sbk_edge_web_api_router)
  target_include_directories(sbk_edge_web_api_router PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(sbk_edge_web_api_router PUBLIC sbk::edge::web_auth sbk::edge::commissioning sbk::edge::update_state
    sbk::edge::platform_linux
    PRIVATE sbk_edge_build_options nlohmann_json::nlohmann_json OpenSSL::Crypto Threads::Threads)
endif()

# Chặng 4B: adapter HistoryQueryProvider thật trên HistoryStore (OP01). Tách target riêng vì sbk_edge_history chỉ tồn tại khi
# SBK_EDGE_ENABLE_HISTORY_STORAGE=ON; không có thì router vẫn build và route history trả 503.
if(TARGET sbk_edge_history AND NOT TARGET sbk_edge_web_history_adapter)
  add_library(sbk_edge_web_history_adapter STATIC history_query_adapter.cpp)
  add_library(sbk::edge::web_history_adapter ALIAS sbk_edge_web_history_adapter)
  target_include_directories(sbk_edge_web_history_adapter PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(sbk_edge_web_history_adapter PUBLIC sbk_edge_history PRIVATE sbk_edge_build_options)
endif()

if(SBK_EDGE_ENABLE_MANAGER_WEB)
  find_package(OpenSSL 3.0 REQUIRED COMPONENTS SSL Crypto)
  include(cmake/HttpDependencies.cmake)
  sbk_edge_http_dependencies()
  add_executable(sbk-edge-manager-web https_main.cpp mx05_alarms.cpp network_view.cpp wan_view.cpp config_backup_web.cpp)
  target_link_libraries(sbk-edge-manager-web PRIVATE sbk_edge_build_options
    sbk::edge::hardware_capabilities sbk_edge_web_auth sbk::edge::manager_config_transport sbk_edge_config_backup_transport
    Drogon::Drogon OpenSSL::SSL nlohmann_json::nlohmann_json)
  if(TARGET sbk_edge_web_api_router)
    target_link_libraries(sbk-edge-manager-web PRIVATE sbk::edge::web_api_router)
    target_compile_definitions(sbk-edge-manager-web PRIVATE SBK_EDGE_WEB_API_ROUTER=1)
  endif()
  if(SBK_EDGE_ENABLE_MX05_LAB OR SBK_EDGE_ENABLE_MX05_PRODUCTION)
    target_compile_definitions(sbk-edge-manager-web PRIVATE SBK_EDGE_ENABLE_MX05_WEB)
  endif()
  if(SBK_EDGE_ENABLE_MX05_PRODUCTION)
    target_compile_definitions(sbk-edge-manager-web PRIVATE SBK_EDGE_ENABLE_MX05_LAN)
  endif()
  if(TARGET sbk_edge_ota_ingress)
    target_sources(sbk-edge-manager-web PRIVATE ota_upload.cpp)
    target_compile_definitions(sbk-edge-manager-web PRIVATE SBK_EDGE_OTA_UPLOAD=1)
    target_link_libraries(sbk-edge-manager-web PRIVATE sbk_edge_ota_ingress)
  endif()
  install(TARGETS sbk-edge-manager-web RUNTIME DESTINATION bin COMPONENT ManagerWeb)
  if(EXISTS "${PROJECT_SOURCE_DIR}/web_ui/dist/index.html")
    install(DIRECTORY "${PROJECT_SOURCE_DIR}/web_ui/dist/" DESTINATION share/sbk-edge/web_ui COMPONENT ManagerWeb)
  endif()
  if(SBK_EDGE_ENABLE_HORUS_OTA_BENCH)
    add_executable(sbk-edge-horus-web https_main.cpp ota_upload.cpp)
    target_include_directories(sbk-edge-horus-web PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_compile_definitions(sbk-edge-horus-web PRIVATE SBK_EDGE_HORUS_WEB=1 SBK_EDGE_OTA_UPLOAD=1)
    target_link_libraries(sbk-edge-horus-web PRIVATE sbk_edge_build_options sbk_edge_web_auth sbk_edge_ota_ingress sbk::edge::ipc_transport
      Drogon::Drogon OpenSSL::SSL nlohmann_json::nlohmann_json)
    if(SBK_EDGE_ENABLE_MX05_PRODUCTION)
      target_sources(sbk-edge-horus-web PRIVATE mx05_alarms.cpp)
      target_compile_definitions(sbk-edge-horus-web PRIVATE SBK_EDGE_ENABLE_MX05_WEB SBK_EDGE_ENABLE_MX05_LAN)
      target_link_libraries(sbk-edge-horus-web PRIVATE sbk::edge::hardware_capabilities sbk::edge::manager_config_transport)
    endif()
    if(SBK_EDGE_ENABLE_WAN_BACKEND_PRODUCTION)
      target_sources(sbk-edge-horus-web PRIVATE network_view.cpp wan_view.cpp)
      target_compile_definitions(sbk-edge-horus-web PRIVATE SBK_EDGE_HORUS_WAN_BENCH=1)
      target_link_libraries(sbk-edge-horus-web PRIVATE sbk::edge::hardware_capabilities sbk::edge::manager_config_transport)
    endif()
    install(TARGETS sbk-edge-horus-web RUNTIME DESTINATION bin COMPONENT ManagerWeb)
    set(horus_web_units "${PROJECT_SOURCE_DIR}/packaging/buildroot/board/horus-r1-ota-bench/overlay/etc/systemd/system")
    install(FILES "${PROJECT_SOURCE_DIR}/web_ui/horus-ota.html" DESTINATION share/sbk-edge COMPONENT ManagerWeb)
    install(PROGRAMS "${PROJECT_SOURCE_DIR}/packaging/service/sbk-horus-web-ota.py"
      "${PROJECT_SOURCE_DIR}/packaging/service/sbk-horus-web-provision.py"
      "${PROJECT_SOURCE_DIR}/tools/provision-web-users.py" DESTINATION libexec/sbk-edge COMPONENT ManagerWeb)
    install(FILES "${horus_web_units}/sbk-horus-web.service" "${horus_web_units}/sbk-horus-web-ota.service"
      DESTINATION lib/systemd/system COMPONENT ManagerWeb)
  endif()
endif()
