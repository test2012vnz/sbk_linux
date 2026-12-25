add_library(sbk_edge_modbus_evn STATIC src/evn_registers.cpp src/evn_read_tcp.cpp)
add_library(sbk::edge::modbus_evn ALIAS sbk_edge_modbus_evn)
target_include_directories(sbk_edge_modbus_evn PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_modbus_evn PUBLIC sbk::edge::northbound PRIVATE sbk_edge_build_options)

add_library(sbk_edge_modbus_solarbk STATIC src/solarbk_registers.cpp src/solarbk_control.cpp)
add_library(sbk::edge::modbus_solarbk ALIAS sbk_edge_modbus_solarbk)
target_include_directories(sbk_edge_modbus_solarbk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_modbus_solarbk PUBLIC sbk::edge::control PRIVATE sbk_edge_build_options)

if(NOT BUILD_TESTING AND NOT SBK_EDGE_ENABLE_MX05_PRODUCTION AND NOT (SBK_EDGE_HORUS_PL10_STAGE AND SBK_EDGE_ENABLE_HORUS_OTA_BENCH))
  return()
endif()

option(SBK_EDGE_ENABLE_RTU_LAB "Build the PTY-only Modbus RTU lab transport" OFF)
if(NOT SBK_EDGE_ENABLE_RTU_LAB AND NOT SBK_EDGE_ENABLE_TCP_LAB AND NOT SBK_EDGE_ENABLE_MX05_PRODUCTION)
  return()
endif()

find_package(Threads REQUIRED)

set(SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT "" CACHE PATH "Extracted target libmodbus 3.1.10 package root")
if(NOT IS_DIRECTORY "${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/include/modbus")
  message(FATAL_ERROR "SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT must contain the pinned libmodbus development package")
endif()
set(modbus_library "${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/lib/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu/libmodbus.so")
if(NOT EXISTS "${modbus_library}")
  message(FATAL_ERROR "Expected target libmodbus shared library at ${modbus_library}")
endif()

add_library(sbk_edge_libmodbus_lab INTERFACE)
target_include_directories(sbk_edge_libmodbus_lab SYSTEM INTERFACE "${SBK_EDGE_RTU_LAB_DEPENDENCY_ROOT}/usr/include/modbus")
target_link_libraries(sbk_edge_libmodbus_lab INTERFACE "${modbus_library}")

if(SBK_EDGE_ENABLE_RTU_LAB)
  add_library(sbk_edge_modbus_rtu_lab STATIC src/pty_rtu_pool.cpp)
  add_library(sbk::edge::modbus_rtu_lab ALIAS sbk_edge_modbus_rtu_lab)
  target_include_directories(sbk_edge_modbus_rtu_lab PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(sbk_edge_modbus_rtu_lab PUBLIC sbk::edge::platform PRIVATE sbk_edge_build_options sbk_edge_libmodbus_lab)
endif()

if(BUILD_TESTING AND SBK_EDGE_ENABLE_RTU_LAB)
  add_executable(sbk-edge-dv01-rtu-lab "${PROJECT_SOURCE_DIR}/tests/qemu/dv01-rtu-lab.cpp")
  target_include_directories(sbk-edge-dv01-rtu-lab PRIVATE "${PROJECT_SOURCE_DIR}/tests/fixtures")
  target_link_libraries(sbk-edge-dv01-rtu-lab PRIVATE sbk_edge_build_options sbk::edge::modbus_rtu_lab
    sbk::edge::config sbk::edge::profiles nlohmann_json::nlohmann_json Threads::Threads util sbk_edge_libmodbus_lab)
  set_target_properties(sbk-edge-dv01-rtu-lab PROPERTIES SKIP_BUILD_RPATH TRUE)
endif()

if(SBK_EDGE_ENABLE_TCP_LAB OR SBK_EDGE_ENABLE_MX05_PRODUCTION)
  add_library(sbk_edge_modbus_tcp_lab STATIC src/tcp_pool.cpp)
  add_library(sbk::edge::modbus_tcp ALIAS sbk_edge_modbus_tcp_lab)
  add_library(sbk::edge::modbus_tcp_lab ALIAS sbk_edge_modbus_tcp_lab)
  target_include_directories(sbk_edge_modbus_tcp_lab PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(sbk_edge_modbus_tcp_lab PUBLIC sbk::edge::platform PRIVATE sbk_edge_build_options sbk_edge_libmodbus_lab)
endif()

if(BUILD_TESTING AND SBK_EDGE_ENABLE_TCP_LAB)
  add_executable(sbk-edge-dv02-tcp-lab "${PROJECT_SOURCE_DIR}/tests/qemu/dv02-tcp-lab.cpp")
  target_include_directories(sbk-edge-dv02-tcp-lab PRIVATE "${PROJECT_SOURCE_DIR}/tests/fixtures")
  target_link_libraries(sbk-edge-dv02-tcp-lab PRIVATE sbk_edge_build_options sbk::edge::modbus_tcp_lab
    sbk::edge::transport_scheduler sbk::edge::profiles sbk::edge::control nlohmann_json::nlohmann_json Threads::Threads sbk_edge_libmodbus_lab)
  set_target_properties(sbk-edge-dv02-tcp-lab PROPERTIES SKIP_BUILD_RPATH TRUE)

  add_executable(sbk-edge-dv06-fleet-lab "${PROJECT_SOURCE_DIR}/tests/qemu/dv06-fleet-lab.cpp")
  target_include_directories(sbk-edge-dv06-fleet-lab PRIVATE "${PROJECT_SOURCE_DIR}/tests/fixtures")
  target_link_libraries(sbk-edge-dv06-fleet-lab PRIVATE sbk_edge_build_options sbk::edge::modbus_tcp_lab
    sbk::edge::transport_scheduler sbk::edge::profiles nlohmann_json::nlohmann_json Threads::Threads sbk_edge_libmodbus_lab)
  set_target_properties(sbk-edge-dv06-fleet-lab PROPERTIES SKIP_BUILD_RPATH TRUE)
endif()
