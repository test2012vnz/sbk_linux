add_library(sbk_edge_platform_linux STATIC src/runtime_identity.cpp src/process_support.cpp src/ipc_host.cpp src/durable_files.cpp)
if(BUILD_TESTING)
  target_sources(sbk_edge_platform_linux PRIVATE src/netlink_ipv4.cpp)
endif()
add_library(sbk::edge::platform_linux ALIAS sbk_edge_platform_linux)
target_include_directories(sbk_edge_platform_linux PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(sbk_edge_platform_linux PUBLIC sbk::edge::platform PRIVATE sbk_edge_build_options)

if(SBK_EDGE_ENABLE_IPSEC_LAB)
  sbk_edge_fetch_dependency(davici)
  # Keep stream frame allocation bounded and avoid process-wide SIGPIPE handling.
  file(READ "${davici_SOURCE_DIR}/davici.c" davici_source)
  set(davici_size "size = ntohl(size);\n\t\tif (!c->pkt.buf)")
  set(davici_send_header "sizeof(size) - req->sent, 0);")
  set(davici_send_body "req->used - (req->sent - sizeof(size)), 0);")
  foreach(anchor IN ITEMS davici_size davici_send_header davici_send_body)
    string(FIND "${davici_source}" "${${anchor}}" anchor_location)
    if(anchor_location EQUAL -1)
      message(FATAL_ERROR "Recheck davici lab bounds for the pinned source")
    endif()
  endforeach()
  string(REPLACE "${davici_size}"
    "size = ntohl(size);\n\t\tif (size == 0 || size > 512 * 1024) { return -EMSGSIZE; }\n\t\tif (!c->pkt.buf)"
    davici_source "${davici_source}")
  string(REPLACE "${davici_send_header}" "sizeof(size) - req->sent, MSG_NOSIGNAL);"
    davici_source "${davici_source}")
  string(REPLACE "${davici_send_body}" "req->used - (req->sent - sizeof(size)), MSG_NOSIGNAL);"
    davici_source "${davici_source}")
  set(davici_bounded "${CMAKE_CURRENT_BINARY_DIR}/davici-bounded.c")
  file(GENERATE OUTPUT "${davici_bounded}" CONTENT "${davici_source}")
  add_library(sbk_edge_davici_lab SHARED "${davici_bounded}")
  set_target_properties(sbk_edge_davici_lab PROPERTIES OUTPUT_NAME davici SOVERSION 0)
  target_include_directories(sbk_edge_davici_lab SYSTEM PUBLIC "${davici_SOURCE_DIR}")
  add_executable(sbk-edge-vici-version "${davici_SOURCE_DIR}/examples/version.c")
  target_link_libraries(sbk-edge-vici-version PRIVATE sbk_edge_davici_lab)
  add_library(sbk_edge_vici_lab STATIC src/vici_lab.cpp)
  target_link_libraries(sbk_edge_vici_lab PUBLIC sbk::edge::platform_linux nlohmann_json::nlohmann_json
    PRIVATE sbk_edge_build_options sbk_edge_davici_lab)
endif()
