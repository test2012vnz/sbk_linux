find_package(Threads REQUIRED)
add_library(sbk_edge_history_feed STATIC "${CMAKE_CURRENT_LIST_DIR}/src/telemetry_feed.cpp")
target_include_directories(sbk_edge_history_feed PUBLIC "${CMAKE_CURRENT_LIST_DIR}/include")
target_link_libraries(sbk_edge_history_feed PUBLIC sbk::edge::domain PRIVATE sbk_edge_build_options)
