add_library(sbk_edge_runtime_core STATIC runtime_core.cpp)
add_library(sbk::edge::runtime_core ALIAS sbk_edge_runtime_core)
target_include_directories(sbk_edge_runtime_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_runtime_core PUBLIC sbk::edge::config sbk::edge::platform
  PRIVATE sbk_edge_build_options)

add_library(sbk_edge_production_runtime STATIC production_runtime.cpp)
target_link_libraries(sbk_edge_production_runtime PUBLIC sbk::edge::runtime_core
  PRIVATE sbk_edge_build_options sbk::edge::linux_ethernet sbk::edge::platform_linux)

add_executable(sbk-edge-runtime-production production_main.cpp)
target_link_libraries(sbk-edge-runtime-production PRIVATE sbk_edge_production_runtime sbk::edge::platform_linux
  sbk::edge::ipc_transport sbk_edge_build_options nlohmann_json::nlohmann_json)
if(SBK_EDGE_BUILD_VARIANT STREQUAL "production")
  install(TARGETS sbk-edge-runtime-production RUNTIME DESTINATION bin COMPONENT Runtime)
endif()

if(SBK_EDGE_BUILD_VARIANT STREQUAL "development")
  add_library(sbk_edge_lab_runtime STATIC lab_runtime.cpp)
  add_library(sbk::edge::lab_runtime ALIAS sbk_edge_lab_runtime)
  target_include_directories(sbk_edge_lab_runtime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(sbk_edge_lab_runtime PUBLIC sbk::edge::runtime_core sbk::edge::platform_mock
    sbk::edge::platform_linux PRIVATE sbk_edge_build_options)

  add_executable(sbk-edge-runtime main.cpp lab_process.cpp)
  target_link_libraries(sbk-edge-runtime PRIVATE
    sbk_edge_build_options sbk::edge::config sbk::edge::lab_runtime sbk::edge::platform_linux
    nlohmann_json::nlohmann_json spdlog::spdlog)
  target_compile_definitions(sbk-edge-runtime PRIVATE SBK_EDGE_ENABLE_LAB_CLI=1)
  target_compile_definitions(sbk-edge-runtime PRIVATE SBK_EDGE_VERSION="${PROJECT_VERSION}")
  install(TARGETS sbk-edge-runtime RUNTIME DESTINATION bin COMPONENT Runtime)
  # Separate development composition; deliberately no install rule.
  add_executable(sbk-edge-ipc-lab ipc_lab.cpp)
  target_link_libraries(sbk-edge-ipc-lab PRIVATE sbk_edge_build_options
    sbk::edge::lab_runtime sbk::edge::ipc_transport nlohmann_json::nlohmann_json)
  option(SBK_EDGE_ENABLE_LINUX_PORTS_LAB "Build the read-only P3 Linux port observer" OFF)
  if(SBK_EDGE_ENABLE_LINUX_PORTS_LAB)
    add_executable(sbk-edge-linux-ports-lab linux_ports_lab.cpp
      "${PROJECT_SOURCE_DIR}/platform/linux/src/port_observer.cpp")
    target_link_libraries(sbk-edge-linux-ports-lab PRIVATE sbk_edge_build_options
      sbk::edge::config sbk::edge::platform_linux sbk::edge::linux_ethernet sbk::edge::ipc_transport)
  endif()
endif()
